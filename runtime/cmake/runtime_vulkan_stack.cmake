# Vulkan SDK release the pinned submodules of thirdparty/ come from.
include_guard(GLOBAL)

set(RUNTIME_VULKAN_SDK_VERSION "1.4.357.0")

set(RUNTIME_VULKAN_SDK_PINS
    "vulkan-headers=e3b1eec08173d6b825cd3ac88c885a63b621504a"
    "spirv-headers=29981f65241605e08b0ede4cfeb999fe3b723c6a"
    "spirv-tools=9a49b0883b9b635689a85b5647dbfcb223268151"
)

set(RUNTIME_VULKAN_SDK_EXEMPT
    "glslang"
)
