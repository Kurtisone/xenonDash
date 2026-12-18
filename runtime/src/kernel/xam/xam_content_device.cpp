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

#include <runtime/filesystem/device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xam/content_device.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xtypes.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

// The HDD reports the size of the host filesystem holding the console's Partition1 (QuerySpace);
// the figures below are only the fallback when that volume cannot be queried.
#define ONE_GB (1024ull * 1024ull * 1024ull)

static const DummyDeviceInfo dummy_hdd_device_info_ = {
    DummyDeviceId::HDD, DeviceType::HDD,
    20ull * ONE_GB,  // 20GB
    3ull * ONE_GB,   // 3GB, so it looks a little used.
    u"Hard Drive",
};
static const DummyDeviceInfo dummy_odd_device_info_ = {
    DummyDeviceId::ODD, DeviceType::ODD,
    7ull * ONE_GB,  // 7GB (rough maximum)
    0ull * ONE_GB,  // read-only FS, so no free space
    u"Dummy ODD",
};
static const DummyDeviceInfo* dummy_device_infos_[] = {
    &dummy_hdd_device_info_,
    &dummy_odd_device_info_,
};
#undef ONE_GB

// Total and free bytes of a device, as of now.
static void QuerySpace(const DummyDeviceInfo& info, uint64_t* total, uint64_t* free) {
  *total = info.total_bytes;
  *free = info.free_bytes;
  if (info.device_id != DummyDeviceId::HDD) return;
  auto* entry = RT_KERNEL_STATE()->file_system()->ResolvePath("\\Device\\Harddisk0\\Partition1");
  if (!entry) return;
  auto* device = entry->device();
  const uint64_t cluster = uint64_t(device->sectors_per_allocation_unit()) * device->bytes_per_sector();
  const uint64_t host_total = device->total_allocation_units() * cluster;
  if (!host_total) return;
  *total = host_total;
  *free = device->available_allocation_units() * cluster;
}

const DummyDeviceInfo* GetDummyDeviceInfo(uint32_t device_id) {
  const auto& begin = std::begin(dummy_device_infos_);
  const auto& end = std::end(dummy_device_infos_);
  auto it = std::find_if(begin, end, [device_id](const auto& item) {
    return static_cast<uint32_t>(item->device_id) == device_id;
  });
  return it == end ? nullptr : *it;
}

u32 XamContentGetDeviceName_entry(u32 device_id, mapped_wstring name_buffer, u32 name_capacity) {
  auto device_info = GetDummyDeviceInfo(device_id);
  if (device_info == nullptr) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto name = std::u16string(device_info->name);
  if (name_capacity < name.size() + 1) {
    return X_ERROR_INSUFFICIENT_BUFFER;
  }
  runtime::string::copy_and_swap_truncating(name_buffer, name, name_capacity);
  return X_ERROR_SUCCESS;
}

u32 XamContentGetDeviceState_entry(u32 device_id, mapped_void overlapped_ptr) {
  auto device_info = GetDummyDeviceInfo(device_id);
  if (device_info == nullptr) {
    if (overlapped_ptr) {
      RT_KERNEL_STATE()->CompleteOverlappedImmediateEx(
          overlapped_ptr.guest_address(), X_ERROR_FUNCTION_FAILED, X_ERROR_DEVICE_NOT_CONNECTED, 0);
      return X_ERROR_IO_PENDING;
    } else {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
  }
  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(),
                                                    X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  } else {
    return X_ERROR_SUCCESS;
  }
}

typedef struct {
  runtime::be<uint32_t> device_id;
  runtime::be<uint32_t> device_type;
  runtime::be<uint64_t> total_bytes;
  runtime::be<uint64_t> free_bytes;
  union {
    runtime::be<uint16_t> name[28];
    char16_t name_chars[28];
  };
} X_CONTENT_DEVICE_DATA;
static_assert_size(X_CONTENT_DEVICE_DATA, 0x50);

u32 XamContentGetDeviceData_entry(u32 device_id, ppc_ptr_t<X_CONTENT_DEVICE_DATA> device_data) {
  auto device_info = GetDummyDeviceInfo(device_id);
  if (device_info == nullptr) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  device_data.Zero();
  device_data->device_id = static_cast<uint32_t>(device_info->device_id);
  device_data->device_type = static_cast<uint32_t>(device_info->device_type);
  uint64_t total = 0, free = 0;
  QuerySpace(*device_info, &total, &free);
  device_data->total_bytes = total;
  device_data->free_bytes = free;
  runtime::string::copy_and_swap_truncating(device_data->name_chars, device_info->name,
                                        runtime::countof(device_data->name_chars));
  return X_ERROR_SUCCESS;
}

u32 XamContentCreateDeviceEnumerator_entry(u32 content_type, u32 content_flags, u32 max_count,
                                           mapped_u32 buffer_size_ptr, mapped_u32 handle_out) {
  assert_not_null(handle_out);

  if (buffer_size_ptr) {
    *buffer_size_ptr = sizeof(X_CONTENT_DEVICE_DATA) * max_count;
  }

  auto e = make_object<XStaticEnumerator<X_CONTENT_DEVICE_DATA>>(RT_KERNEL_STATE(), max_count);
  auto result = e->Initialize(0xFE, 0xFE, 0x2000A, 0x20009, 0);
  if (XFAILED(result)) {
    return result;
  }

  for (const auto& device_info : dummy_device_infos_) {
    // No disc is ever inserted: a console lists no storage device for an empty drive.
    if (device_info->device_id == DummyDeviceId::ODD) continue;
    // Copy our dummy device into the enumerator
    auto device_data = e->AppendItem();
    assert_not_null(device_data);
    if (device_data) {
      device_data->device_id = static_cast<uint32_t>(device_info->device_id);
      device_data->device_type = static_cast<uint32_t>(device_info->device_type);
      uint64_t total = 0, free = 0;
      QuerySpace(*device_info, &total, &free);
      device_data->total_bytes = total;
      device_data->free_bytes = free;
      runtime::string::copy_and_swap_truncating(device_data->name_chars, device_info->name,
                                            runtime::countof(device_data->name_chars));
    }
  }

  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

// fix me later
namespace runtime {
namespace system {
namespace xam {

const DummyDeviceInfo* GetDummyDeviceInfo(uint32_t device_id) {
  return runtime::kernel::xam::GetDummyDeviceInfo(device_id);
}

}  // namespace xam
}  // namespace system
}  // namespace runtime

RT_EXPORT(__imp__XamContentGetDeviceName, runtime::kernel::xam::XamContentGetDeviceName_entry)
RT_EXPORT(__imp__XamContentGetDeviceState, runtime::kernel::xam::XamContentGetDeviceState_entry)
RT_EXPORT(__imp__XamContentGetDeviceData, runtime::kernel::xam::XamContentGetDeviceData_entry)
RT_EXPORT(__imp__XamContentCreateDeviceEnumerator,
           runtime::kernel::xam::XamContentCreateDeviceEnumerator_entry)

RT_EXPORT_STUB(__imp__XamContentAddCacheDevice);
RT_EXPORT_STUB(__imp__XamContentDeviceCheckUpdates);
RT_EXPORT_STUB(__imp__XamContentGetDefaultDevice);
RT_EXPORT_STUB(__imp__XamContentGetDeviceSerialNumber);
RT_EXPORT_STUB(__imp__XamContentGetDeviceVolumePath);
RT_EXPORT_STUB(__imp__XamContentGetLocalizedDeviceData);
RT_EXPORT_STUB(__imp__XamContentRemoveCacheDevice);
