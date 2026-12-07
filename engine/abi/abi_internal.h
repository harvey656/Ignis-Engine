// C++-side access to the object behind an IgnisWorld handle, for engine code that links the ABI library (the runtime
// host, the renderer glue). Not part of the stable C ABI.
#pragma once
#include "core/ecs.h"
#include "ignis/ignis.h"
#include "scene/scene.h"

namespace ignis {
World& cpp_world(IgnisWorld* w);
SceneSchema& cpp_schema(IgnisWorld* w);
}  // namespace ignis
