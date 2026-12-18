# Third-party dependencies for the Vulkan backend (SDL3 lives in IgnisPlatformDeps.cmake).
# All fetched at configure time and pinned. Use -DIGNIS_VULKAN=OFF to skip.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# --- Vulkan headers + volk (runtime loader: no link-time dependency on libvulkan) ---
FetchContent_Declare(vulkan_headers GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
                     GIT_TAG v1.4.328 GIT_SHALLOW ON)
FetchContent_MakeAvailable(vulkan_headers)

set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk.git
                     GIT_TAG vulkan-sdk-1.4.328.0 GIT_SHALLOW ON)
FetchContent_MakeAvailable(volk)
# with VOLK_PULL_IN_VULKAN off volk takes its headers from the include path: give it the ones fetched above (Linux would also find
# /usr/include/vulkan, Windows without the Vulkan SDK has nothing)
target_link_libraries(volk PUBLIC Vulkan::Headers)

# --- Vulkan Memory Allocator (header-only; implementation compiled in vk_vma.cpp) ---
FetchContent_Declare(vma GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
                     GIT_TAG v3.3.0 GIT_SHALLOW ON)
FetchContent_GetProperties(vma)
if(NOT vma_POPULATED)
  FetchContent_Populate(vma)
endif()
add_library(ignis_vma INTERFACE)
target_include_directories(ignis_vma SYSTEM INTERFACE ${vma_SOURCE_DIR}/include)
