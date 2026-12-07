// Single translation unit that compiles the Vulkan Memory Allocator implementation.
// Functions are resolved dynamically (volk) - see VmaVulkanFunctions in vk_context.cpp.
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#define VMA_IMPLEMENTATION
#include "vk_common.h"
