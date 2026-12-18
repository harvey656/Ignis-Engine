# Open World

A starting point for an open-world game: a 2 km valley (1025 x 1025 height samples, 2 m apart) with six texture layers (grass, rock, sand, snow, dirt,
forest floor), lakes, forests of conifers and broadleaf trees, bushes and rocks, wind, the physical sky with volumetric clouds and weather, and a third-person
player on a lake shore.

* Play: `ignis_run --project .ignisproject` (build the script first: `cargo build --release` in `script/`; without it the player has no visible
  body and the keys below do nothing). WASD walks, Shift runs, Space jumps, the mouse looks; Esc quits. `--fly` detaches the camera.
* Keys (input actions, Edit > Project Settings > Input): 1-4 clear / fair / cloudy / overcast weather, Q / E move the clock an hour.
* Editor: sculpt and paint the terrain (Terrain workspace; **Paint** has all six layers), move the `player` entity to change the start, set the time and
  weather in the Lighting workspace, then Play.
* Your own textures: in the `terrain` entity's **TerrainLayers** component, set `albedo0`..`albedo5` / `normal0`..`normal5` to image paths in the
  project (and `tile`, metres per repeat). Empty paths use the generated textures.
* Bounced light: the `lumina gi` entity's **GiVolume** keeps three levels of irradiance probes (4, 8 and 16 m apart) around the camera, traced
  within 6 ms a frame; see docs/GLOBAL_ILLUMINATION.md. `--no-gi` turns it off.
* Your game code: `script/src/lib.rs` (Rust). It already finds the player and follows it with a body; see docs/SCRIPTING.md and docs/CHARACTER.md.

Sizes to know: the terrain loads in full (heights, collider, all chunks) when the scene opens, so a much larger world is better split into several
terrains or a paged `height_tiles` terrain (no collision, no texture layers there yet; see docs/LIMITATIONS.md). Scatter meshes are built per 96 m
cell around the camera, and `config/settings.json` turns streaming on.
