#include "platform/window.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

namespace ignis {

struct Window::Impl {
  SDL_Window* win = nullptr;
};

std::unique_ptr<Window> Window::create(const std::string& title, uint32_t w, uint32_t h, std::string* error) {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    if (error) *error = std::string("SDL_Init: ") + SDL_GetError();
    return nullptr;
  }
  SDL_Window* win = SDL_CreateWindow(title.c_str(), int(w), int(h),
                                     SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!win) {
    if (error) *error = std::string("SDL_CreateWindow: ") + SDL_GetError();
    SDL_Quit();
    return nullptr;
  }
  std::unique_ptr<Window> out(new Window());
  out->impl_ = std::make_unique<Impl>();
  out->impl_->win = win;
  return out;
}

Window::~Window() {
  if (impl_ && impl_->win) SDL_DestroyWindow(impl_->win);
  SDL_Quit();
}

bool Window::pump() {
  bool running = true;
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) running = false;
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) running = false;
  }
  return running;
}

void Window::resize(uint32_t w, uint32_t h) { SDL_SetWindowSize(impl_->win, int(w), int(h)); }

void Window::pixel_size(uint32_t& w, uint32_t& h) const {
  int iw = 0, ih = 0;
  SDL_GetWindowSizeInPixels(impl_->win, &iw, &ih);
  w = uint32_t(iw);
  h = uint32_t(ih);
}

std::vector<std::string> Window::vulkan_instance_extensions() const {
  Uint32 n = 0;
  const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
  std::vector<std::string> out;
  for (Uint32 i = 0; ext && i < n; ++i) out.emplace_back(ext[i]);
  return out;
}

uint64_t Window::create_vulkan_surface(void* instance) const {
  VkSurfaceKHR surf = 0;
  if (!SDL_Vulkan_CreateSurface(impl_->win, static_cast<VkInstance>(instance), nullptr, &surf)) return 0;
  return reinterpret_cast<uint64_t>(surf);
}

const char* Window::video_driver() const { return SDL_GetCurrentVideoDriver(); }

}  // namespace ignis
