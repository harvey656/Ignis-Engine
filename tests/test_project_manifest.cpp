// The .ignisproject manifest: parsing, validation (the sandbox path rules), the script-name template and round-tripping.
#include <cstdio>
#include <filesystem>

#include "check.h"
#include "scene/project_manifest.h"
using namespace ignis;

static bool bad(const std::string& text, const char* needle) {
  ProjectManifest m;
  std::string err;
  const bool ok = parse_project_manifest(text, &m, &err);
  if (ok || err.find(needle) == std::string::npos) std::fprintf(stderr, "expected failure mentioning '%s', got ok=%d err='%s'\n", needle, ok, err.c_str());
  return !ok && err.find(needle) != std::string::npos;
}

int main() {
  // paths
  CHECK(project_path_is_safe("scenes/main.json") && project_path_is_safe("a") && project_path_is_safe("a/b.c/d"));
  CHECK(!project_path_is_safe("") && !project_path_is_safe("/etc/passwd") && !project_path_is_safe("../x") && !project_path_is_safe("a/../b") &&
        !project_path_is_safe("a//b") && !project_path_is_safe("./a") && !project_path_is_safe("a/") && !project_path_is_safe("C:/x") &&
        !project_path_is_safe("a\\b") && !project_path_is_safe(std::string("a\nb")));
  // versions
  int v[3];
  CHECK(parse_version("0.0.1", v) && v[0] == 0 && v[1] == 0 && v[2] == 1);
  CHECK(parse_version("12.3.456", v) && v[0] == 12 && v[2] == 456);
  CHECK(!parse_version("1.2", v) && !parse_version("1.2.3.4", v) && !parse_version("a.b.c", v) && !parse_version("1..3", v) && !parse_version("", v) && !parse_version("1.2.3-beta", v));
  // script template
#if defined(_WIN32)
  CHECK(expand_script_path("script/target/release/{lib:beacons}") == "script/target/release/beacons.dll");
#else
  CHECK(expand_script_path("script/target/release/{lib:beacons}") == "script/target/release/libbeacons.so");
#endif
  CHECK(expand_script_path("plain/path.so") == "plain/path.so");

  // a full manifest round-trips
  ProjectManifest m;
  std::string err;
  const std::string text = R"({"format":"ignis-project","version":1,"name":"Beacon Hunt","description":"walk and collect","engine":"0.0.1",
    "main_scene":"scenes/main.json","editor_project":"project.ignis","script":"script/target/release/{lib:beacons}","thumbnail":"thumbnail.png"})";
  CHECK(parse_project_manifest(text, &m, &err));
  CHECK(m.name == "Beacon Hunt" && m.engine == "0.0.1" && m.main_scene == "scenes/main.json" && m.editor_project == "project.ignis" && m.thumbnail == "thumbnail.png");
  ProjectManifest back;
  CHECK(parse_project_manifest(project_manifest_to_string(m), &back, &err));
  CHECK(back.name == m.name && back.description == m.description && back.engine == m.engine && back.main_scene == m.main_scene && back.script == m.script);
  // the minimum
  CHECK(parse_project_manifest(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1"})", &m, &err) && m.main_scene.empty() && m.script.empty());

  // rejections, each naming the problem
  CHECK(bad("not json", "JSON"));
  CHECK(bad("[]", "object"));
  CHECK(bad(R"({"version":1,"name":"x","engine":"0.0.1"})", "format"));
  CHECK(bad(R"({"format":"other","version":1,"name":"x","engine":"0.0.1"})", "format"));
  CHECK(bad(R"({"format":"ignis-project","version":2,"name":"x","engine":"0.0.1"})", "version"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"engine":"0.0.1"})", "name"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"","engine":"0.0.1"})", "name"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x"})", "engine"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"latest"})", "engine"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1","nope":1})", "nope"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":3,"engine":"0.0.1"})", "name"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1","main_scene":"../outside.json"})", "main_scene"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1","script":"/usr/lib/evil.so"})", "script"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1","thumbnail":"C:/x.png"})", "thumbnail"));
  CHECK(bad(R"({"format":"ignis-project","version":1,"name":"x","engine":"0.0.1","editor_project":"a\\b"})", "editor_project"));
  std::puts("project manifest ok");
  // the sample projects shipped with the engine are pinned to this engine version (bump them together with project(... VERSION))
  {
    int n = 0;
    for (const auto& d : std::filesystem::directory_iterator(IGNIS_SAMPLE_PROJECTS)) {
      const auto f = d.path() / ".ignisproject";
      if (!std::filesystem::exists(f)) continue;
      ProjectManifest m;
      std::string err;
      CHECK(load_project_manifest(f.string(), &m, &err));
      if (m.engine != IGNIS_VERSION) std::fprintf(stderr, "%s is pinned to %s, the engine is %s\n", f.string().c_str(), m.engine.c_str(), IGNIS_VERSION);
      CHECK(m.engine == IGNIS_VERSION);
      ++n;
    }
    CHECK(n >= 7);
  }
  return 0;
}
