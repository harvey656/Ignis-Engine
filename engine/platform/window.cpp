#include "platform/window.h"
#include "scene/input_map.h"

#include <SDL3/SDL.h>
#ifdef IGNIS_WITH_VULKAN
#include <SDL3/SDL_vulkan.h>
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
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
  float look_x = 0, look_y = 0;  // where the pointer was when looking started: it goes back there afterwards
  bool subclassed = false;       // Windows: our window procedure sits in front of SDL's (see work_area_proc)
};

#ifdef _WIN32
namespace {
// SDL maximises a borderless window to the whole monitor (it answers WM_GETMINMAXINFO with the screen size), which covers the
// taskbar. With the custom frame on, this procedure runs after SDL's and shrinks the maximised rectangle to the monitor's work
// area; an auto-hide taskbar keeps a 1 pixel strip on its edge so the pointer can still reveal it.
LRESULT CALLBACK work_area_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
  const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
  if (msg == WM_GETMINMAXINFO && !(GetWindowLongW(hwnd, GWL_STYLE) & WS_CAPTION)) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
      RECT work = mi.rcWork;
      const UINT edges[4] = {ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM};
      for (UINT edge : edges) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.uEdge = edge;
        abd.rc = mi.rcMonitor;
        if (!SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &abd)) continue;
        if (edge == ABE_LEFT) work.left += 1;
        if (edge == ABE_TOP) work.top += 1;
        if (edge == ABE_RIGHT) work.right -= 1;
        if (edge == ABE_BOTTOM) work.bottom -= 1;
      }
      auto* info = reinterpret_cast<MINMAXINFO*>(lp);
      info->ptMaxPosition.x = work.left - mi.rcMonitor.left;   // relative to the monitor
      info->ptMaxPosition.y = work.top - mi.rcMonitor.top;
      info->ptMaxSize.x = work.right - work.left;
      info->ptMaxSize.y = work.bottom - work.top;
      if (info->ptMaxTrackSize.x < info->ptMaxSize.x) info->ptMaxTrackSize.x = info->ptMaxSize.x;
      if (info->ptMaxTrackSize.y < info->ptMaxSize.y) info->ptMaxTrackSize.y = info->ptMaxSize.y;
    }
  }
  return r;
}
}  // namespace
#endif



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
#ifdef _WIN32
  if (impl_ && impl_->subclassed) RemoveWindowSubclass(static_cast<HWND>(native_handle()), work_area_proc, 1);
#endif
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
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT && impl_->auto_look) set_looking(true);
    if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT && impl_->auto_look) set_looking(false);
    if (e.type == SDL_EVENT_MOUSE_MOTION && impl_->looking) {
      impl_->mouse_dx += e.motion.xrel;
      impl_->mouse_dy += e.motion.yrel;
    }
    if (e.type == SDL_EVENT_MOUSE_WHEEL) impl_->wheel += e.wheel.y;
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && impl_->looking) set_looking(false);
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

bool Window::input_down(InputKey k) const {
  using K = InputKey;
  if (k >= K::MouseLeft && k <= K::MouseX2) {
    const SDL_MouseButtonFlags b = SDL_GetMouseState(nullptr, nullptr);
    const SDL_MouseButtonFlags m[] = {SDL_BUTTON_LMASK, SDL_BUTTON_RMASK, SDL_BUTTON_MMASK, SDL_BUTTON_X1MASK, SDL_BUTTON_X2MASK};
    return (b & m[size_t(k) - size_t(K::MouseLeft)]) != 0;
  }
  if (SDL_GetKeyboardFocus() != impl_->win) return false;
  const bool* st = SDL_GetKeyboardState(nullptr);
  if (k >= K::A && k <= K::Z) return st[SDL_SCANCODE_A + (int(k) - int(K::A))];
  if (k == K::Num0) return st[SDL_SCANCODE_0];
  if (k >= K::Num1 && k <= K::Num9) return st[SDL_SCANCODE_1 + (int(k) - int(K::Num1))];
  if (k >= K::F1 && k <= K::F12) return st[SDL_SCANCODE_F1 + (int(k) - int(K::F1))];
  if (k == K::Keypad0) return st[SDL_SCANCODE_KP_0];
  if (k >= K::Keypad1 && k <= K::Keypad9) return st[SDL_SCANCODE_KP_1 + (int(k) - int(K::Keypad1))];
  switch (k) {
    case K::Space: return st[SDL_SCANCODE_SPACE];
    case K::Enter: return st[SDL_SCANCODE_RETURN];
    case K::Escape: return st[SDL_SCANCODE_ESCAPE];
    case K::Tab: return st[SDL_SCANCODE_TAB];
    case K::Backspace: return st[SDL_SCANCODE_BACKSPACE];
    case K::Insert: return st[SDL_SCANCODE_INSERT];
    case K::Delete: return st[SDL_SCANCODE_DELETE];
    case K::Home: return st[SDL_SCANCODE_HOME];
    case K::End: return st[SDL_SCANCODE_END];
    case K::PageUp: return st[SDL_SCANCODE_PAGEUP];
    case K::PageDown: return st[SDL_SCANCODE_PAGEDOWN];
    case K::Up: return st[SDL_SCANCODE_UP];
    case K::Down: return st[SDL_SCANCODE_DOWN];
    case K::Left: return st[SDL_SCANCODE_LEFT];
    case K::Right: return st[SDL_SCANCODE_RIGHT];
    case K::Shift: return st[SDL_SCANCODE_LSHIFT] || st[SDL_SCANCODE_RSHIFT];
    case K::Ctrl: return st[SDL_SCANCODE_LCTRL] || st[SDL_SCANCODE_RCTRL];
    case K::Alt: return st[SDL_SCANCODE_LALT] || st[SDL_SCANCODE_RALT];
    case K::Minus: return st[SDL_SCANCODE_MINUS];
    case K::Equals: return st[SDL_SCANCODE_EQUALS];
    case K::LeftBracket: return st[SDL_SCANCODE_LEFTBRACKET];
    case K::RightBracket: return st[SDL_SCANCODE_RIGHTBRACKET];
    case K::Semicolon: return st[SDL_SCANCODE_SEMICOLON];
    case K::Apostrophe: return st[SDL_SCANCODE_APOSTROPHE];
    case K::Comma: return st[SDL_SCANCODE_COMMA];
    case K::Period: return st[SDL_SCANCODE_PERIOD];
    case K::Slash: return st[SDL_SCANCODE_SLASH];
    case K::Backslash: return st[SDL_SCANCODE_BACKSLASH];
    case K::Grave: return st[SDL_SCANCODE_GRAVE];
    case K::KeypadPlus: return st[SDL_SCANCODE_KP_PLUS];
    case K::KeypadMinus: return st[SDL_SCANCODE_KP_MINUS];
    case K::KeypadEnter: return st[SDL_SCANCODE_KP_ENTER];
    default: return false;
  }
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
  if (on) SDL_GetMouseState(&impl_->look_x, &impl_->look_y);
  SDL_SetWindowRelativeMouseMode(impl_->win, on);
  // In relative mode SDL still moves its own pointer position (clamped to the window) and leaves the cursor there afterwards;
  // put it back where looking started so it does not reappear over another panel.
  if (!on) SDL_WarpMouseInWindow(impl_->win, impl_->look_x, impl_->look_y);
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

bool Window::set_mode(Mode m) {
  SDL_Window* win = impl_->win;
  if (m == Mode::Windowed) return SDL_SetWindowFullscreen(win, false);
  if (m == Mode::Fullscreen) {
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    SDL_DisplayMode mode{};
    if (SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(win), w, h, 0.f, true, &mode) && SDL_SetWindowFullscreenMode(win, &mode) &&
        SDL_SetWindowFullscreen(win, true))
      return true;
  }
  return SDL_SetWindowFullscreenMode(win, nullptr) && SDL_SetWindowFullscreen(win, true);   // borderless: the desktop's own mode
}

void Window::set_resizable(bool on) { SDL_SetWindowResizable(impl_->win, on); }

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
#ifdef _WIN32
  if (on && !impl_->subclassed) {
    if (HWND hwnd = static_cast<HWND>(native_handle())) impl_->subclassed = SetWindowSubclass(hwnd, work_area_proc, 1, 0) != FALSE;
  }
#endif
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
