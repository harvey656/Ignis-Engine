# Lockstep Demo

A peer-to-peer deterministic lockstep game for two to eight players. Nobody is the server: every peer runs the same simulation (`Sim::step` in `script/src/lib.rs`) on the same inputs, so only a player's two input bytes per frame cross the network. Coins appear at random places drawn from a shared seed; whoever touches one scores it. The engine's match checks a checksum of the simulation every half second, so a peer that drifts is reported (`DESYNC`), and a peer that drops out is removed on every other peer at the same frame while the game carries on.

Host a match and join it, each in its own terminal (or machine on the same network):

```
ignis_run --project lockstep-demo/.ignisproject --p2p-host :7777 --p2p-players 2
ignis_run --project lockstep-demo/.ignisproject --p2p-join 127.0.0.1:7777
```

WASD moves your cube. `IGNIS_LS_BOT=1` makes a peer play by itself (it walks to the nearest coin), which is what the CI does headless. Add `--p2p-rollback` (and `--p2p-delay 2`) to the host to use rollback netcode: a late input is guessed (the player keeps doing what they did), the game runs on, and when the real input differs the saved state is restored and the frames are simulated again, so high latency does not slow the game. In the editor, *Play > Lockstep* starts several peers inside the editor over a simulated network with adjustable latency and loss (see `docs/NETWORKING.md`).

The script shows the whole pattern: `p2p_step` (simulate one frame from everyone's input), `p2p_checksum`, `p2p_save` / `p2p_load` (rollback), `p2p_event`, `p2p_input` and the shared `DetRng`. The simulation lives in its own struct because `p2p_step` may run several times for one frame under rollback; `update` mirrors it into entities for drawing.

Build the script once (the launcher does it for you):

```
cd script && cargo build --release
```
