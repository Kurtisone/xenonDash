/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <runtime/assert.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/util/string_utils.h>
#include <runtime/system/xevent.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xsemaphore.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {
using namespace runtime::system;

u32 ObOpenObjectByName_entry(mapped_void obj_attributes_ptr, mapped_void object_type_ptr, u32 unk,
                             mapped_u32 handle_ptr) {
  // r3 = ptr to info?
  //   +0 = -4
  //   +4 = name ptr
  //   +8 = 0
  // r4 = ExEventObjectType | ExSemaphoreObjectType | ExTimerObjectType
  // r5 = 0
  // r6 = out_ptr (handle?)

  if (!obj_attributes_ptr) {
    return X_STATUS_INVALID_PARAMETER;
  }

  auto obj_attributes = RT_KERNEL_MEMORY()->TranslateVirtual<X_OBJECT_ATTRIBUTES*>(
      obj_attributes_ptr.guest_address());
  assert_true(obj_attributes->name_ptr != 0);
  auto name = util::TranslateAnsiStringAddress(RT_KERNEL_MEMORY(), obj_attributes->name_ptr);

  X_HANDLE handle = X_INVALID_HANDLE_VALUE;
  X_STATUS result = RT_KERNEL_OBJECTS()->GetObjectByName(name, &handle);
  if (XSUCCEEDED(result)) {
    *handle_ptr = handle;
  }

  return result;
}

// Kernel object creation is not emulated: report a clean failure (the generic stub left r3 = first argument, which titles read
// as success and then used a non-existent object, e.g. the Kinect camera driver objects).
u32 ObCreateObject_entry(u32 object_type, u32 attributes, u32 mode, u32 body_size, u32 out_object) {
  return 0xC000009A;  // STATUS_INSUFFICIENT_RESOURCES
}

u32 ObOpenObjectByPointer_entry(mapped_void object_ptr, mapped_u32 out_handle_ptr) {
  if (!object_ptr || !out_handle_ptr) {
    return X_STATUS_INVALID_PARAMETER;
  }
  auto object = XObject::GetNativeObject<XObject>(RT_KERNEL_STATE(), object_ptr);
  if (!object) {
    return X_STATUS_UNSUCCESSFUL;
  }

  // Retain the handle. Will be released in NtClose.
  object->RetainHandle();
  *out_handle_ptr = object->handle();
  return X_STATUS_SUCCESS;
}

u32 ObLookupThreadByThreadId_entry(u32 thread_id, mapped_u32 out_object_ptr) {
  auto thread = RT_KERNEL_STATE()->GetThreadByID(thread_id);
  if (!thread) {
    return X_STATUS_NOT_FOUND;
  }

  // Retain the object. Will be released in ObDereferenceObject.
  thread->RetainHandle();
  *out_object_ptr = thread->guest_object();
  return X_STATUS_SUCCESS;
}

u32 ObReferenceObjectByHandle_entry(u32 handle, u32 object_type_ptr, mapped_u32 out_object_ptr) {
  RTKRNL_IMPORT_TRACE("ObReferenceObjectByHandle", "handle={:#x} type={:#x}", (uint32_t)handle,
                       (uint32_t)object_type_ptr);

  object_ref<XObject> object;

  // Handle pseudo-handles.
  uint32_t handle_val = static_cast<uint32_t>(handle);
  if (handle_val == 0xFFFFFFFE) {
    // CurrentThread pseudo-handle.
    auto thread = XThread::GetCurrentThread();
    if (!thread) {
      return X_STATUS_INVALID_HANDLE;
    }
    object = retain_object(static_cast<XObject*>(thread));
  } else {
    object = RT_KERNEL_OBJECTS()->LookupObject<XObject>(handle);
  }

  if (!object) {
    return X_STATUS_INVALID_HANDLE;
  }

  uint32_t native_ptr = object->guest_object();

  // Type check using real KernelGuestGlobals addresses.
  if (object_type_ptr) {
    uint32_t globals_base = RT_KERNEL_STATE()->GetKernelGuestGlobals();
    uint32_t expected_type = 0;
    switch (object->type()) {
      case XObject::Type::Thread:
        expected_type = globals_base + offsetof(KernelGuestGlobals, ExThreadObjectType);
        break;
      case XObject::Type::Event:
        expected_type = globals_base + offsetof(KernelGuestGlobals, ExEventObjectType);
        break;
      case XObject::Type::Mutant:
        expected_type = globals_base + offsetof(KernelGuestGlobals, ExMutantObjectType);
        break;
      case XObject::Type::Semaphore:
        expected_type = globals_base + offsetof(KernelGuestGlobals, ExSemaphoreObjectType);
        break;
      case XObject::Type::Timer:
        expected_type = globals_base + offsetof(KernelGuestGlobals, ExTimerObjectType);
        break;
      default:
        break;
    }
    if (expected_type && object_type_ptr != expected_type) {
      return X_STATUS_OBJECT_TYPE_MISMATCH;
    }
  }

  // Caller takes the reference.
  // It's released in ObDereferenceObject.
  object->RetainHandle();
  if (out_object_ptr.guest_address()) {
    *out_object_ptr = native_ptr;
  }
  RTKRNL_IMPORT_RESULT("ObReferenceObjectByHandle", "0x0 obj={:#x}", native_ptr);
  return X_STATUS_SUCCESS;
}

u32 ObReferenceObjectByName_entry(mapped_string name, u32 attributes, u32 object_type_ptr,
                                  mapped_void parse_context, mapped_u32 out_object_ptr) {
  X_HANDLE handle = X_INVALID_HANDLE_VALUE;
  X_STATUS result = RT_KERNEL_OBJECTS()->GetObjectByName(name.value(), &handle);
  if (XSUCCEEDED(result)) {
    return ObReferenceObjectByHandle_entry(handle, object_type_ptr, out_object_ptr);
  }

  return result;
}

// Ajoute une reference pointeur a l'objet (symetrique de ObDereferenceObject). Une adresse
// sans objet enregistre est ignoree.
void ObReferenceObject_entry(u32 native_ptr) {
  RTKRNL_IMPORT_TRACE("ObReferenceObject", "ptr={:#x}", (uint32_t)native_ptr);
  if (!native_ptr || native_ptr == 0xDEADF00D) {
    return;
  }
  auto object = XObject::GetNativeObject<XObject>(
      RT_KERNEL_STATE(), RT_KERNEL_MEMORY()->TranslateVirtual(native_ptr));
  if (object) {
    object->RetainHandle();
  }
}

u32 ObDereferenceObject_entry(u32 native_ptr) {
  RTKRNL_IMPORT_TRACE("ObDereferenceObject", "ptr={:#x}", (uint32_t)native_ptr);
  // Null pointer (titles release objects they never obtained, e.g. an absent device) or a dummy value from
  // ObReferenceObjectByHandle: nothing to release. Translating 0 used to create a fake object whose handle was stored at
  // guest address 0 and later closed an unrelated file handle.
  if (!native_ptr || native_ptr == 0xDEADF00D) {
    return 0;
  }

  // Release only an object already bound to this address; never create one here (GetNativeObject would). A header
  // without the runtime signature has nothing to release: e.g. the STFS device object (zeroed memory) became a throwaway
  // XEvent, destroyed at once, whose signature and dead handle stayed in guest memory ("stale header" warnings once the
  // handle was reassigned). An object with another (or no) guest struct is not this one: its handle stays open.
  auto* header = RT_KERNEL_MEMORY()->TranslateVirtual<X_DISPATCH_HEADER*>(native_ptr);
  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();
  if (header->wait_list_flink != kXObjSignature) {
    return 0;
  }
  auto object = RT_KERNEL_OBJECTS()->LookupObject<XObject>(header->wait_list_blink);
  // Timers bound by an external hook have no guest struct recorded (see GetNativeObject).
  if (object && (object->guest_object() == native_ptr ||
                 (object->guest_object() == 0 && object->type() == XObject::Type::Timer))) {
    object->ReleaseHandle();
  }

  return 0;
}

u32 ObCreateSymbolicLink_entry(ppc_ptr_t<X_ANSI_STRING> path_ptr,
                               ppc_ptr_t<X_ANSI_STRING> target_ptr) {
  auto path = runtime::string::utf8_canonicalize_guest_path(
      util::TranslateAnsiPath(RT_KERNEL_MEMORY(), path_ptr));
  auto target = runtime::string::utf8_canonicalize_guest_path(
      util::TranslateAnsiPath(RT_KERNEL_MEMORY(), target_ptr));

  if (runtime::string::utf8_starts_with(path, u8"\\??\\")) {
    path = path.substr(4);  // Strip the full qualifier
  }

  if (!RT_KERNEL_FS()->RegisterSymbolicLink(path, target)) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

u32 ObDeleteSymbolicLink_entry(ppc_ptr_t<X_ANSI_STRING> path_ptr) {
  // Meme normalisation que ObCreateSymbolicLink (chemin canonique, prefixe \??\ retire).
  auto path = runtime::string::utf8_canonicalize_guest_path(
      util::TranslateAnsiPath(RT_KERNEL_MEMORY(), path_ptr));
  if (runtime::string::utf8_starts_with(path, u8"\\??\\")) {
    path = path.substr(4);
  }
  if (!RT_KERNEL_FS()->UnregisterSymbolicLink(path)) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

u32 NtDuplicateObject_entry(u32 handle, mapped_u32 new_handle_ptr, u32 options) {
  // NOTE: new_handle_ptr can be zero to just close a handle.
  // NOTE: this function seems to be used to get the current thread handle
  //       (passed handle=-2).
  // This function actually just creates a new handle to the same object.
  // Most games use it to get real handles to the current thread or whatever.

  X_HANDLE new_handle = X_INVALID_HANDLE_VALUE;
  X_STATUS result = RT_KERNEL_OBJECTS()->DuplicateHandle(handle, &new_handle);

  if (new_handle_ptr) {
    *new_handle_ptr = new_handle;
  }

  // Close the source like NtClose would: references taken on it (ObReferenceObject...) keep it alive. Closing a pseudo
  // handle (current process/thread) does nothing.
  if (options == 1 /* DUPLICATE_CLOSE_SOURCE */ && handle != 0xFFFFFFFF && handle != 0xFFFFFFFE) {
    RT_KERNEL_OBJECTS()->ReleaseHandle(handle);
  }

  return result;
}

u32 NtClose_entry(u32 handle) {
  RTKRNL_IMPORT_TRACE("NtClose", "handle={:#x}", (uint32_t)handle);
  auto result = RT_KERNEL_OBJECTS()->ReleaseHandle(handle);
  RTKRNL_IMPORT_RESULT("NtClose", "{:#x}", result);
  return result;
}

u32 NtQueryEvent_entry(u32 handle, mapped_u32 out_struc) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(handle);
  if (ev) {
    uint32_t type_tmp, state_tmp;
    ev->Query(&type_tmp, &state_tmp);
    out_struc[0] = type_tmp;
    out_struc[1] = state_tmp;
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__ObOpenObjectByName, runtime::kernel::xboxkrnl::ObOpenObjectByName_entry)
RT_EXPORT(__imp__ObOpenObjectByPointer, runtime::kernel::xboxkrnl::ObOpenObjectByPointer_entry)
RT_EXPORT(__imp__ObLookupThreadByThreadId, runtime::kernel::xboxkrnl::ObLookupThreadByThreadId_entry)
RT_EXPORT(__imp__ObReferenceObjectByHandle, runtime::kernel::xboxkrnl::ObReferenceObjectByHandle_entry)
RT_EXPORT(__imp__ObReferenceObjectByName, runtime::kernel::xboxkrnl::ObReferenceObjectByName_entry)
RT_EXPORT(__imp__ObReferenceObject, runtime::kernel::xboxkrnl::ObReferenceObject_entry)
RT_EXPORT(__imp__ObDereferenceObject, runtime::kernel::xboxkrnl::ObDereferenceObject_entry)
RT_EXPORT(__imp__ObCreateSymbolicLink, runtime::kernel::xboxkrnl::ObCreateSymbolicLink_entry)
RT_EXPORT(__imp__ObDeleteSymbolicLink, runtime::kernel::xboxkrnl::ObDeleteSymbolicLink_entry)
RT_EXPORT(__imp__NtDuplicateObject, runtime::kernel::xboxkrnl::NtDuplicateObject_entry)
RT_EXPORT(__imp__NtClose, runtime::kernel::xboxkrnl::NtClose_entry)
RT_EXPORT(__imp__NtQueryEvent, runtime::kernel::xboxkrnl::NtQueryEvent_entry)

RT_EXPORT(__imp__ObCreateObject, runtime::kernel::xboxkrnl::ObCreateObject_entry)
RT_EXPORT_STUB(__imp__ObGetWaitableObject);
RT_EXPORT_STUB(__imp__ObInsertObject);
RT_EXPORT_STUB(__imp__ObIsTitleObject);
RT_EXPORT_STUB(__imp__ObLookupAnyThreadByThreadId);
RT_EXPORT_STUB(__imp__ObMakeTemporaryObject);
RT_EXPORT_STUB(__imp__ObTranslateSymbolicLink);
RT_EXPORT_STUB(__imp__NtCreateDirectoryObject);
RT_EXPORT_STUB(__imp__NtCreateSymbolicLinkObject);
RT_EXPORT_STUB(__imp__NtMakeTemporaryObject);
RT_EXPORT_STUB(__imp__NtOpenDirectoryObject);
RT_EXPORT_STUB(__imp__NtQueryDirectoryObject);
RT_EXPORT_STUB(__imp__NtQueryIoCompletion);
RT_EXPORT_STUB(__imp__NtQueryMutant);
RT_EXPORT_STUB(__imp__NtQuerySemaphore);
RT_EXPORT_STUB(__imp__NtQueryTimer);
