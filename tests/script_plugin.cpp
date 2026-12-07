// Test script plugin (C++ flavour). Built three times: IGNIS_TEST_VARIANT 1 and 2 place a cube at x = 1 / x = 2 and spin it; 3 fails to start.
#include <cstring>

#include "ignis/script.h"

#ifndef IGNIS_TEST_VARIANT
#define IGNIS_TEST_VARIANT 1
#endif

namespace {
IgnisEntity g_cube;
}

extern "C" {
IGNIS_SCRIPT_EXPORT uint32_t ignis_script_abi(void) { return IGNIS_SCRIPT_ABI_VERSION; }

IGNIS_SCRIPT_EXPORT int ignis_script_start(IgnisScriptContext* c) {
  if (IGNIS_TEST_VARIANT == 3) { c->host->log(c->host->user, "variant 3 refuses to start"); return 3; }
  const IgnisApi* api = c->api;
  if (api->entity_create(c->world, &g_cube) != IGNIS_OK) return 1;
  IgnisTransform t{};
  t.rotation[3] = 1.f;
  t.scale[0] = t.scale[1] = t.scale[2] = 1.f;
  IgnisMeshRenderer mr{c->host->mesh_primitive(c->host->user, IGNIS_PRIMITIVE_CUBE), IGNIS_NO_ASSET};
  api->component_add(c->world, g_cube, c->core.transform, &t);
  api->component_add(c->world, g_cube, c->core.mesh_renderer, &mr);
  c->render.bloom = IGNIS_TEST_VARIANT;  // lets the host test see which variant is running
  return 0;
}

IGNIS_SCRIPT_EXPORT void ignis_script_update(IgnisScriptContext* c) {
  auto* t = static_cast<IgnisTransform*>(c->api->component_get(c->world, g_cube, c->core.transform));
  if (!t) return;
  t->position[0] = float(IGNIS_TEST_VARIANT);
  t->position[1] = float(c->frame);  // frame counter is visible to the host test
}

IGNIS_SCRIPT_EXPORT void ignis_script_stop(IgnisScriptContext* c) { c->api->entity_destroy(c->world, g_cube); }
}
