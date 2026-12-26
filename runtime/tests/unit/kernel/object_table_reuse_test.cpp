/**
 * ObjectTable slot reuse: a freed handle is not handed out again at once.
 */

#include <catch2/catch_test_macros.hpp>

#include <runtime/system/util/object_table.h>
#include <runtime/system/xobject.h>

using namespace runtime;
using namespace runtime::system;
using namespace runtime::system::util;

void InitTestLogging();  // object_table_test.cpp

namespace {

class ReuseObject : public XObject {
 public:
  ReuseObject() : XObject(Type::Undefined) {}
};

// Adds an object the table alone owns.
X_HANDLE AddOwned(ObjectTable& table) {
  auto* object = new ReuseObject();
  X_HANDLE handle = 0;
  REQUIRE(table.AddHandle(object, &handle) == X_STATUS_SUCCESS);
  object->Release();
  return handle;
}

}  // namespace

TEST_CASE("ObjectTable does not reuse a freed slot at once", "[kernel][object_table]") {
  InitTestLogging();
  ObjectTable table;

  X_HANDLE stale = AddOwned(table);
  CHECK(table.ReleaseHandle(stale) == X_STATUS_SUCCESS);

  X_HANDLE next = AddOwned(table);
  CHECK(next != stale);
  CHECK(table.LookupObject<XObject>(stale).get() == nullptr);

  table.Reset();
}

TEST_CASE("ObjectTable wraps to freed slots before growing", "[kernel][object_table]") {
  InitTestLogging();
  ObjectTable table;

  X_HANDLE kept = AddOwned(table);
  auto kept_object = table.LookupObject<XObject>(kept);

  // More allocations than the initial 16K slots, at most two live at a time.
  constexpr X_HANDLE kEnd = XObject::kHandleBase + (16 * 1024 << 2);
  uint32_t out_of_range = 0;
  for (int i = 0; i < 40000; i++) {
    X_HANDLE handle = AddOwned(table);
    if (handle <= XObject::kHandleBase || handle >= kEnd || handle == kept) {
      out_of_range++;
    }
    table.ReleaseHandle(handle);
  }
  CHECK(out_of_range == 0);
  CHECK(table.LookupObject<XObject>(kept).get() == kept_object.get());

  table.Reset();
}
