# SDL3 (static) for the platform layer (windows, input). Used by the Vulkan and D3D12 backends.
# Skip with -DIGNIS_PLATFORM=OFF.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                     GIT_TAG release-3.4.20 GIT_SHALLOW ON)
FetchContent_MakeAvailable(SDL3)

