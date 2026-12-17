# Brush Keep

A small keep carved out of one solid block with brushes: a hall with four pillars and a flight of stairs up to a gallery, a corridor west to a chamber
with a ramp, and a corridor east to a crypt with two tombs and a brazier. Every room is a subtractive brush; the rest adds solid. The script tours the
camera through the keep and uses the brush and BSP visibility calls:

* it paints the floors by setting the material of one face of the rooms' brushes (a subtractive brush's faces are the walls, floor and ceiling it
  carves);
* it makes a gate brush across the west corridor. The gate opens (the brush is destroyed) as the camera comes near and shuts behind it, and the log
  says each time whether the hall can see the west chamber: with the gate shut the two are sealed apart and the renderer culls the chamber;
* three watchers glow red while the potentially visible sets say they could see the camera;
* each room the camera walks into is logged with its BSP leaf and how many leaves that leaf can see.

* Play: `ignis_run --project .ignisproject` (build the script first: `cargo build --release` in `script/`; without it the keep is still there to fly
  through with `--fly`).
* Keys: G locks the gate shut (it no longer opens for the camera), Space stops and restarts the tour. They are input actions (`gate.lock`,
  `tour.pause`): rebind them in the editor's Edit > Project Settings > Input, or in `config/settings.json`.
* In the editor, the Level Design workspace edits the brushes; View > BSP visibility shows the portals and culls with the PVS.
* `tools/make_brush_keep.py` (in the engine's source tree) writes `scenes/main.json`.

See docs/BRUSHES.md for brushes, the BSP tree and the script calls.
