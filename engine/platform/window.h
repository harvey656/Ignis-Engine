// Thin SDL3 window wrapper. Knows nothing about Vulkan types (handles pass as void*/uint64_t)
// so the platform layer can be reused by other backends.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ignis {

// Which graphics API the window will be used with (SDL needs to know at creation time for some APIs).
enum class WindowApi { Vulkan, None /* D3D12 / CPU: plain native window */ };

enum class Key { W, A, S, D, Q, E, Space, Shift, Ctrl, Up, Down, Left, Right, R, F, Num1, Num2, Num3, Num4 };
enum class InputKey : uint16_t;   // scene/input_map.h: every named key and mouse button

class Window {
public:
  // Returns nullptr (and sets *error) when no display / SDL failure.
  static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height,
                                        std::string* error = nullptr, WindowApi api = WindowApi::Vulkan);
  ~Window();
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  // Pump OS events. Returns false once the user asked to quit (close button / Escape).
  bool pump();
  // Tools (the editor) take over input: the hook sees every SDL_Event (as `const SDL_Event*`) before the window handles it;
  // set_quit_on_escape(false) stops Esc from quitting; set_auto_look(false) stops the right mouse button from capturing
  // the mouse by itself (call set_looking() instead).
  void set_event_hook(std::function<void(const void* sdl_event)> hook);
  void set_quit_on_escape(bool on);
  void set_auto_look(bool on);
  void set_looking(bool on);   // relative mouse mode on/off; mouse deltas accumulate while on
  void* sdl_window() const;    // SDL_Window*
  void set_title(const std::string& title);
  // With interception on, the close button / quit request no longer ends pump(); poll consume_close_request() instead.
  void set_intercept_close(bool on);
  bool consume_close_request();
  // Input, valid after pump(). Holding the right mouse button captures the mouse (relative mode) for looking around.
  bool key_down(Key k) const;
  bool input_down(InputKey k) const;   // any named key or mouse button (scene/input_map.h), for input actions; false while the window has no keyboard focus
  void consume_mouse_delta(float& dx, float& dy);  // motion accumulated since the last call (only while looking)
  bool looking() const;                            // right button held
  // The pointer in drawable pixels (top-left origin; the same space as pixel_size()), the buttons held now (bit 0 left, 1 right, 2 middle) and the wheel
  // travel (notches, up positive) accumulated since the last call.
  struct PointerState { float x = 0, y = 0, wheel = 0; uint32_t buttons = 0; bool inside = false; };
  PointerState consume_pointer();
  void minimize();  // asks the window system to iconify / restore; a window manager may ignore it (pixel_size() reports what happened)
  void restore();
  void maximize();
  bool maximized() const;
  // Display mode: Windowed, Borderless (covers the display, the desktop's resolution) or Fullscreen (the display switches to the closest mode to the
  // window's size). False when the system refused (a fullscreen mode falls back to borderless first).
  enum class Mode { Windowed, Borderless, Fullscreen };
  bool set_mode(Mode m);
  void set_resizable(bool on);
  // Custom frame (the editor draws its own title bar): no system border; the window system asks `hit` what lies under a point (window
  // coordinates, as SDL and Dear ImGui use them: not pixels on a HiDPI display). Edges `border` wide resize the window while it is not
  // maximized, whatever `hit` says.
  // Off again restores the system frame. The window system may ignore the request (some Wayland compositors draw their own frame anyway).
  enum class HitArea { Normal, Drag };
  void set_custom_frame(bool on, std::function<HitArea(float x, float y)> hit = {}, float border = 6.f);
  bool custom_frame() const;
  void resize(uint32_t w, uint32_t h);              // request a new client size
  void pixel_size(uint32_t& w, uint32_t& h) const;  // drawable size in pixels (HiDPI aware)

  // Native window handle: the Win32 HWND on Windows (for D3D12 swapchains), nullptr elsewhere.
  void* native_handle() const;

#ifdef IGNIS_WITH_VULKAN
  std::vector<std::string> vulkan_instance_extensions() const;
  // VkInstance in, VkSurfaceKHR out (as raw handles). Returns 0 on failure.
  uint64_t create_vulkan_surface(void* vk_instance) const;
#endif
  const char* video_driver() const;

private:
  Window() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ignis
