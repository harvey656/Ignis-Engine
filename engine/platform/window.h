// Thin SDL3 window wrapper. Knows nothing about Vulkan types (handles pass as void*/uint64_t)
// so the platform layer can be reused by other backends.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ignis {

class Window {
public:
  // Returns nullptr (and sets *error) when no display / SDL failure.
  static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height,
                                        std::string* error = nullptr);
  ~Window();
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  // Pump OS events. Returns false once the user asked to quit (close button / Escape).
  bool pump();
  void resize(uint32_t w, uint32_t h);              // request a new client size
  void pixel_size(uint32_t& w, uint32_t& h) const;  // drawable size in pixels (HiDPI aware)

  std::vector<std::string> vulkan_instance_extensions() const;
  // VkInstance in, VkSurfaceKHR out (as raw handles). Returns 0 on failure.
  uint64_t create_vulkan_surface(void* vk_instance) const;
  const char* video_driver() const;

private:
  Window() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ignis
