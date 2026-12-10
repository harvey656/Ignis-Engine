// The project manifest: `<project>/.ignisproject`, a small JSON file that makes a folder an Ignis project. The launcher reads it to list, open and pin projects
// to an engine version; ignis_run and the editor accept it as --project. Format (version 1):
//
//   { "format": "ignis-project", "version": 1, "name": "Beacon Hunt", "description": "...",
//     "engine": "0.0.1",                       // the engine version the project was made with / opens with
//     "main_scene": "scenes/main.json",        // played by ignis_run (optional)
//     "editor_project": "project.ignis",       // opened by the editor (optional; default project.ignis)
//     "script": "script/target/release/libbeacons.so",   // optional script plugin; "{lib}" expands to the platform's prefix/extension: "script/target/release/{lib:beacons}"
//     "thumbnail": "thumbnail.png" }           // optional, shown on the launcher's card
//
// Every path is relative to the manifest's folder and must stay inside it (no absolute paths, no "..", no drive letters, no backslashes): that is what keeps a
// project self-contained -- the launcher and the engine never read or write outside the project folder on its behalf.
#pragma once
#include <string>

namespace ignis {

struct ProjectManifest {
  std::string name, description;
  std::string engine;            // "major.minor.patch" the project is pinned to
  std::string main_scene;        // "" = none
  std::string editor_project;    // "" = the default, project.ignis
  std::string script;            // "" = none; may contain "{lib:NAME}"
  std::string thumbnail;         // "" = none
};

// True if `rel` is a safe relative path inside the project (non-empty, '/' separated, no "..", not absolute, no ':' or '\\' or control characters).
bool project_path_is_safe(const std::string& rel);
// "{lib:NAME}" -> "libNAME.so" / "NAME.dll" / "libNAME.dylib" (the platform's cdylib file name); other text is unchanged.
std::string expand_script_path(const std::string& script);
// "a.b.c" with non-negative numbers; sets the three parts.
bool parse_version(const std::string& s, int out[3]);

// Parses and validates; false + *error (names the offending key) on any problem.
bool parse_project_manifest(const std::string& text, ProjectManifest* out, std::string* error);
bool load_project_manifest(const std::string& path, ProjectManifest* out, std::string* error);
std::string project_manifest_to_string(const ProjectManifest& m);

}  // namespace ignis
