# Graph Playground

A project made only of visual scripts (no Rust or C code): see [docs/VISUAL_SCRIPTING.md](../../../docs/VISUAL_SCRIPTING.md#the-sample-project).

- `scripts/arena.igscript`: on Start, a ForLoop calls the function `SpawnBall(X)` three times; it spawns a dynamic ball above the pad.
- `scripts/pad.igscript`: the pad is a trigger. TriggerEnter calls `Launch(Target) -> Count`, which pushes the ball up and counts
  launches in the variable `Launched`; the count is printed.
- `scripts/ground.igscript`: gives the ground its look.

Open the project in the editor and switch to the Scripting workspace to edit the graphs; press Play to run them.
