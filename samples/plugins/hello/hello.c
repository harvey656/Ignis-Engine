/* The sample native plugin (docs/PLUGINS.md): every hook of ABI v1 in plain C.
 * Build: any C compiler, as a shared library named by the manifest's "library" (libhello.so / hello.dll / libhello.dylib), next to hello.ignisplugin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ignis/plugin.h"

typedef struct Hello {
  IgnisPluginHost host;   /* a copy: the table stays valid until unload */
  uint64_t frames, simulated_frames;
  double seconds;
  uint32_t say_hi_every_second;
  float speed;
  int32_t clicks;
  char greeting[64];
  float tint[3];
  double next_hi;
} Hello;

static void say(const Hello* h, uint32_t level, const char* msg) {
  if (h->host.log) h->host.log(h->host.user, level, msg);
}

IGNIS_PLUGIN_EXPORT uint32_t ignis_plugin_abi(void) { return IGNIS_PLUGIN_ABI_VERSION; }

IGNIS_PLUGIN_EXPORT int ignis_plugin_load(const IgnisPluginHost* host, void** state) {
  if (!host || host->size < sizeof(IgnisPluginHost)) return 1; /* an older engine than this header: refuse */
  Hello* h = (Hello*)calloc(1, sizeof(Hello));
  if (!h) return 2;
  h->host = *host;
  h->speed = 1.0f;
  h->tint[0] = 1.0f; h->tint[1] = 0.55f; h->tint[2] = 0.2f;
  snprintf(h->greeting, sizeof h->greeting, "%s", "Hello from a plugin");
  char line[256];
  snprintf(line, sizeof line, "hello: loaded in the %s (Ignis %s)", host->context == IGNIS_PLUGIN_EDITOR ? "editor" : "game", host->engine_version);
  say(h, IGNIS_LOG_INFO, line);
  *state = h;
  return 0;
}

IGNIS_PLUGIN_EXPORT void ignis_plugin_unload(void* state) {
  Hello* h = (Hello*)state;
  char line[160];
  snprintf(line, sizeof line, "hello: unloaded after %llu frames (%llu simulated), %d clicks", (unsigned long long)h->frames,
           (unsigned long long)h->simulated_frames, (int)h->clicks);
  say(h, IGNIS_LOG_INFO, line);
  free(h);
}

IGNIS_PLUGIN_EXPORT void ignis_plugin_frame(void* state, const IgnisPluginFrame* f) {
  Hello* h = (Hello*)state;
  h->frames++;
  if (f->simulating) h->simulated_frames++;
  h->seconds = f->time;
  if (h->say_hi_every_second && f->time >= h->next_hi) {
    h->next_hi = f->time + 1.0;
    say(h, IGNIS_LOG_INFO, h->greeting);
  }
}

IGNIS_PLUGIN_EXPORT void ignis_plugin_editor_panel(void* state, const IgnisPluginUi* ui) {
  Hello* h = (Hello*)state;
  char line[128];
  ui->text(ui->user, "A native plugin, written in C.");
  snprintf(line, sizeof line, "Frames: %llu   (simulated: %llu)", (unsigned long long)h->frames, (unsigned long long)h->simulated_frames);
  ui->text_disabled(ui->user, line);
  ui->separator(ui->user, "Settings");
  ui->input_text(ui->user, "Greeting", h->greeting, sizeof h->greeting);
  ui->checkbox(ui->user, "Log it every second", &h->say_hi_every_second);
  ui->slider_float(ui->user, "Speed", &h->speed, 0.0f, 4.0f);
  ui->color_edit(ui->user, "Tint", h->tint);
  if (ui->button(ui->user, "Say hello")) {
    h->clicks++;
    say(h, IGNIS_LOG_INFO, h->greeting);
  }
  ui->same_line(ui->user);
  snprintf(line, sizeof line, "clicked %d time%s", (int)h->clicks, h->clicks == 1 ? "" : "s");
  ui->text_disabled(ui->user, line);
}
