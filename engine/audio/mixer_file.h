// Project mixer file (mixer.json): the whole bus graph as data, so a project can ship its own mixer instead of the default one.
//
//   { "format": "ignis-mixer", "version": 1,
//     "nodes": [ { "name": "sfx", "type": "input" }, { "name": "sfx_bus", "type": "gain", "params": { "gain_db": -3 } }, ...,
//                { "name": "master", "type": "gain" } ],
//     "edges": [ { "from": "sfx", "to": "sfx_bus" }, { "from": "voice", "to": "duck", "sidechain": true }, { "from": "a", "to": "b", "gain": 0.5 } ] }
//
// Node channel counts follow the engine's output layout (override per node with "channels"). A "master" node is required.
#pragma once
#include <string>

#include "audio/engine.h"
#include "scene/json.h"

namespace ignis::audio {

// Replaces the engine's mixer graph with the one described. The document is validated on a scratch graph first, so on failure (*err says why) the running
// mixer is left untouched. Playing voices keep their bus (or end up on a node of the same name when it still exists).
bool apply_mixer(Engine& engine, const json::Value& doc, std::string* err = nullptr);
bool load_mixer_file(Engine& engine, const std::string& path, std::string* err = nullptr);
json::Value mixer_to_json(const Graph& g);
bool save_mixer_file(const Graph& g, const std::string& path, std::string* err = nullptr);

}  // namespace ignis::audio
