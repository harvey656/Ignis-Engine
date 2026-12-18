// The GiVolume component (docs/GLOBAL_ILLUMINATION.md): a box of Lumina GI irradiance probes centred on its entity. Surfaces inside it get
// their diffuse ambient light from the probes (bounced light) instead of the sky. Registered with the core components; GiSystem
// (gi/gi_system.h) runs it in ignis_run and the editor.
#pragma once
#include <cstdint>

namespace ignis {

struct GiVolume {
  float size[3] = {16.f, 8.f, 16.f};   // the box (m, world axes), centred on the entity's position
  float spacing = 2.f;                 // between probes (m); the grid is at most 64 probes along an axis and 32768 in all
  uint32_t rays = 128;                 // per probe update (16..1024)
  uint32_t probes_per_frame = 256;     // probes traced each frame (0: all)
  float intensity = 1.f;               // scales the bounced light
  float hysteresis = 0.95f;            // how much of the old value an update keeps (smoother, slower to react)
  uint32_t enabled = 1;
};

}  // namespace ignis
