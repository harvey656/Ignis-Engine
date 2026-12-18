# Lumina Room

Lumina GI (global illumination) in a room made only of visual scripts: see
[docs/GLOBAL_ILLUMINATION.md](../../../docs/GLOBAL_ILLUMINATION.md#sample-project).

- `scripts/white.igscript`, `red.igscript`, `green.igscript`: on Start, give the entity a box shape in that colour (the walls, floor,
  ceiling and the two blocks).
- `scripts/lamp.igscript`: every frame, moves the lamp to `X = 1.3 sin(Time)`, so the bounced light follows it.
- The `lumina gi` entity has the `GiVolume`: 125 probes, 72 updated each frame.

Open the project in the editor, switch to the Lighting workspace and turn on *Show probes* in the Lumina GI panel to see the probes;
press Play to swing the lamp.
