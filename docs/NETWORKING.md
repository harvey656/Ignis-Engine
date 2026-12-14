# Networking

`engine/net/` (namespace `ignis::net`) is a client / server multiplayer stack: a small reliable-UDP transport, entity replication with delta snapshots, snapshot interpolation, client-side prediction with server reconciliation, lag compensation, RPCs, and the glue to scripts, the editor and `ignis_run`. Since 0.0.5 it also has **deterministic lockstep play over a peer-to-peer mesh**, with optional rollback (see *Lockstep and peer-to-peer* below). Since 0.0.6 the transport can be **encrypted and authenticated** (*Security*), peers behind NATs connect through an `ignis_relay` server (*NAT traversal*), and lockstep matches survive the host leaving (**host migration**) and accept **late joiners** with a state snapshot.

Try it: the **Lockstep Demo** sample (`ignis_run --project lockstep-demo/.ignisproject --p2p-host :7777 --p2p-players 2`, then `--p2p-join 127.0.0.1:7777`), the **Multiplayer Demo** sample (`ignis_run --project multiplayer-demo/.ignisproject --serve :7777`, then `--connect 127.0.0.1:7777` in as many other terminals as you like), or `ignis_editor --net-demo --simulate 400` (a server and two simulated clients inside the editor).

Everything runs from one `update(now)` per frame: there are no threads and no clocks inside, which is what makes the tests deterministic (they drive the stack over a simulated network with latency, jitter, loss, duplication and reordering).

## Layers

| Layer | Files | What it gives you |
|---|---|---|
| Link | `link.h` | `UdpLink` (a non-blocking IPv4 UDP socket, Winsock / POSIX) and `SimNetwork` (an in-memory network with per-path latency, jitter, loss, duplicates, reordering, MTU and bandwidth). Both implement `Link`. |
| Host | `host.h` | Connections: a handshake with a challenge (spoofed addresses cannot connect or be used for amplification; the request is padded so the reply is never bigger than it), `Unreliable`, `Sequenced` and `Reliable` (ordered, fragmented, with backpressure) channels, RTT and loss estimates, keepalive and timeout, an optional per-connection byte rate. `send_tracked` tells you when an unreliable datagram was acknowledged or lost. |
| Security | `host.h` (`Security`) | Optional encryption and authentication of the whole transport; see [Security](#security). |
| NAT traversal | `nat.h` | `RelayServer` (`ignis_relay`) and `NatLink`, a `Link` that reaches peers behind NATs; see [NAT traversal](#nat-traversal). |
| Replication | `replication.h` | `ReplicationServer` / `ReplicationClient`: entities with a `NetIdentity` are mirrored from the server's `World` into every client's. |
| Gameplay | `rpc.h`, `prediction.h`, `lagcomp.h` | Named RPCs, prediction + reconciliation, server-side rewinding for hit tests. |
| Session | `session.h` | `NetSession`: one object that owns a link, host, replication and the helpers above for a server or a client; also the replication rules from JSON. |

## A session

```cpp
net::SessionOptions so;
so.mode = net::SessionOptions::Mode::Server;     // or Client
so.address = ":7777";                            // client: "host:port" of the server
so.rules = net::rules_from_file("net.json");     // what replicates
net::NetSession session(world, schema, so);      // schema: the World's SceneSchema, with net::register_net_components called
...
session.update(now);                             // every frame, `now` in seconds
```

The server's `World` is authoritative. Give an entity a `NetIdentity` component to replicate it (`ignis_run --serve` and the editor register it, so scenes can contain it; scripts use `net_replicate`):

| `NetIdentity` field | Meaning |
|---|---|
| `net_id` | Assigned by the server. |
| `owner` | The client (its connection id) that controls the entity; 0 = the server. Owned entities are always relevant to their owner. |
| `group` | 0 = visible to every client; otherwise only to clients whose group mask (`set_groups`) contains bit `group & 31`. |
| `priority` | Share of the bandwidth when the budget is tight (see below). |
| `radius` | 0 = relevant everywhere; otherwise only to clients whose view position is within `radius` metres (the position of their owned entity, or `set_view`). |

A client starts empty and creates, updates and destroys entities as snapshots arrive. Entities that the client's own scene file contains with a `NetIdentity` are removed first (`ignis_run --connect` does this), so the server's are the only copies.

**Joining late (client-server).** Clients may connect at any time: a new client receives the full world as a series of snapshots and then the same deltas as everybody else (the replication test brings one in after 15 s of random edits under 25% loss, and reconnects it after the world changed while it was away). Nothing needs to be set up.

## Replication rules (`net.json`)

```json
{
  "format": "ignis-net", "tick_rate": 20, "interp_delay": 0.1, "max_bytes_per_second": 0,
  "components": [
    { "name": "Transform", "predicted": true,
      "fields": { "position": { "quant": 0.01, "interp": "linear" }, "rotation": { "interp": "slerp" } } },
    { "name": "Health", "all_fields": false, "fields": { "hp": {} } }
  ]
}
```

* `components` lists what replicates, by the names of the scene schema (every schema component can). `all_fields` (default true) sends every field of the component; set it false to send only the fields listed under `fields`. Strings, arrays, and entity references work; an entity reference to something that is not replicated arrives as "none".
* `quant` (float fields): the grid the value is rounded to on the wire. `0.01` sends a position as a few bytes instead of twelve, and values that change by less than a step cost nothing. `0` is exact.
* `interp` (`linear`, or `slerp` for 4-float quaternions): the client plays the field back interpolated between snapshots, `interp_delay` seconds behind the newest one.
* `predicted`: see Prediction. `tick_rate` is the snapshot rate (1..240). Client and server must use identical rules: the server sends a hash of them and a client with different ones disconnects itself (`layout_mismatch()`).
* In C++ the same thing is `net::Rules` (`rules.replicate("Transform", {{"position", 0.01f, net::Interp::Linear}}).predict("Transform")`).

## How snapshots work

Snapshots are unreliable datagrams; nothing is ever retransmitted as such. For every client and every entity the server remembers the newest tick the client has *acknowledged* (the transport reports each datagram's fate), and every snapshot carries all fields that changed after that tick. A lost snapshot therefore just means the next one still contains those fields, and an out-of-order or duplicated one is harmless (a record older than what the client already applied is ignored). Spawns and despawns ride along until acknowledged. The client sends a small reliable "ready" message after the welcome so snapshots are not sent into the void while the handshake finishes.

Bandwidth tools:

* **Quantisation and delta coding** (above): static entities cost nothing, moving ones a few bytes per field.
* **Interest management**: `radius`, `group`, `ReplicationServer::relevant` (a callback that replaces both).
* **Priority**: each tick every entity with something to send accumulates its `priority`; the highest accumulators go first, so a tight budget starves nobody for long but favours what matters.
* **Byte budget**: `max_bytes_per_second` per client (0 = unlimited). A snapshot is sized to the available credit.
* **Statistics**: `ReplicationStats` (snapshots, records, spawns, bytes, entities), `Host::stats` (RTT, loss), and the editor's Network panel.

## Prediction and reconciliation

Waiting a round trip to see yourself move feels bad. With prediction the client applies its own input at once and the server applies the same input authoritatively; when the server's state comes back the client rewinds to it and replays the inputs the server has not seen yet.

1. Mark the components your movement changes as predicted (`"predicted": true`). The server then always sends them in full to their owner (so a wrong guess is corrected even if the server's value did not change), and the client stops interpolating that entity.
2. Both sides run the same `step(world, entity, input, dt)`: `PredictionServer` (it queues inputs per client, processes them in order and reports the last one in every snapshot) and `PredictionClient::submit` (applies, sends the last few inputs redundantly so loss does not lose them, and replays after every snapshot that updated the player). The step must depend only on replicated state, the input and `dt`.
3. `PredictionClient::offset()` is a decaying visual offset: when a correction moves the player, the entity jumps to the corrected place at once and the offset (starting at the error, fading over `smooth_time`) hides it. Errors larger than `snap_distance` are not smoothed.
4. `PredictionServer` also limits cheating: a client cannot run its input faster than real time by more than `speed_limit` (1.1), banks at most `max_lead` seconds, and a single command's `dt` is clamped.

Run `PredictionServer::update(now)` before `ReplicationServer::update(now)` in a frame (`NetSession::update` does) so the state in a snapshot matches the input it reports.

## Lag compensation

`LagCompensator` records every replicated entity's position and rotation once per server tick (1 s of history). A client that fires sends `ReplicationClient::view_tick()` (the fractional server tick its interpolated world is showing) with the shot; the server calls `raycast(clamp_tick(view_tick), origin, dir, max_distance, shooter)` and tests it against vertical capsules (`shape_of` sets radius and half height per entity) at their positions *then*, so a player who aimed at what they saw hits it. `with_rewound(tick, fn)` moves the entities' `Transform`s back for the duration of `fn` instead, so you can use the physics raycast. Rewinding is capped at `max_rewind` (0.3 s) so high-latency players cannot shoot far into the past.

## RPCs

```cpp
net::ServerRpc srpc(server);   srpc.on("buy", [](uint32_t client, const uint8_t* data, size_t size) { ... });
net::ClientRpc crpc(client);   crpc.call("buy", payload);              // client -> server
srpc.call(client_id, "result", payload);  srpc.call_all("round_over", payload, net::Channel::Reliable);
```

Calls carry a name hash and bytes; handlers are looked up by name. Client calls are rate limited per client (`max_calls_per_second`, default 100), unknown names are counted and dropped, and `Reliable` calls of any size are fragmented. Scripts use `net_rpc_on` / `net_rpc`.

## Scripts

`include/ignis/script.h` has `net_*` host functions (members exist only if `IgnisHost::size` covers `offsetof(IgnisHost, net_kick)`) and three optional exports; Rust wraps them as `Context::net_*` and `Script::net_rpc` / `net_event` / `net_step`.

| Host function | Rust | |
|---|---|---|
| `net_mode`, `net_stats`, `net_client_id` | `net_mode()`, `net_stats()`, `net_client_id()` | Offline / server / client, traffic figures, our id on the server. |
| `net_replicate(entity, owner)` | `net_replicate` | Server: replicate an entity, owned by a client (0 = the server). |
| `net_id_of`, `net_entity`, `net_owner` | same | Map between local entities and network ids; who controls an entity. |
| `net_rpc_on(name)`, `net_rpc(name, data, size, target, reliable)` | same | Register / call an RPC. A client calls the server; the server calls client `target` or all (0). |
| `net_clients`, `net_kick` | same | Server: connected client ids; disconnect one. |
| `net_enable_prediction`, `net_input(data, size, dt)` | same | Turn prediction on (both sides, in `start`); apply and send an input (client). |

Exports: `ignis_script_net_rpc(name, from, data, size)`, `ignis_script_net_event(kind, id, entity)` (client connected / left, welcomed, replicated entity appeared / about to disappear) and `ignis_script_net_step(entity, input, size, dt)` (the prediction step; in Rust it is an associated function without `self`, because it runs from inside `update` when you submit an input).

A script runs on the server *and* on every client, and decides what to do from `net_mode()`. The usual pattern (see `samples/projects/multiplayer-demo/script/src/lib.rs`): the server spawns entities and calls `net_replicate`; clients react to `EntitySpawned` events (replicated entities arrive without derived components such as `WorldMatrix`, add them there); gameplay messages go through RPCs.

Replicated `MeshRenderer` ids are indices into each process's own asset tables: they only mean the same on both sides if both create meshes and materials in the same order, which a script that runs on both does. Otherwise replicate a small id of your own and attach the visuals in `EntitySpawned`.

## Security

Set `Config::security.enabled` on both ends (`SessionOptions::host`, `P2POptions::transport`) and the transport becomes encrypted and authenticated (Monocypher, vendored in `third_party/monocypher`): an X25519 key exchange (done only after the address-validating round trip, so a spoofed address costs the server nothing), then every datagram is sealed with XChaCha20-Poly1305 and carries a counter checked against a 1024-packet replay window. The connection token stays readable in the datagram header but is authenticated, so a forged or replayed packet, or a forged disconnect, is simply dropped (`rejected_packets()` counts them). Both ends must agree: a secure and a plain peer are refused (`BadProtocol`).

| Setting | Effect |
|---|---|
| `auth_secret` | A shared password. The client proves it knows it with a MAC over the handshake (the password never travels); a wrong one is `Rejected`. |
| `identity_secret` | The server's long-term key (make one with `make_identity`, keep the secret). The server signs the handshake with it. Left zero, the server makes a new key every run. |
| `server_public` | Client side: only talk to a server with this public key (`Host::public_key()`, hex with `key_to_hex`). A wrong server is dropped with `Rejected`; this is what stops a man in the middle. Without it the connection is encrypted but the server is not verified. |

Encryption costs 43 bytes per datagram (header, counter, tag); the MTU budget accounts for it. With peer-to-peer matches every peer is both ends, so use a shared `auth_secret`. `ignis_run`: `--net-secure`, `--net-password`, `--net-identity`, `--net-pin`.

## NAT traversal

Most players sit behind a NAT and cannot be reached at their address. Run `ignis_relay [--port 47778] [--max-kbps 256]` (it ships next to `ignis_run` in the engine download; `ignis_relay --version` prints the engine version) on a machine with a public UDP port and give every peer its address (`SessionOptions::relay`, `P2POptions::relay`, `ignis_run --relay HOST[:PORT]`):

* each peer registers with the server and gets a **peer id**; a host's id is its **room code** (`NetSession::room_code()`, `P2PSession::room_code()`), and clients pass it where the address goes (`--connect 482913`, `--p2p-join 482913`);
* the first datagram to a peer goes through the server, so connecting is instant; at the same time the server introduces the two peers and they punch holes in their NATs. When a punch is acknowledged the traffic moves to the direct path. If the NATs do not allow it (symmetric against symmetric or port-restricted) it stays relayed, and a direct path that goes silent falls back to the relay by itself;
* the server only forwards datagrams, and with `security.enabled` it forwards ciphertext. It limits each client's relayed bandwidth, ignores forged senders and never answers with more bytes than it received.

`NatLink` is an ordinary `Link`, so it works under anything: pass your own `Link` plus `NatConfig` if you build the stack by hand, and call `update(now)` every frame (sessions do it for you). Peers on the relay have virtual addresses (`254.x.y.z:1`, `virtual_address(id)`).

## ignis_run

| Option | |
|---|---|
| `--serve [:PORT]` | Run as a server (default port 7777). The scene's entities with `NetIdentity` replicate. |
| `--connect HOST[:PORT]` | Join a server. |
| `--relay HOST[:PORT]` | NAT traversal through an `ignis_relay` server; hosts print a room code, joiners pass it as the address (also for `--p2p-*`). |
| `--net-secure`, `--net-password PW`, `--net-identity HEX`, `--net-pin HEX` | Encrypt the transport; a server prints its public key, clients may pin it. |
| `--net-rules FILE` | The rules (default: `net.json` in the project folder, else Transform only). |

A headless session runs in real time (it sleeps to keep the frame pace) so a server and a client started a few seconds apart can find each other; `net:` lines at the end of the run summarise the session. The CI starts a server and a bot client from the Multiplayer Demo this way.

## Lockstep and peer-to-peer

Lockstep is the other way to build a multiplayer game: no server owns the world, every peer simulates *all* of it and only the players' **inputs** cross the network (a few bytes per player per frame, whatever the size of the world). It suits strategy games, fighting games and anything with many units, provided the simulation is **deterministic**: the same state and the same inputs must give bit-identical results on every peer.

| Piece | Files | What it does |
|---|---|---|
| Determinism toolkit | `net/determinism.h` | `DetRng` (PCG32, same sequence everywhere, floats built from integers), `Hasher` (canonical floats: -0 == +0, one NaN), `world_checksum` (components of a World, field by field, independent of storage order), `check_repeatable` |
| `LockstepSession` | `net/lockstep.h` | the frame clock and input exchange; transport-agnostic (you give it a `send` function and feed it the messages that arrive) |
| `P2PSession` | `net/p2p.h` | lobby, direct mesh between the peers over UDP, start agreement, agreed removal of players that leave or time out; owns the Host and the `LockstepSession` |

**Lockstep proper.** Each player's input for frame F is sampled `input_delay` frames early (the delay hides latency: `delay / frame_rate` should cover the one-way trip), sent redundantly in every datagram until the peer acknowledges it, and frame F is simulated once the inputs of all players have arrived; until then the simulation **stalls** (`frames_stalled`, `stall_seconds`, which player is slowest). After a stall it catches up at up to `max_catchup` frames per update. Every `checksum_interval` frames the peers exchange a checksum of their simulation: a mismatch reports `on_desync(frame, player, local, remote)` and sets `desynced`, within a fraction of a second of the divergence, with the frame it happened at.

**Rollback.** With `LockstepConfig::rollback` the session does not stall for a late input: it *guesses* it (the player keeps doing what they did last), simulates ahead (at most `max_rollback` frames beyond the last confirmed one), and when the real input arrives and differs it restores the saved state of that frame and simulates again. This needs `set_state_io(save, load)`: `save` returns the complete state as **canonical bytes** (the same state always gives the same bytes: no padding, no pointers), `load` restores it. Checksums are then hashes of those bytes for confirmed frames. The step callback runs several times for one frame (`resimulating()` is true during a replay), so it must be a pure function of the saved state and the inputs and must not trigger one-shot effects.

**A match.** `P2PSession` with an empty `join` hosts the lobby (slot 0); the others pass the host's address. The host hands out slots and the peers' addresses; every pair of peers then connects directly (one UDP socket per peer; each peer dials the lower slots), and when the whole mesh is up the host starts the match: all peers get the same **seed**, player count and lockstep settings (the host's `P2POptions::lockstep` wins). Players that leave or fall silent (`transport.timeout`) are removed on every peer at the **same frame**: the host asks the survivors to freeze that player's input and report how far they have it, takes the highest frame, has the peers that lack some of the leaver's inputs fetch them from the one that has them, and every peer then drops the player from that frame on (`on_peer_left(slot, frame)`); the match goes on. A peer that is cut off but alive is told it was removed. **Late join:** with `P2POptions::late_join` on the host (`ignis_run --p2p-late-join`) a peer may also join a match that is already running, filling a slot that is empty (`min_players` / `--p2p-min` starts the match before the lobby is full) or whose player left. The host picks a frame a second or so ahead and asks everybody to pause there; when all have, it takes the simulation state at that frame, says go, and streams the state to the joiner (`save` / `load`, `set_state_io`: required on every peer, and the state must be canonical bytes). Everyone adds the player from that frame (`on_peer_joined(slot, frame)`), the joiner loads the state and catches up. The others wait while the snapshot travels (in plain lockstep for as long as it takes the joiner to come up, rollback mode guesses the joiner's input meanwhile); one join runs at a time (a second joiner is told to retry), and a joiner that never comes up is removed again. A joiner's `join` address must be the current host's (after a migration, the new host's room code). The lobby host is a rendezvous point and referee, not a server, and the role **migrates**: when the host (or a later referee) leaves or drops off, the lowest slot still in the match takes over (`on_host_change(slot)`, `coordinator()`, `is_host()`), removes the old host like any other leaver at an agreed frame, and the match goes on. A peer takes over only when another peer confirms the host's loss (or the host said goodbye), so one that merely lost its own network ends its match instead of continuing alone; `P2POptions::host_migration = false` restores "the host leaving ends the match".

**Writing deterministic code.** Everything in the step must come from the state, the inputs and the shared seed: random numbers from `DetRng` seeded with the match seed (never `rand()` or the clock), no iteration over hash tables or pointers in an order that can differ, no reading of anything the peers do not share (local input device state, frame time, the screen). Floating point is deterministic between runs of the *same binary* on the same architecture, so a game whose peers all run the same build is fine; across different compilers, CPUs or optimisation flags results can differ in the last bits (fused multiply-add, x87, different libm), so a cross-platform game should keep its simulated state in integers or fixed point, or accept that the checksums will tell it when it drifts. The engine's own physics and navigation are single-threaded and repeatable but are not guaranteed bit-identical across platforms: simulate your own gameplay state, or run lockstep between identical builds.

```cpp
net::P2POptions o;            // host:  o.listen = ":7777"; o.players = 4;   joiner: o.join = "10.0.0.5:7777";
o.lockstep.input_delay = 3;   // o.lockstep.rollback = true for rollback netcode
net::P2PSession match(o);
match.set_step([&](uint32_t frame, const std::vector<net::PlayerInput>& in) { /* simulate one frame */ });
match.set_checksum([&] { return world_checksum(world, schema, {transform, game}); });
// each frame:  match.set_local_input(bytes);  match.update(now);
```

**Scripts.** `p2p_stats`, `p2p_input`, `p2p_peer`, `p2p_world_checksum`, `p2p_leave` and `p2p_start` work when the process runs a match (`ignis_run --p2p-host` / `--p2p-join`, the editor's lockstep test; members exist only if `size` covers `offsetof(IgnisHost, p2p_start)`); the plugin exports `ignis_script_p2p_step` (simulate one frame with every player's input), `ignis_script_p2p_checksum`, `ignis_script_p2p_save` / `ignis_script_p2p_load` (rollback) and `ignis_script_p2p_event` (started, a player left, desync, ended, a player joined). In Rust: `Script::p2p_step`, `p2p_checksum`, `p2p_save`, `p2p_load`, `p2p_event`, `Context::p2p_stats` / `p2p_input` / `p2p_peer` / `p2p_world_checksum`, and `DetRng` (the same PCG32 as the engine's). The Lockstep Demo sample is a Rust script using all of them: keep the simulation in a struct of its own (`p2p_step` may run several times for a frame under rollback) and mirror it into entities from `update` for drawing.

**ignis_run.** `--p2p-host [:PORT] --p2p-players N [--p2p-delay FRAMES] [--p2p-rollback] [--p2p-late-join [--p2p-min N]]` hosts a match (default port 7777), `--p2p-join HOST[:PORT]` joins one; the summary line at exit reads `p2p: running, slot 1 of 2, frame 595, 20 checks, in sync, 0 rollbacks, 1 stalls`.

**Editor.** *Simulate > Lockstep test* (or the checkbox at the top of the **Lockstep** panel) makes Play start a match in which the editor is peer 0 and the other peers are hidden: each has a world of its own (a copy of the scene) and runs the project's script, pressing random movement keys, over a simulated network with adjustable latency, jitter and loss. The panel lists every peer's frame, confirmed frame, stalls, rollbacks, RTT and checks, and has buttons to provoke a desync (**Corrupt**: that peer reports a wrong checksum next time) or **Drop** a peer (cut off the network; the others remove it at an agreed frame). A script plugin is required. `ignis_editor --lockstep-demo --script PLUGIN --simulate 400` runs it headless.

## Editor

*Simulate > Multiplayer test* (or the checkbox at the top of the **Network** panel) makes Play start a **listen server** on the scene: scripts see `net_mode() == Server`, get `ClientConnected` events for **virtual clients** (headless clients with worlds of their own, joined over a simulated network) and the panel shows the server's traffic, a bandwidth graph and, per client, entities, RTT, loss, bytes per second and the **error** (the distance between the client's copy of each replicated entity and the server's; interpolation keeps it at about latency plus `interp_delay` for moving things and near zero at rest). Latency, jitter and loss are sliders you can change while playing. *View > Network ghosts* draws one client's view of the world as orange boxes over the real scene. *Host on a UDP port* makes the editor a real server for `ignis_run --connect` clients instead. `ignis_editor --net-demo --simulate 400` runs the whole thing headless.

## Testing

`ctest` covers the secure transport (`net_secure`: handshake, password, pinned key, tampering, replay, forged disconnects, fuzz), NAT traversal (`nat`: every NAT behaviour pair, relay fallback, a dying path, a four-player match behind mixed NATs, limits and hostile input, real loopback sockets) and the transport under loss, duplication and reordering (`net`), replication with random edits and reverts under 25% loss until both ends match (`replication`), prediction, speed limit, RPC and lag compensation (`netplay`), sessions over `SimNetwork` and real loopback sockets (`net_session`), the script host functions including the lockstep ones (`net_host`), and the editor (`net_editor`, `editor_net_*`). Lockstep: the determinism toolkit, 2-4 peers under loss / jitter / duplication, rollback, desync detection, stalls and departures (`lockstep`); lobby, mesh, start, drops, host migration, late join (both lockstep modes, big snapshots, a taken slot, a busy host, after a migration) and a real-UDP loopback match (`p2p`); the editor's hidden peers (`lockstep_editor`, `editor_lockstep_*`). CI also runs two real-UDP lockstep matches of the Lockstep Demo (two peers, then three with rollback) and requires the peers to agree.

## Limits

* IPv4 only. Encryption is opt-in (see Security); plain mode has no encryption or authentication beyond the handshake. No user accounts or tokens: authentication is one shared password, and pinning the server key is how clients know the server.
* One server. Behind a NAT you need an `ignis_relay` server (or a forwarded UDP port); it is a single process with no clustering, and hole punching does not work between two symmetric NATs, which stay on the relay (bandwidth limited).
* A snapshot record is at most one datagram, so a replicated component set that exceeds roughly 1.1 kB per entity cannot replicate (the entity is skipped).
* At most 31 replicated components of at most 32 replicated fields each.
* Physics is not replicated as such: replicate the bodies' `Transform`s, run physics on the server only. The server's world is the only simulated one, so client-side physics needs prediction code of your own.
* Lockstep: at most 16 players; host migration happens only once the match runs (a lobby host leaving the lobby ends it), needs the successor to be reachable by the other peers, and there is no protection against a network split into two groups that each carry on; behind NATs peers need `ignis_relay` (or reachable addresses); the step must be deterministic across the peers' builds (see above); inputs are at most 64 bytes per player per frame; joining a running match needs `late_join` on the host and the state callbacks everywhere, and pauses the match for about a round trip plus the time the snapshot needs.
