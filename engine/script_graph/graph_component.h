// The ScriptGraph component (docs/VISUAL_SCRIPTING.md): runs a .igscript graph on its entity. Registered with the core components, so every
// scene can use it; the script runtime (ignis_run, editor Play) runs the graphs (script/graph_system.h).
#pragma once
#include <cstdint>

namespace ignis {

struct ScriptGraph {
  char file[128] = {};    // the .igscript, relative to the project / scene folder (or absolute)
  uint32_t enabled = 1;   // 0: not run (an instance already running is stopped)
  uint32_t seed = 0;      // random numbers (0: derived from the entity)
  uint32_t status = 0;    // written by the runtime: 0 not started, 1 running, 2 the file is missing or has errors
};

}  // namespace ignis
