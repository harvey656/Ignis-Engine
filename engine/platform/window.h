// Thin SDL3 window wrapper. Knows nothing about Vulkan types (handles pass as void*/uint64_t)
// so the platform layer can be reused by other backends.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ignis {

// Which graphics API the window will be used with (SDL needs to know at creation time for some APIs).
enum class WindowApi { Vulkan, None /* D3D12 / CPU: plain native window */ };

enum class Key { W, A, S, D, Q, E, Space, Shift, Ctrl };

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
  // Input, valid after pump(). Holding the right mouse button captures the mouse (relative mode) for looking around.
  bool key_down(Key k) const;
  void consume_mouse_delta(float& dx, float& dy);  // motion accumulated since the last call (only while looking)
  bool looking() const;                            // right button held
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
