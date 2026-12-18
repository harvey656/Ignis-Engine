# Shaders: HLSL (shaders/<name>.<stage>.hlsl, <stage> = vert / frag / comp) compiled at build time by DXC (docs/SHADERS.md) to
# SPIR-V for Vulkan and DXIL for Direct3D 12, embedded as C arrays.
find_program(IGNIS_DXC_EXE dxc HINTS "${IGNIS_DXC_DIR}" "${IGNIS_DXC_DIR}/../bin" $ENV{VULKAN_SDK}/bin NO_CACHE)
if(NOT IGNIS_DXC_EXE)
  message(FATAL_ERROR "dxc (the DirectX Shader Compiler) not found: set IGNIS_DXC_DIR to the folder with the DXC library or the dxc executable "
                      "(.github/scripts/fetch-dxc.sh downloads it), or install the Vulkan SDK. Or configure with -DIGNIS_VULKAN=OFF -DIGNIS_D3D12=OFF.")
endif()

# ignis_compile_shader_variant(<var> <file> <output name> <define or ""> <SPIRV|DXIL>) -> appends the generated header to <var>:
# <output name>.spv.h with array spv_<name> (SPIRV), or <output name>.dxil.h with array dxil_<name> (DXIL); "." in the name becomes "_".
function(ignis_compile_shader_variant out_list src outname define target)
  string(REPLACE "." "_" varname ${outname})
  get_filename_component(ext ${src} LAST_EXT)
  string(SUBSTRING ${ext} 1 -1 stage)
  if(stage STREQUAL "vert")
    set(kind vs)
  elseif(stage STREQUAL "frag")
    set(kind ps)
  else()
    set(kind cs)
  endif()
  set(defs)
  if(define)
    set(defs -D ${define})
  endif()
  if(target STREQUAL "SPIRV")
    set(bin ${CMAKE_BINARY_DIR}/shaders/${outname}.spv)
    set(hdr ${bin}.h)
    set(array spv_${varname})
    set(args -spirv -fspv-target-env=vulkan1.3 -fspv-preserve-interface -T ${kind}_6_6 -D IGNIS_SPIRV=1)
  else()
    set(bin ${CMAKE_BINARY_DIR}/shaders/${outname}.dxil)
    set(hdr ${bin}.h)
    set(array dxil_${varname})
    set(args -T ${kind}_6_0 -D IGNIS_DXIL=1 -Qstrip_debug -Qstrip_reflect)
  endif()
  file(GLOB includes ${CMAKE_SOURCE_DIR}/shaders/*.hlsli)
  add_custom_command(OUTPUT ${hdr}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/shaders
    COMMAND ${IGNIS_DXC_EXE} -nologo ${args} -HV 2021 -O3 -E main ${defs} -I ${CMAKE_SOURCE_DIR}/shaders -Fo ${bin} ${CMAKE_SOURCE_DIR}/${src}.hlsl
    COMMAND ${CMAKE_COMMAND} -DIN=${bin} -DOUT=${hdr} -DNAME=${array} -P ${CMAKE_SOURCE_DIR}/cmake/spv_header.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/${src}.hlsl ${includes} ${CMAKE_SOURCE_DIR}/cmake/spv_header.cmake VERBATIM)
  set(${out_list} ${${out_list}} ${hdr} PARENT_SCOPE)
endfunction()

# ignis_compile_shaders(<var> <SPIRV|DXIL> <name.stage>...): every file plus the variants the renderers use
function(ignis_compile_shaders out_list target)
  set(hdrs)
  foreach(sh ${ARGN})
    ignis_compile_shader_variant(hdrs shaders/${sh} ${sh} "" ${target})
    if(sh MATCHES "^(mesh|shadow|prepass)\\.vert$")
      string(REPLACE ".vert" "_skin.vert" skin ${sh})
      ignis_compile_shader_variant(hdrs shaders/${sh} ${skin} SKINNED ${target})
    elseif(sh STREQUAL "sky.frag")
      ignis_compile_shader_variant(hdrs shaders/${sh} sky_clouds.frag CLOUD_PASS ${target})
    endif()
  endforeach()
  set(${out_list} ${${out_list}} ${hdrs} PARENT_SCOPE)
endfunction()

# the shaders both scene renderers use (the Vulkan backend also has its demo and test shaders)
set(IGNIS_SCENE_SHADERS fullscreen.vert post_tonemap.frag exposure_lum.frag exposure_adapt.frag prepass.vert prepass.frag taa.frag shafts.frag
    ssao.frag ssao_blur.frag bloom.frag dof.frag morph.comp cluster_cull.comp hiz_build.comp particle_sim.comp mesh.vert mesh.frag
    particle.vert particle.frag shadow.vert shadow.frag sky.vert sky.frag ui.vert ui.frag)
