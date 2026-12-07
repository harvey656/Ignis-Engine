# stb_image (public domain, header-only) for decoding glTF textures. Skip with -DIGNIS_ASSETS=OFF.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
FetchContent_Declare(stb GIT_REPOSITORY https://github.com/nothings/stb.git
                     GIT_TAG 6b5799bae8a1fe3792691ef4b72ae26434c3e799)
FetchContent_GetProperties(stb)
if(NOT stb_POPULATED)
  FetchContent_Populate(stb)
endif()
add_library(ignis_stb INTERFACE)
target_include_directories(ignis_stb SYSTEM INTERFACE ${stb_SOURCE_DIR})
