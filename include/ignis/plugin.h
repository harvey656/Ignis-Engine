/* Ignis plugin ABI v1 -- how a native plugin extends the engine (docs/PLUGINS.md).
 *
 * A plugin is a folder with a manifest, `<name>.ignisplugin` (JSON), and a shared library (.dll / .so / .dylib) that exports the C functions below.
 * Plugins are found in the engine's `plugins/` folder and in a project's `plugins/` folder (a project's copy of a plugin wins over the engine's);
 * which ones are on is kept per project in `config/plugins.json` and changed in the editor's Plugins window.
 *
 * This first version gives lifecycle hooks only: load, a call every frame, an editor panel, unload. Everything happens on the main thread. The
 * tables a plugin receives start with their size and only ever grow at the end, so a plugin built against this header keeps working with later
 * engines of the same major ABI version; check `size` before using a member added after the first release.
 *
 * Exports (C linkage; IGNIS_PLUGIN_EXPORT):
 *   uint32_t ignis_plugin_abi(void)                                                     required: return IGNIS_PLUGIN_ABI_VERSION
 *   int      ignis_plugin_load(const IgnisPluginHost* host, void** state)               required: 0 = loaded; anything else refuses (log why)
 *   void     ignis_plugin_unload(void* state)                                           optional: before the library is closed
 *   void     ignis_plugin_frame(void* state, const IgnisPluginFrame* frame)             optional: once per frame (editor and game)
 *   void     ignis_plugin_editor_panel(void* state, const IgnisPluginUi* ui)            optional: draws the plugin's panel in the editor */
#ifndef IGNIS_PLUGIN_H
#define IGNIS_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#define IGNIS_PLUGIN_EXPORT __declspec(dllexport)
#else
#define IGNIS_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

#define IGNIS_PLUGIN_ABI_VERSION 1

/* Where the plugin runs. A manifest lists the contexts it wants ("editor", "runtime"); it is only loaded there. */
enum { IGNIS_PLUGIN_EDITOR = 1, IGNIS_PLUGIN_RUNTIME = 2 };
/* Log levels for IgnisPluginHost::log. */
enum { IGNIS_LOG_INFO = 0, IGNIS_LOG_WARNING = 1, IGNIS_LOG_ERROR = 2 };

/* What the engine tells a plugin at load. Valid until ignis_plugin_unload returns (copy the strings to keep them). */
typedef struct IgnisPluginHost {
  uint32_t size;            /* sizeof(IgnisPluginHost) of the engine */
  uint32_t abi_version;     /* IGNIS_PLUGIN_ABI_VERSION of the engine */
  const char* engine_version;   /* "0.1.2" */
  const char* plugin_id;        /* the manifest's id */
  const char* plugin_dir;       /* the plugin's folder (absolute) */
  const char* project_dir;      /* the open project's folder (absolute), "" without one */
  uint32_t context;             /* IGNIS_PLUGIN_EDITOR or IGNIS_PLUGIN_RUNTIME */
  void* user;
  /* A line in the editor's Console / the game's stderr, prefixed with the plugin's name. */
  void (*log)(void* user, uint32_t level, const char* message);
} IgnisPluginHost;

/* Per frame. */
typedef struct IgnisPluginFrame {
  uint32_t size;            /* sizeof(IgnisPluginFrame) */
  uint32_t context;         /* IGNIS_PLUGIN_EDITOR or IGNIS_PLUGIN_RUNTIME */
  uint64_t frame;           /* frames since the plugin was loaded */
  double time;              /* seconds since the plugin was loaded */
  float dt;                 /* seconds since the previous frame (real time) */
  uint32_t simulating;      /* editor: 1 while Simulate runs; game: 1 */
} IgnisPluginFrame;

/* The editor panel: a small immediate-mode UI, so plugins need no UI library and no matching compiler. Call these only inside
 * ignis_plugin_editor_panel, with `ui->user` as the first argument. Labels must be unique within the panel (text after "##" is not shown). */
typedef struct IgnisPluginUi {
  uint32_t size;            /* sizeof(IgnisPluginUi) */
  void* user;
  void (*text)(void* user, const char* text);
  void (*text_disabled)(void* user, const char* text);
  void (*separator)(void* user, const char* title);                  /* a line, with a title when not NULL / "" */
  void (*same_line)(void* user);                                     /* the next widget goes on this line */
  uint32_t (*button)(void* user, const char* label);                 /* 1 on the frame it was clicked */
  uint32_t (*checkbox)(void* user, const char* label, uint32_t* value);   /* 1 when *value changed */
  uint32_t (*slider_float)(void* user, const char* label, float* value, float min, float max);   /* 1 when *value changed */
  uint32_t (*drag_int)(void* user, const char* label, int32_t* value, int32_t min, int32_t max);  /* 1 when *value changed */
  uint32_t (*input_text)(void* user, const char* label, char* buffer, uint32_t capacity);       /* 1 when the text changed; NUL-terminated */
  uint32_t (*color_edit)(void* user, const char* label, float rgb[3]);   /* 1 when changed; 0..1 sRGB */
} IgnisPluginUi;

/* What a plugin exports (declared so the compiler checks the signatures; the engine itself defines IGNIS_PLUGIN_HOST_SIDE and skips them). */
#ifndef IGNIS_PLUGIN_HOST_SIDE
IGNIS_PLUGIN_EXPORT uint32_t ignis_plugin_abi(void);
IGNIS_PLUGIN_EXPORT int ignis_plugin_load(const IgnisPluginHost* host, void** state);
IGNIS_PLUGIN_EXPORT void ignis_plugin_unload(void* state);
IGNIS_PLUGIN_EXPORT void ignis_plugin_frame(void* state, const IgnisPluginFrame* frame);
IGNIS_PLUGIN_EXPORT void ignis_plugin_editor_panel(void* state, const IgnisPluginUi* ui);
#endif

#ifdef __cplusplus
}
#endif
#endif /* IGNIS_PLUGIN_H */
