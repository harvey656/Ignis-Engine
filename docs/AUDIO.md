# Audio

A small, real-time-safe audio engine: voices (static or streamed clips) with 3D spatialisation are mixed through a DSP node graph (buses, effects,
side-chain ducking, reverb, limiter) and delivered to an SDL3 output device, or rendered offline to a WAV file. Everything that can be checked without
ears is checked by tests that render audio offline and assert on the samples ([Testing](#testing)).

```
 AudioSource / ImpactSound / script calls                     AudioListener / viewport camera
          │ (control thread)                                        │
          ▼                                                         ▼
   SoundBank ──► Engine::play / update_voice ──(SPSC ring)──►  audio thread: Engine::render
   (.sound assets,        set_listener                         │  voices: resample, loop, fade, distance,
    variations)                                                │  Doppler, pan / binaural, air absorption,
                                                               │  occlusion, aux sends
                                                               ▼
                                          bus inputs ──► DSP graph (gain, filter, compressor, reverb, limiter ...) ──► master
                                                                                                                     │
                                          SDL3 device callback (or render_offline → WAV) ◄────────────────────────────┘
```

## Layers

| Layer | Where | What |
| --- | --- | --- |
| DSP nodes and graph | `engine/audio/{audio,nodes,graph}.*` | blocks of 128 frames, float, planar, up to 8 channels; `input`, `gain`, `pan`, `filter`, `delay`, `reverb`, `compressor` (with side-chain port), `limiter`, `meter` |
| Spatialisation | `engine/audio/spatial.*` | distance models, Doppler, listener-space direction, stereo / 5.1 / 7.1 panning, binaural head model |
| Codecs | `engine/audio/decode.*` | WAV (`dr_wav`), FLAC (`dr_flac`), MP3 (`dr_mp3`), OGG Vorbis (`stb_vorbis`): whole-file decode and streaming with seek; WAV writer |
| Engine | `engine/audio/engine.*` | voice pool, streaming, spatialisation into the mixer's buses, default mixer, offline rendering |
| Assets | `engine/audio/{sound,mixer_file}.*` | `.sound` assets (variations, randomisation) and `mixer.json` |
| ECS | `engine/audio/audio_scene.*` | `AudioSource`, `AudioListener`, `ReverbZone`, `ImpactSound` and `AudioSystem` |
| Device | `engine/platform/audio_device.*` | SDL3 playback stream pulling from an `Engine` |
| Host | `engine/audio/audio_host.h`, `engine/script/script_host.*` | what `ignis_run` and the editor's Simulate use; the script ABI |
| Editor | `engine/editor/audio_preview.*`, `editor/editor_ui.cpp` | audition, source preview, mixer panel, gizmos |

## Threading

There are two threads that matter: the **control thread** (game loop, editor UI, scripts) and the **audio thread** (the SDL callback, or whoever calls
`Engine::render`). An optional third thread streams long files from disk.

* The control thread never touches voice state directly. `play()`, `stop()`, `update_voice()`, `set_listener()` push small POD messages into a
  single-producer / single-consumer ring (2048 entries); the audio thread drains it at every block boundary. A full ring drops the message and counts it
  (`EngineStats::dropped_commands`): the game loop never blocks.
* The audio thread never locks, allocates or waits. Voices live in a fixed pool (≤ 255, `max_voices`); a voice handle is `generation << 8 | slot + 1`, so a
  stale handle can never address a recycled slot. Voices tell the control thread when they end through a second ring (`take_events()`).
* Node **parameters** are atomics with per-block smoothing (`Param`), settable from any thread at any time (faders, the editor, a script).
* **Structure** changes (adding a node, connecting buses) happen on the control thread, which compiles the graph into an immutable execution plan
  (topological order, culled of nodes that do not reach `master`, blocks allocated) and publishes it with one atomic pointer swap. The audio thread
  adopts the new plan at the next block boundary; retired plans are freed by the control thread. Node objects survive recompiles, so reverb tails and
  filter state carry over.
* Streams: a clip longer than `stream_threshold_s` (8 s, `StreamMode::Auto`) is decoded by the stream thread into a per-voice ring buffer; if the ring runs
  dry the voice outputs silence for that block and `underruns` counts it. With `stream_thread = false` (offline, tests) `update()` refills the rings.

The ThreadSanitizer build of `test_audio_engine` (real second thread, hundreds of plays / updates / stops while rendering) is clean.

## The mixer (DSP graph)

A mixer is a graph of named nodes. Nodes of type `input` are what voices play into (a voice names its bus: `"sfx"`); a node called `master` is the output.
Edges carry a gain; an edge into a `compressor` can be a **side-chain** edge (the compressor reacts to that signal instead of its own input).

| Node | Parameters |
| --- | --- |
| `input` | `gain_db` |
| `gain` | `gain_db`, `mute`, `invert` |
| `pan` | `pan` (-1..1, constant power) |
| `filter` | `type` (0 LP, 1 HP, 2 BP, 3 notch, 4 peak, 5 low shelf, 6 high shelf, 7 all-pass), `freq`, `q`, `gain_db`, `bypass` (RBJ biquads) |
| `delay` | `time_ms`, `feedback`, `mix` |
| `reverb` | `size`, `decay_s`, `damping`, `predelay_ms`, `mix` (8-line feedback delay network with Hadamard mixing, input diffusion, per-line damping) |
| `compressor` | `threshold_db`, `ratio`, `attack_ms`, `release_ms`, `knee_db`, `makeup_db` (soft knee; optional side-chain) |
| `limiter` | `ceiling_db`, `release_ms` (instant attack, smooth release, and a final hard clip so the output can never exceed the ceiling; no look-ahead) |
| `meter` | none (peak / RMS readout) |

The **default mixer** (`build_default_mixer`): inputs `sfx`, `music`, `voice`, `ambient`, each through a `<name>_bus` gain; the `music` bus is ducked by a
side-chain compressor (`duck`) keyed from the `voice` input, so dialogue lowers the music; a `reverb` input feeds a reverb (`reverb_fx`, fully wet) and
`reverb_bus`; everything sums into `mix` → `limiter` → `master`.

A project can ship its own mixer as `mixer.json` (`ignis_run --mixer`, the editor's Audio panel):

```json
{ "format": "ignis-mixer", "version": 1,
  "nodes": [ { "name": "sfx", "type": "input" },
             { "name": "sfx_bus", "type": "gain", "params": { "gain_db": -3 } },
             { "name": "master", "type": "gain" } ],
  "edges": [ { "from": "sfx", "to": "sfx_bus" }, { "from": "sfx_bus", "to": "master" } ] }
```

Nodes take the engine's channel count unless they say `"channels"`. A mixer file is validated on a scratch graph first (unknown types or parameters,
dangling edges, cycles, a missing `master`, side-chain into a node without one): on any error the running mixer is left alone and the message names the
problem. Only parameters that differ from their defaults are written.

## Spatialisation

All coordinates are the engine's: right-handed, +Y up, the listener looks down -Z.

* **Distance** (`Rolloff`): `None`, `Inverse` (the 1/d law: gain = min / (min + factor·(d − min))), `Linear`, `Exponential`. Inside `min_distance` the gain is 1;
  beyond `max_distance` the model stops, and the gain fades to 0 over the next 25% so nothing pops out of existence.
* **Doppler**: pitch ratio `(c + v_listener) / (c + v_source)` along the line between them, `c` = 343 m/s, source speed clamped to 0.9·c, scaled per sound (`doppler`, 0 = off).
  The `AudioSystem` derives velocities from the entities' movement (a jump of more than 200 m/s counts as a teleport, not a speed).
* **Direction**: azimuth / elevation in listener space.
* **Speakers** (default): stereo uses the sine law on the lateral position (±90° is hard left / right, sources behind mirror to the front);
  4 / 5.1 / 7.1 use pairwise panning between neighbouring speakers (LFE is never panned to); `spread` (0..1) blends towards all speakers for big or very close sources.
  Pan gains are constant power.
* **Binaural** (`SpatialMode::Binaural`, stereo, for headphones): Woodworth interaural time difference, head-shadow low-pass on the far ear, interaural level
  difference, and a darker, quieter rear hemisphere. **This is a parametric head model, not an HRTF**: there is no measured data set in the engine, so elevation
  cues and front/back disambiguation are weak.
* **Air absorption**: a low-pass whose cut-off falls with distance (per sound: `air_absorption`, 0 = off).
* **Occlusion**: `AudioSystem` casts a ray from the listener to each source through the physics world; a blocked source goes to −6 dB with a low-pass at 500 Hz,
  smoothed at 8 /s so walls do not click. One ray per source every 0.1 s, staggered. A collider on the source's own entity does not occlude it. Occlusion is
  all-or-nothing (the first hit counts, there are no material absorption values).
* **Voice limits**: with a full pool a new voice replaces the lowest-priority (then oldest) voice if its priority is not lower, else it is refused. Voices that are
  inaudible (silent after distance, fade and send) keep time but skip the mixing work, so a distant loop stays in phase; streamed voices still read their data.
* **Reverb sends**: a voice can feed the shared `reverb` input at `send · volume · sqrt(distance gain)`.

## Formats

WAV (PCM 8/16/24/32, float), FLAC, MP3 and OGG Vorbis, mono up to 8 channels, any sample rate (played through a 4-point Hermite resampler, which also does the pitch shifting).
Short clips are decoded fully into memory; long ones stream. Clips are cached by path. The only writer is WAV (16-bit or 32-bit float).

## Assets

### `.sound`

What a designer authors instead of a bare file:

```json
{ "format": "ignis-sound", "version": 1,
  "clips": ["thump_a.wav", "thump_b.wav", "thump_c.wav"],   // or "clip": "one.wav"; relative to the .sound file
  "select": "shuffle",                                      // random | sequence | shuffle (no immediate repeat)
  "volume": [0.8, 1.0], "pitch": [0.92, 1.08],              // a number or [min, max], rolled at every play
  "loop": false, "bus": "sfx", "priority": 50, "stream": "auto",
  "spatial": true,
  "attenuation": { "model": "inverse", "min_distance": 2, "max_distance": 40, "rolloff": 1 },
  "doppler": 1, "spread": 0, "air_absorption": 1, "reverb_send": 1, "fade_in": 0 }
```

Unknown keys, wrong types and out-of-range values are rejected with the key's name. Pitch is rolled geometrically, so every interval is equally likely.
`reverb_send` is a multiplier of the current reverb zone's send. Anything that is not a `.sound` file is treated as a raw clip with default settings, so
components and scripts accept either. `SoundBank` seeds its RNG, so a given seed always rolls the same variations.

### Components

Scene files load omitted fields as the component's C++ defaults, so every field below is neutral at zero (dB, semitones, "turn off" flags).

| Component | Fields |
| --- | --- |
| `AudioSource` | `sound`, `bus` (override), `volume_db`, `pitch_semitones`, `loop` (0 sound / 1 loop / 2 one-shot), `flat` (1 = not placed in the world), `min_distance` / `max_distance` (0 = from the sound), `play_on_start`, `play` (set to 1 to (re)start, cleared by the system), `stop`, `no_occlusion`; `playing` is state |
| `AudioListener` | `disabled`. The first enabled one wins; without one the first `Camera` listens |
| `ReverbZone` | `shape` (0 sphere / 1 box), `size` (radius in `size[0]`, or half extents; times the entity's scale), `blend_distance`, `room_size`, `decay_s` (0 = default), `damping`, `predelay_ms`, `send`, `wet_db`, `priority` |
| `ImpactSound` | `sound`, `volume_db`, `min_impulse`, `max_impulse` (N·s; 0 = 1 / 20), `cooldown_s` (0 = 0.08) |

**Reverb zones.** While the listener is inside a zone (fading in over `blend_distance` outside it) the shared reverb takes the zone's character and the sources feed it at
the zone's `send`. Zones blend by weight; a higher `priority` takes its weight first and displaces lower ones. Outside every zone the send is 0 and the return level
fades to `default_wet` (the tail rings out through the reverb's own decay).

**Impact sounds.** New contacts from the physics world (a pair that was not touching in the previous frame, or whose impulse jumped to three times the previous one)
play the entity's `ImpactSound` at the contact point, louder with the impulse (`sqrt` curve from 10% at `min_impulse` to 100% at `max_impulse`). Rate limited per entity
and 8 per frame.

## Using it

### From a scene

Put an `AudioSource` on an entity (`samples/assets/audio_scene.json` is a working example), run `ignis_run --scene …`; the host registers the components, starts the
sources and drives the system every frame.

### From scripts (C ABI, `include/ignis/script.h`)

`audio_play(sound, pos | NULL, volume, pitch)` → voice (0 = nothing played, see the log), `audio_stop(voice, fade)`, `audio_is_playing(voice)`,
`audio_set_voice(voice, pos, vel, volume, pitch)` (NULL / negative = unchanged), `audio_set_bus(bus, volume_db, mute)`. Rust:
`ctx.play_sound("hit.sound", Some([x, y, z]), 1.0, 1.0)`, `ctx.stop_sound(v, 0.1)`, `ctx.sound_playing(v)`, `ctx.set_voice(...)`, `ctx.set_bus("music", -6.0, false)`.

### From C++

```cpp
ignis::audio::EngineConfig cfg;                         // 48 kHz, stereo, 128 voices
ignis::audio::Engine engine(cfg);
ignis::audio::SoundBank bank(engine);
auto device = ignis::AudioDevice::open(engine);         // optional: or call engine.render() / render_offline()
const float pos[3] = {4, 0, -2};
bank.play("assets/audio/impact.sound", pos);
engine.update();                                        // once per frame
```

### The command line

```bash
ignis_run --scene samples/assets/audio_scene.json --headless out.png --frames 300 --audio-out out.wav   # bounce the audio of a scene, no device needed
ignis_run --scene … --mixer mixer.json --binaural --audio-channels 2                                    # project mixer, headphone mode
ignis_audiocheck                                                                                        # plays left / right / centre tones on the real device
```

`--audio-out` renders the audio offline, exactly in step with the (fixed 1/60 s) frames, and writes a 32-bit float WAV: **this is how to listen to a scene on any machine without an
audio device**, and what the `run_audio_vulkan` test checks. Without `--audio-out` a windowed run opens the default device.

### In the editor

* **Assets** panel: select a `.wav` / `.ogg` / `.flac` / `.mp3` / `.sound` file to see its length, channels and rate, and **Play** / **Stop** it (double-click plays too).
* **Inspector**: `AudioSource` has **Play** / **Stop** buttons that play it from the entity; the viewport camera is the listener.
* **Viewport**: the selected source's min / max distance spheres, reverb zone volumes (with the blend shell when selected), the listener's axes; *View > All audio ranges* shows every one.
* **Audio panel**: stereo / surround meters with peak hold, voice / CPU / underrun counters, **Stop all sounds**, speaker / binaural mode, a fader and mute per bus, every node's
  parameters, every connection's gain, a JSON editor for the whole graph, and Load / Save / Reset of `mixer.json`.
* **Simulate** plays the scene's sources with the same engine (and mixer), pause freezes the voices, Stop fades them out.

## Testing

| Test | What it proves |
| --- | --- |
| `audio` | each DSP node against its analytic behaviour (filter responses, compressor gain computer, limiter ceiling, reverb decay time, delay timing, pan law), graph topology and compile errors, decoders (all four formats agree), WAV round trip |
| `audio_engine` | distance models, Doppler, loops, fades, priority stealing, resampling, spatial pan and binaural cues, 5.1 / 7.1 panning, sends, side-chain ducking, streaming, command-ring overflow, a real second thread |
| `audio_scene` | `.sound` parsing and rejection, shuffle / sequence rules, mixer files, components in scenes, zone weights, source panning following the entity and the listener's orientation, occlusion, reverb tails, impact sounds, scene defaults |
| `audio_host` | the script ABI end to end, the offline capture |
| `run_audio_vulkan` | `ignis_run` on the demo scene bounces a WAV; `check_wav` verifies duration, level and that the impacts are there |
| `audiocheck` | the SDL device pulls audio at real-time pace (with the `dummy` driver in CI) |
| `editor`, `editor_audio_*` | components in the document and in saved projects, audition, preview, mixer edits, gizmos, sound while simulating; a screenshot of the Audio panel |

## Limits

* **Nothing audible has been verified.** Every test renders offline and asserts on samples; the SDL device has only been run with the `dummy` driver in CI. How it *sounds* (balance, the
  reverb's character, the binaural effect, clicks at device buffer boundaries) has not been judged by a person. Use `ignis_audiocheck` and `--audio-out` on a real machine.
* Binaural is a parametric head model, not an HRTF (above).
* No recovery from a lost device: SDL follows a changed *default* device, but an unplugged one ends the sound until restart.
* Streams cannot seek while playing (loops restart the file); a stream that underruns outputs silence.
* Resampling is 4-point Hermite interpolation without a band-limiting filter: fine for pitch variation, but large upward shifts of bright material can alias.
* Occlusion is one ray, all or nothing; there are no per-material absorption values and no diffraction / portals. Reverb zones are volumes you place, not computed from geometry.
* Voice virtualisation is by distance only (no audibility-by-loudness ranking).
* No audio in the D3D12-only or headless-without-`--audio-out` hosts beyond the engine itself; no macOS / Android device testing.
* Control-thread sound objects (`Engine`, `SoundBank`, `AudioSystem`) are not thread-safe among themselves: call them from one thread.
