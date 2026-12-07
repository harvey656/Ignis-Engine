# Dear ImGui (docking branch) + ImGuizmo for the editor. Skip with -DIGNIS_EDITOR=OFF.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.93.1-docking GIT_SHALLOW ON)
FetchContent_Declare(imguizmo GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
                     GIT_TAG 5b473bc30438dc128520b90b688745bca85c4a91)
foreach(dep imgui imguizmo)
  FetchContent_GetProperties(${dep})
  if(NOT ${dep}_POPULATED)
    FetchContent_Populate(${dep})
  endif()
endforeach()

add_library(ignis_imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
target_include_directories(ignis_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imguizmo_SOURCE_DIR}/src)
target_link_libraries(ignis_imgui PUBLIC SDL3::SDL3)
if(IGNIS_VULKAN)
  target_sources(ignis_imgui PRIVATE ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
  target_compile_definitions(ignis_imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
  target_link_libraries(ignis_imgui PUBLIC volk::volk Vulkan::Headers)
endif()
if(IGNIS_D3D12)
  target_sources(ignis_imgui PRIVATE ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
  target_link_libraries(ignis_imgui PUBLIC d3d12 dxgi d3dcompiler)
endif()
