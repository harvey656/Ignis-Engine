#include "platform/window.h"

#include <SDL3/SDL.h>
#ifdef IGNIS_WITH_VULKAN
#include <SDL3/SDL_vulkan.h>
#endif

namespace ignis {

struct Window::Impl {
  SDL_Window* win = nullptr;
  float mouse_dx = 0, mouse_dy = 0, wheel = 0;
  bool looking = false;
  bool quit_on_escape = true, auto_look = true, intercept_close = false, close_requested = false;
  std::function<void(const void*)> hook;
  bool custom_frame = false;
  float border = 6.f;
  std::function<Window::HitArea(float, float)> hit;
};



std::unique_ptr<Window> Window::create(const std::string& title, uint32_t w, uint32_t h, std::string* error, WindowApi api) {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    if (error) *error = std::string("SDL_Init: ") + SDL_GetError();
    return nullptr;
  }
  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef IGNIS_WITH_VULKAN
  if (api == WindowApi::Vulkan) flags |= SDL_WINDOW_VULKAN;
#else
  (void)api;
#endif
  SDL_Window* win = SDL_CreateWindow(title.c_str(), int(w), int(h), flags);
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
    if (impl_->hook) impl_->hook(&e);
    if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
      if (impl_->intercept_close) impl_->close_requested = true;
      else running = false;
    }
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE && impl_->quit_on_escape) running = false;
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT && impl_->auto_look) {
      impl_->looking = true;
      SDL_SetWindowRelativeMouseMode(impl_->win, true);
    }
    if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT && impl_->auto_look) {
      impl_->looking = false;
      SDL_SetWindowRelativeMouseMode(impl_->win, false);
    }
    if (e.type == SDL_EVENT_MOUSE_MOTION && impl_->looking) {
      impl_->mouse_dx += e.motion.xrel;
      impl_->mouse_dy += e.motion.yrel;
    }
    if (e.type == SDL_EVENT_MOUSE_WHEEL) impl_->wheel += e.wheel.y;
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && impl_->looking) {
      impl_->looking = false;
      SDL_SetWindowRelativeMouseMode(impl_->win, false);
    }
  }
  return running;
}

bool Window::key_down(Key k) const {
  const bool* state = SDL_GetKeyboardState(nullptr);
  switch (k) {
    case Key::W: return state[SDL_SCANCODE_W];
    case Key::A: return state[SDL_SCANCODE_A];
    case Key::S: return state[SDL_SCANCODE_S];
    case Key::D: return state[SDL_SCANCODE_D];
    case Key::Q: return state[SDL_SCANCODE_Q];
    case Key::E: return state[SDL_SCANCODE_E];
    case Key::Space: return state[SDL_SCANCODE_SPACE];
    case Key::Shift: return state[SDL_SCANCODE_LSHIFT] || state[SDL_SCANCODE_RSHIFT];
    case Key::Ctrl: return state[SDL_SCANCODE_LCTRL] || state[SDL_SCANCODE_RCTRL];
    case Key::Up: return state[SDL_SCANCODE_UP];
    case Key::Down: return state[SDL_SCANCODE_DOWN];
    case Key::Left: return state[SDL_SCANCODE_LEFT];
    case Key::Right: return state[SDL_SCANCODE_RIGHT];
    case Key::R: return state[SDL_SCANCODE_R];
    case Key::F: return state[SDL_SCANCODE_F];
    case Key::Num1: return state[SDL_SCANCODE_1];
    case Key::Num2: return state[SDL_SCANCODE_2];
    case Key::Num3: return state[SDL_SCANCODE_3];
    case Key::Num4: return state[SDL_SCANCODE_4];
  }
  return false;
}

void Window::consume_mouse_delta(float& dx, float& dy) {
  dx = impl_->mouse_dx;
  dy = impl_->mouse_dy;
  impl_->mouse_dx = impl_->mouse_dy = 0;
}

Window::PointerState Window::consume_pointer() {
  PointerState p;
  float x = 0, y = 0;
  const SDL_MouseButtonFlags b = SDL_GetMouseState(&x, &y);
  int lw = 0, lh = 0, pw = 0, ph = 0;
  SDL_GetWindowSize(impl_->win, &lw, &lh);
  SDL_GetWindowSizeInPixels(impl_->win, &pw, &ph);
  const float sx = lw > 0 ? float(pw) / float(lw) : 1.f, sy = lh > 0 ? float(ph) / float(lh) : 1.f;   // window coordinates -> drawable pixels (HiDPI)
  p.x = x * sx;
  p.y = y * sy;
  p.buttons = ((b & SDL_BUTTON_LMASK) ? 1u : 0u) | ((b & SDL_BUTTON_RMASK) ? 2u : 0u) | ((b & SDL_BUTTON_MMASK) ? 4u : 0u);
  p.inside = x >= 0 && y >= 0 && x < float(lw) && y < float(lh);
  p.wheel = impl_->wheel;
  impl_->wheel = 0;
  return p;
}

void Window::set_event_hook(std::function<void(const void*)> hook) { impl_->hook = std::move(hook); }
void Window::set_quit_on_escape(bool on) { impl_->quit_on_escape = on; }
void Window::set_auto_look(bool on) { impl_->auto_look = on; }
void Window::set_looking(bool on) {
  if (impl_->looking == on) return;
  impl_->looking = on;
  SDL_SetWindowRelativeMouseMode(impl_->win, on);
}
void Window::set_title(const std::string& title) { SDL_SetWindowTitle(impl_->win, title.c_str()); }
void Window::set_intercept_close(bool on) { impl_->intercept_close = on; }
bool Window::consume_close_request() {
  const bool r = impl_->close_requested;
  impl_->close_requested = false;
  return r;
}
void* Window::sdl_window() const { return impl_->win; }

bool Window::looking() const { return impl_->looking; }

void Window::minimize() { SDL_MinimizeWindow(impl_->win); }
void Window::restore() { SDL_RestoreWindow(impl_->win); }
void Window::maximize() { SDL_MaximizeWindow(impl_->win); }
bool Window::maximized() const { return (SDL_GetWindowFlags(impl_->win) & SDL_WINDOW_MAXIMIZED) != 0; }

void Window::set_custom_frame(bool on, std::function<HitArea(float, float)> hit, float border) {
  static const SDL_HitTest hit_test = [](SDL_Window* win, const SDL_Point* pt, void* data) -> SDL_HitTestResult {  // a lambda: it may see Impl
    auto* impl = static_cast<Window::Impl*>(data);
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    const float x = float(pt->x), y = float(pt->y), b = impl->border, pw = float(ww), ph = float(wh);
    const bool maxed = (SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) != 0;
    if (!maxed && b > 0.f) {
      const bool l = x < b, r = x >= pw - b, t = y < b, bo = y >= ph - b;
      if (t && l) return SDL_HITTEST_RESIZE_TOPLEFT;
      if (t && r) return SDL_HITTEST_RESIZE_TOPRIGHT;
      if (bo && l) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
      if (bo && r) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
      if (t) return SDL_HITTEST_RESIZE_TOP;
      if (bo) return SDL_HITTEST_RESIZE_BOTTOM;
      if (l) return SDL_HITTEST_RESIZE_LEFT;
      if (r) return SDL_HITTEST_RESIZE_RIGHT;
    }
    if (impl->hit && impl->hit(x, y) == Window::HitArea::Drag) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
  };
  impl_->hit = on ? std::move(hit) : std::function<HitArea(float, float)>();
  impl_->border = border;
  impl_->custom_frame = on;
  SDL_SetWindowBordered(impl_->win, !on);
  SDL_SetWindowHitTest(impl_->win, on ? hit_test : nullptr, on ? impl_.get() : nullptr);
}
bool Window::custom_frame() const { return impl_->custom_frame; }

void Window::resize(uint32_t w, uint32_t h) { SDL_SetWindowSize(impl_->win, int(w), int(h)); }

void Window::pixel_size(uint32_t& w, uint32_t& h) const {
  int iw = 0, ih = 0;
  SDL_GetWindowSizeInPixels(impl_->win, &iw, &ih);
  w = uint32_t(iw);
  h = uint32_t(ih);
}

void* Window::native_handle() const {
#ifdef _WIN32
  return SDL_GetPointerProperty(SDL_GetWindowProperties(impl_->win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
  return nullptr;
#endif
}

#ifdef IGNIS_WITH_VULKAN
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

#endif

const char* Window::video_driver() const { return SDL_GetCurrentVideoDriver(); }

}  // namespace ignis
