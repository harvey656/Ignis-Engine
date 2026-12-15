# Lighting: Lumina

Lumina is Ignis' dynamic lighting system, built in steps. Step 1 (0.1.1) is the sky: a physical atmosphere and a time of day
that move and colour the sun, the moon and the ambient light. Later steps add bounced light (global illumination).

A scene with a `Sky` draws the physical sky on both backends (Vulkan and D3D12), lights its surfaces with it and fades distant
surfaces into the air. Auto exposure and clouds come in the next stages of 0.1.1; until then night and dusk scenes render dark.

## The `Sky` component

Put one entity with a `Sky` component in a scene. It is saved with the scene like any other component, and scenes without one are
unchanged.

| Field | Default | Meaning |
|---|---|---|
| `year`, `month`, `day` | 2026-06-21 | the date |
| `time` | 10 | local clock time in hours, 0..24 |
| `utc_offset` | 0 | the time zone, hours ahead of UTC |
| `latitude`, `longitude` | 45, 0 | degrees; north and east positive |
| `north` | 0 | compass bearing of the world's -Z axis (0: north is -Z, east is +X) |
| `time_speed` | 0 | game seconds per real second while playing: 60 is a day in 24 minutes, 0 stops the clock |
| `sun_intensity` | 3.2 | the sun above the atmosphere, in `Light::intensity` units (about 3 reaches the ground at noon) |
| `sun_size` | 1 | the sun disc's radius as a multiple of the real one |
| `moon_intensity` | 0.05 | a full moon relative to the sun (artistic: the real moon is far dimmer) |
| `star_intensity` | 1 | the star field |
| `rayleigh`, `mie`, `ozone` | 1 | the air, haze and ozone, as multiples of Earth's |
| `mie_g` | 0.8 | how much haze scatters forward (the glow around the sun) |
| `ground_albedo` | 0.3 | how much light the ground bounces back into the sky and the ambient light |
| `altitude` | 0 | metres above sea level of the world's y = 0 |
| `aerial_scale` | 1 | world metres to atmosphere metres, for aerial perspective (bigger = hazier distance) |
| `drive_light` | 1 | aim and colour the scene's first directional `Light` |

The clock runs in `ignis_run` and in the editor's Play mode. In edit mode the sky shows the component's own time, so moving `time`
in the Inspector moves the sun.

## What it computes

- **Positions** (`engine/sky/celestial.h`): the sun from the NOAA solar position algorithm (within a few hundredths of a degree), the
  moon from the main terms of Meeus' lunar theory (about half a degree) with its phase, and a rotation for the star field from the
  sidereal time. Directions are in the world frame described above.
- **The atmosphere** (`engine/sky/atmosphere.h`): Rayleigh and Mie scattering with ozone absorption over a spherical planet, after
  Hillaire's 2020 paper. It builds the transmittance table (256 x 64) and the multiple-scattering table (32 x 32) that the GPU sky will
  use, and raymarches the sky radiance on the CPU. Building the tables takes about 0.1 s and happens only when an atmosphere field
  changes.
- **The light at the ground**: the sun's (or moon's) illuminance times the transmittance through the air, so it turns orange and red as
  it sets and vanishes below the horizon.
- **Ambient light**: the whole sky, plus the sunlit ground below the horizon, projected to 9 spherical-harmonic coefficients in the
  same layout environment maps use. It is recomputed only when the sun or moon moves by more than about a quarter of a degree.

## Drawing the sky

`SkySystem` turns the model into three images whenever the sun or moon moves by more than a small angle, its light changes, or the
atmosphere changes:

- **The sky-view table** (192 x 108, RGBA16F): sky radiance by direction, with more rows near the horizon. The background reads it
  and adds the stars (rotated with the sidereal time, faded at the horizon and by daylight), the moon (a sphere lit by the sun, so it
  shows its phase) and the sun's disc (limb-darkened, `sun_size` scales both discs). Below the horizon the background keeps the
  horizon colour and darkens towards the ground.
- **The aerial-perspective table** (16 slices of 32 x 32): the light scattered into a view ray and its transmittance at 16 distances
  out to 32 km. Every lit surface is blended through it, so distant hills turn blue by day and orange at sunset. `aerial_scale`
  stretches the world for it (1 = one metre per world unit; raise it for small scenes that should look large).
- **An environment map** (128 x 64): the sky above, the lit planet below. It replaces the scene's environment for ambient light
  (spherical harmonics) and reflections, and the moving sun becomes the default sun for scenes without a directional light.

The renderer reads the images and a block of sun, moon and star values through `SkySystem::apply(&render_options)` (see `SkyFrame` in
`engine/render/scene_view.h`). Building them takes a few tens of milliseconds. `ignis_run` and the editor build them on a worker thread
(`set_async(true)`), so the sky lags the clock by a frame or two; headless captures and tests build them before each frame.

## The driven light

With `drive_light` on, `SkySystem` takes the scene's first directional `Light`:

- by day it points the light along the sun and sets its colour and intensity to the sunlight at the ground;
- once the sun is more than a degree below the horizon and the moon is up, it follows the moon instead (dim and bluish-white);
- with neither up, its intensity goes to zero.

Turn `drive_light` off to keep a hand-placed light while the sky still moves.

## Tests

- `test_sky`: the calendar, the sun against known solstice and equinox positions, January 2024's moon phases, Polaris, the
  transmittance table against brute force, sky colours at noon and sunset, ambient light, and `SkySystem`, including garbage values;
  the sky images (view table against the raymarched reference, the aerial table, determinism), the frame `apply` hands the renderer,
  and rebuilds on the worker thread.
- `run_sky_vulkan` / `run_sky_d3d12`: `samples/assets/sky_scene.json` in `ignis_run` with the clock at half an hour per second. After
  two seconds of play it is 18:30 in Munich and the light follows the sun.
