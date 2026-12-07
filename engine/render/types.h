// Backend-neutral render types shared by the render graph and backends.
#pragma once
#include <cstdint>

namespace ignis {

enum class QueueType : uint8_t { Graphics, AsyncCompute };

enum class Format : uint8_t { Undefined, RGBA8_UNORM, RGBA8_SRGB, BGRA8_UNORM, BGRA8_SRGB, RGBA16_FLOAT, R32_FLOAT, D32_FLOAT, RGBA32_FLOAT };

// How a pass touches a resource. The graph derives layout/barrier transitions from these.
enum class Usage : uint8_t {
  Undefined,
  ShaderRead,     // sampled / read-only in shaders
  ColorTarget,    // color attachment (write)
  DepthTarget,    // depth attachment (write)
  StorageRead,    // storage image / storage buffer, read
  StorageWrite,   // storage image / storage buffer, write
  UniformRead,    // buffers only
  VertexRead,     // buffers only (graphics queue)
  IndirectRead,   // buffers only
  TransferSrc,
  TransferDst,
  Present,        // final state of a presentable image
  Count_
};

constexpr bool is_write_usage(Usage u) {
  return u == Usage::ColorTarget || u == Usage::DepthTarget || u == Usage::StorageWrite || u == Usage::TransferDst;
}
constexpr uint32_t usage_bit(Usage u) { return 1u << static_cast<uint32_t>(u); }

struct ImageDesc {
  uint32_t width = 0;
  uint32_t height = 0;
  Format format = Format::Undefined;
  friend bool operator==(const ImageDesc&, const ImageDesc&) = default;
};

constexpr uint32_t bytes_per_pixel(Format f) {
  switch (f) {
    case Format::RGBA32_FLOAT: return 16;
    case Format::RGBA16_FLOAT: return 8;
    case Format::Undefined: return 0;
    default: return 4;
  }
}

}  // namespace ignis
