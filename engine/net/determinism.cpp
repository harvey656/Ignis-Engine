#include "net/determinism.h"

#include <functional>

namespace ignis::net {

static void hash_field(Hasher& h, const FieldDesc& f, const std::byte* base) {
  const std::byte* p = base + f.offset;
  auto elem = [&](const std::byte* q) {
    switch (f.type) {
      case FieldType::Bool: case FieldType::I8: case FieldType::U8: h.u8(uint8_t(*q)); break;
      case FieldType::I16: case FieldType::U16: { uint16_t v; std::memcpy(&v, q, 2); h.u8(uint8_t(v)); h.u8(uint8_t(v >> 8)); break; }
      case FieldType::I32: case FieldType::U32: { uint32_t v; std::memcpy(&v, q, 4); h.u32(v); break; }
      case FieldType::I64: case FieldType::U64: { uint64_t v; std::memcpy(&v, q, 8); h.u64(v); break; }
      case FieldType::F32: { float v; std::memcpy(&v, q, 4); h.f32(v); break; }
      case FieldType::F64: { double v; std::memcpy(&v, q, 8); h.f64(v); break; }
      case FieldType::Entity: { Entity e; std::memcpy(&e, q, sizeof(Entity)); h.u32(e.index); h.u32(e.generation); break; }
      case FieldType::String: break;
    }
  };
  if (f.type == FieldType::String) {   // `count` bytes of capacity; only up to the terminator counts
    uint32_t n = 0;
    while (n < f.count && p[n] != std::byte{0}) ++n;
    h.u32(n);
    h.bytes(p, n);
    return;
  }
  size_t sz = 1;
  switch (f.type) {
    case FieldType::I16: case FieldType::U16: sz = 2; break;
    case FieldType::I32: case FieldType::U32: case FieldType::F32: sz = 4; break;
    case FieldType::I64: case FieldType::U64: case FieldType::F64: sz = 8; break;
    case FieldType::Entity: sz = sizeof(Entity); break;
    default: break;
  }
  for (uint32_t i = 0; i < (f.count ? f.count : 1); ++i) elem(p + i * sz);
}

uint64_t world_checksum(World& world, const SceneSchema& schema, const std::vector<ComponentId>& components, const std::vector<ComponentId>& skip) {
  uint64_t sum = 0;
  uint32_t count = 0;
  world.for_each_entity([&](Entity e) {
    for (ComponentId s : skip)
      if (world.has_raw(e, s)) return;
    Hasher h;
    bool any = false;
    h.u32(e.index);
    h.u32(e.generation);
    for (ComponentId c : components) {
      if (!world.has_raw(e, c)) continue;
      const auto* fields = schema.fields(c);
      if (!fields) continue;
      any = true;
      h.u32(c);
      const std::byte* base = static_cast<const std::byte*>(world.get_raw(e, c));
      for (const FieldDesc& f : *fields) hash_field(h, f, base);
    }
    if (!any) return;
    sum += h.digest();   // commutative: storage order does not matter
    ++count;
  });
  Hasher out;
  out.u64(sum);
  out.u32(count);
  return out.digest();
}

bool check_repeatable(const std::function<uint64_t()>& run, std::string* why, int runs) {
  const uint64_t first = run();
  for (int i = 1; i < runs; ++i) {
    const uint64_t again = run();
    if (again != first) {
      if (why) *why = "run " + std::to_string(i) + " gave a different checksum (" + std::to_string(again) + " vs " + std::to_string(first) + ")";
      return false;
    }
  }
  return true;
}

}  // namespace ignis::net
