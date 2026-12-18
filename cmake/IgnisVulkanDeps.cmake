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

# --- Shaders -> SPIR-V (embedded as C arrays) ---
# HLSL (shaders/<name>.<stage>.hlsl, <stage> = vert / frag / comp) compiled by DXC to SPIR-V (docs/SHADERS.md).
find_program(IGNIS_DXC_EXE dxc HINTS "${IGNIS_DXC_DIR}" "${IGNIS_DXC_DIR}/../bin" $ENV{VULKAN_SDK}/bin NO_CACHE)
if(NOT IGNIS_DXC_EXE)
  message(FATAL_ERROR "dxc (the DirectX Shader Compiler) not found: set IGNIS_DXC_DIR to the folder with the DXC library or the dxc executable "
                      "(.github/scripts/fetch-dxc.sh downloads it), or install the Vulkan SDK. Or configure with -DIGNIS_VULKAN=OFF.")
endif()

function(ignis_shader_profile out stage)
  if(stage STREQUAL "vert")
    set(${out} vs_6_6 PARENT_SCOPE)
  elseif(stage STREQUAL "frag")
    set(${out} ps_6_6 PARENT_SCOPE)
  else()
    set(${out} cs_6_6 PARENT_SCOPE)
  endif()
endfunction()

# ignis_compile_shader_variant(<var> <file> <output name> <define or "">) -> appends the generated header (<output name>.spv.h, array
# spv_<output name with . as _>) to <var>
function(ignis_compile_shader_variant out_list src outname define)
  string(REPLACE "." "_" varname ${outname})
  set(hdr ${CMAKE_BINARY_DIR}/shaders/${outname}.spv.h)
  get_filename_component(ext ${src} LAST_EXT)
  string(SUBSTRING ${ext} 1 -1 stage)
  ignis_shader_profile(profile ${stage})
  set(defs)
  if(define)
    set(defs -D ${define})
  endif()
  set(spv ${CMAKE_BINARY_DIR}/shaders/${outname}.spv)
  file(GLOB includes ${CMAKE_SOURCE_DIR}/shaders/*.hlsli)
  add_custom_command(OUTPUT ${hdr}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/shaders
    COMMAND ${IGNIS_DXC_EXE} -nologo -spirv -fspv-target-env=vulkan1.3 -fspv-preserve-interface -HV 2021 -O3 -E main -T ${profile} -D IGNIS_SPIRV=1 ${defs}
            -I ${CMAKE_SOURCE_DIR}/shaders -Fo ${spv} ${CMAKE_SOURCE_DIR}/${src}.hlsl
    COMMAND ${CMAKE_COMMAND} -DIN=${spv} -DOUT=${hdr} -DNAME=spv_${varname} -P ${CMAKE_SOURCE_DIR}/cmake/spv_header.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/${src}.hlsl ${includes} ${CMAKE_SOURCE_DIR}/cmake/spv_header.cmake VERBATIM)
  set(${out_list} ${${out_list}} ${hdr} PARENT_SCOPE)
endfunction()

# ignis_compile_shader(<var> <file.vert|frag|comp>)
function(ignis_compile_shader out_list src)
  get_filename_component(base ${src} NAME)
  ignis_compile_shader_variant(tmp ${src} ${base} "")
  set(${out_list} ${${out_list}} ${tmp} PARENT_SCOPE)
endfunction()
