# Multiplayer Demo

A walled arena for a server and any number of clients. The server owns the world: it scatters eight coins on a ring and spawns one player per client that connects. Each client sees its own player *predicted* (it moves the instant you press a key and is corrected if the server disagrees) and the other players and the coins *interpolated*. A coin the server sees you touch disappears for everybody and the server tells you with an RPC.

Run a server and one or more clients, each in its own terminal:

```
ignis_run --project multiplayer-demo/.ignisproject --serve :7777
ignis_run --project multiplayer-demo/.ignisproject --connect 127.0.0.1:7777
```

WASD moves your player. `IGNIS_MP_BOT=1` makes a client play by itself (it walks to the nearest coin), which is what the CI does headless. In the editor, *Play > Multiplayer* starts a server and clients inside the editor and shows the network panel (see `docs/NETWORKING.md`).

`net.json` lists what is replicated (Transform with 1 cm quantisation and interpolation, MeshRenderer). `script/src/lib.rs` shows the whole pattern: `net_replicate`, `net_event`, `net_rpc`, `net_enable_prediction`, `net_input`, `net_step`.

Build the script once (the launcher does it for you):

```
cd script && cargo build --release
```
