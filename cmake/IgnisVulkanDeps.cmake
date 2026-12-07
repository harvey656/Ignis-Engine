# Third-party dependencies for the Vulkan backend and SDL3 platform layer.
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

# --- Vulkan Memory Allocator (header-only; implementation compiled in vk_vma.cpp) ---
FetchContent_Declare(vma GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
                     GIT_TAG v3.3.0 GIT_SHALLOW ON)
FetchContent_GetProperties(vma)
if(NOT vma_POPULATED)
  FetchContent_Populate(vma)
endif()
add_library(ignis_vma INTERFACE)
target_include_directories(ignis_vma SYSTEM INTERFACE ${vma_SOURCE_DIR}/include)

# --- SDL3 (static) ---
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                     GIT_TAG release-3.4.20 GIT_SHALLOW ON)
FetchContent_MakeAvailable(SDL3)

# --- GLSL -> SPIR-V (embedded as C arrays). Slang is the long-term plan. ---
find_program(IGNIS_GLSLANG glslangValidator HINTS $ENV{VULKAN_SDK}/bin)
if(NOT IGNIS_GLSLANG)
  message(FATAL_ERROR "glslangValidator not found (apt install glslang-tools, or install the Vulkan SDK). Or configure with -DIGNIS_VULKAN=OFF.")
endif()

# ignis_compile_shader(<var> <file.vert|frag|comp>) -> appends generated header path to <var>
function(ignis_compile_shader out_list src)
  get_filename_component(base ${src} NAME)
  string(REPLACE "." "_" varname ${base})
  set(hdr ${CMAKE_BINARY_DIR}/shaders/${base}.spv.h)
  add_custom_command(OUTPUT ${hdr}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/shaders
    COMMAND ${IGNIS_GLSLANG} -V --target-env vulkan1.3 --vn spv_${varname} -o ${hdr} ${CMAKE_SOURCE_DIR}/${src}
    DEPENDS ${CMAKE_SOURCE_DIR}/${src} VERBATIM)
  set(${out_list} ${${out_list}} ${hdr} PARENT_SCOPE)
endfunction()
