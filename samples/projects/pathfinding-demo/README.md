# Pathfinding Demo

A walled yard on a navigation mesh. Guards patrol at random, the hero walks wherever you click, and the doorway in the wall opens and closes every few seconds. When it is shut everyone detours round the left end; the mud strip costs six times as much as open ground, so agents walk around it when the detour is short; the raised dais can only be reached through an off-mesh link (the hero hops up).

Left-click the ground to send the hero there (a trail of dots shows the planned path). Mouse wheel zooms. Headless runs play a scripted tour instead and log `pathdemo: tour complete`.

Build the script once (the launcher does it for you):

```
cd script && cargo build --release
```

Open the *Navigation* panel in the editor to re-bake the mesh, see the polygons, and test a path between two selected entities. See `docs/NAVIGATION.md`.
