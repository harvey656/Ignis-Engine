// Test plugin for lockstep (peer-to-peer) matches: a tiny deterministic simulation (a position per player moved by its input, a shared random number generator) that
// implements every ignis_script_p2p_* export, with rollback support (save / load).
#include <cstring>

#include "ignis/script.h"

namespace {
struct State {
  uint32_t frame = 0;
  uint32_t players = 0;
  int32_t pos[8] = {};
  uint64_t rng = 1;
  uint32_t steps_called = 0;   // not part of the state
} g;
uint32_t next_rand(State& s) { s.rng = s.rng * 6364136223846793005ULL + 1442695040888963407ULL; return uint32_t(s.rng >> 33); }
struct Saved { uint32_t frame, players; int32_t pos[8]; uint64_t rng; };
}  // namespace

extern "C" {
IGNIS_SCRIPT_EXPORT uint32_t ignis_script_abi(void) { return IGNIS_SCRIPT_ABI_VERSION; }
IGNIS_SCRIPT_EXPORT int ignis_script_start(IgnisScriptContext*) { g = State(); return 0; }
IGNIS_SCRIPT_EXPORT void ignis_script_stop(IgnisScriptContext*) {}

IGNIS_SCRIPT_EXPORT void ignis_script_update(IgnisScriptContext* c) {
  IgnisP2PStats st{};
  if (!c->host->p2p_stats || !c->host->p2p_stats(c->host->user, &st) || st.phase != 3) return;
  const uint8_t in[2] = {uint8_t(int8_t(c->input.key_down[IGNIS_KEY_D] - c->input.key_down[IGNIS_KEY_A])), uint8_t(int8_t(c->input.key_down[IGNIS_KEY_S] - c->input.key_down[IGNIS_KEY_W]))};
  c->host->p2p_input(c->host->user, in, 2);
}

IGNIS_SCRIPT_EXPORT void ignis_script_p2p_event(IgnisScriptContext* c, uint32_t kind, uint32_t slot, uint32_t value) {
  if (kind == 1) {
    IgnisP2PStats st{};
    c->host->p2p_stats(c->host->user, &st);
    g = State();
    g.players = value > 8 ? 8 : value;
    g.rng = st.seed | 1;
    (void)slot;
  }
}

IGNIS_SCRIPT_EXPORT void ignis_script_p2p_step(IgnisScriptContext*, uint32_t, const IgnisP2PInput* inputs, uint32_t count) {
  for (uint32_t p = 0; p < count && p < 8; ++p) {
    if (inputs[p].active && inputs[p].size >= 1) g.pos[p] += int8_t(inputs[p].data[0]);
    g.pos[p] += int32_t(next_rand(g) % 3);
  }
  ++g.frame;
  ++g.steps_called;
}

IGNIS_SCRIPT_EXPORT uint64_t ignis_script_p2p_checksum(IgnisScriptContext*) {
  uint64_t h = 0xcbf29ce484222325ULL;
  auto mix = [&](uint64_t v) { for (int i = 0; i < 8; ++i) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x100000001b3ULL; } };
  mix(g.frame);
  for (int i = 0; i < 8; ++i) mix(uint64_t(uint32_t(g.pos[i])));
  mix(g.rng);
  return h;
}

IGNIS_SCRIPT_EXPORT uint32_t ignis_script_p2p_save(IgnisScriptContext*, uint8_t* out, uint32_t capacity) {
  Saved s{};
  s.frame = g.frame; s.players = g.players; std::memcpy(s.pos, g.pos, sizeof(s.pos)); s.rng = g.rng;
  if (capacity >= sizeof(s)) std::memcpy(out, &s, sizeof(s));
  return sizeof(s);
}

IGNIS_SCRIPT_EXPORT void ignis_script_p2p_load(IgnisScriptContext*, const uint8_t* data, uint32_t size) {
  Saved s{};
  if (size < sizeof(s)) return;
  std::memcpy(&s, data, sizeof(s));
  g.frame = s.frame; g.players = s.players; std::memcpy(g.pos, s.pos, sizeof(s.pos)); g.rng = s.rng;
}
}
