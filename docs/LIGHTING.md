# Lighting: Lumina

Lumina is Ignis' dynamic lighting system, built in steps. Step 1 (0.1.1) is the sky: a physical atmosphere and a time of day
that move and colour the sun, the moon and the ambient light. Later steps add bounced light (global illumination).

A scene with a `Sky` draws the physical sky on both backends (Vulkan and D3D12), lights its surfaces with it and fades distant
surfaces into the air, and auto exposure lets the eye adapt from noon to a moonlit night. `Clouds` add a drifting cloud deck that casts
shadows, and `Weather` blends between presets from clear to storm. The **Day and Night** sample project shows it all; the editor's
Lighting workspace edits it (the **Sky & Weather** panel).

![a valley at sunrise, morning, late afternoon and by moonlight](images/lumina-day-night.png)

![the editor's Lighting workspace](images/editor-lighting.png)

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
| `auto_exposure` | 1 | adapt the exposure of the views that draw this sky (see below) |
| `exposure_bias` | 0 | stops added to the metered exposure (+1 = twice as bright) |
| `exposure_min`, `exposure_max` | -4, 6 | limits of the metered exposure, in stops |
| `adapt_speed` | 1.5 | how fast the eye adapts, per second, to a brighter scene (to a darker one it takes twice as long) |
| `light_shafts` | 0.5 | strength of the rays from the sun or moon (0 off .. 1); see [Light shafts](#light-shafts) |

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
  and adds the night sky (rotated with the sidereal time, faded by daylight), the moon (a sphere lit by the sun, so it
  shows its phase) and the sun's disc (limb-darkened, `sun_size` scales both discs). Below the horizon the background keeps the
  horizon colour and darkens towards the ground.
- **The night sky**: the stars twinkle (most near the horizon) and the Milky Way lies along the real galactic plane, a band of
  unresolved stars that is brightest and warmest towards the galactic centre in Sagittarius, split by dark dust lanes. Both are dimmed by
  the air they shine through: the airmass grows towards the horizon, and the weather's haze dims them further, so a hazy night shows
  only the bright stars and no stars show below the horizon.
- **The aerial-perspective table** (16 slices of 32 x 32): the light scattered into a view ray and its transmittance at 16 distances
  out to 32 km. Every lit surface is blended through it, so distant hills turn blue by day and orange at sunset. `aerial_scale`
  stretches the world for it (1 = one metre per world unit; raise it for small scenes that should look large).
- **An environment map** (128 x 64): the sky above, the lit planet below. It replaces the scene's environment for ambient light
  (spherical harmonics) and reflections, and the moving sun becomes the default sun for scenes without a directional light.

The renderer reads the images and a block of sun, moon and star values through `SkySystem::apply(&render_options)` (see `SkyFrame` in
`engine/render/scene_view.h`). Building them takes a few tens of milliseconds. `ignis_run` and the editor build them on a worker thread
(`set_async(true)`), so the sky lags the clock by a frame or two; headless captures and tests build them before each frame.

## Auto exposure

With `auto_exposure` on, the renderer meters every frame on the GPU and adjusts the exposure like an eye (both backends; nothing is
read back to the CPU):

1. The HDR image is reduced to a 64 x 64 grid of average log luminance.
2. A 1 x 1 pass takes a centre-weighted average and works out the exposure that brings it to mid grey (0.18). Dark scenes are lifted
   only about half of the way (in stops), so dusk and night stay darker than the day; the result is clamped to
   `exposure_min`..`exposure_max` and `exposure_bias` is added.
3. It eases from last frame's exposure towards that value: quickly when the scene gets brighter (`adapt_speed` per second), half as
   fast when it gets darker. The first frame jumps straight there, as do frames rendered without a time step (headless captures).
4. Tone mapping multiplies the result with the manual exposure (the editor's Render menu), so both still work together.

The pass is in `SceneRenderOptions` (`auto_exposure`, `ae_min_ev`, `ae_max_ev`, `ae_bias`, `ae_speed`, `frame_dt`), so it can also be
used without a sky; `SkySystem::apply` fills it from the component.

## Clouds

Add a `Clouds` component to the same entity as the `Sky` (`engine/sky/clouds.h`). It draws a deck of clouds over the whole sky on
Vulkan and D3D12:

| Field | Default | Meaning |
|---|---|---|
| `mode` | 2 | 0 off, 1 layer (one flat sheet, cheap), 2 volume (raymarched, high quality) |
| `coverage` | 0.45 | share of the sky covered, 0..1 (it is linear: 0.2 covers about a fifth of it) |
| `density` | 1 | how thick the clouds are: darker bases, harder shadows |
| `altitude` | 1500 | height of the cloud base in metres |
| `thickness` | 1200 | depth of the deck in metres |
| `scale` | 1 | size of the cloud shapes (the pattern repeats every 12 km at 1) |
| `detail` | 0.5 | how much the small-scale noise frays the edges |
| `wind_scale` | 3 | how much faster than the scene's `Wind` the clouds drift (wind is stronger up there) |
| `wind_direction`, `wind_speed` | 0, 0 | the clouds' own drift in degrees and m/s, added to the wind |
| `shadow` | 1 | cloud shadows on the ground, 0..1 (towards 0 the clouds dim the whole scene evenly instead) |
| `type` | 2 | 0 stratus (a thin, even sheet), 1 stratocumulus (low lumpy rolls), 2 cumulus (domes), 3 cumulonimbus (towers with an anvil); fractions blend |
| `quality` | 2 | volume mode only: 0 low (32 steps), 1 medium (48), 2 high (64), 3 epic (128); each level costs more GPU time |
| `resolution` | 0 | 0 full, 1 half, 2 quarter: the clouds are drawn at that fraction of the screen size and scaled up (about 2.5x and 4x faster, softer) |
| `temporal` | 0 | 1: each frame's clouds are blended with the previous ones (smooth even at half or quarter size; trails a little when the view turns fast) |

How it works:

- The shapes come from one tileable 128 x 128 noise texture (Perlin and Worley fBm, built once on the CPU, `cloud_noise()`). Its
  shape channel is equalised, so `coverage` maps straight onto the covered fraction.
- The volume mode marches through the deck (`quality` sets the steps, with 2 to 5 shape-only steps towards the light for each). Each
  sample is lit by (`cloudLight` in the shaders):
  - the sun or moon in three orders of scattering, each weaker, through less of the optical depth and with a wider phase function
    (the light that wanders through a cloud lights its inside and its shaded side);
  - a three-lobe phase function: a strong forward lobe (the silver lining round a cloud in front of the sun), a broad one and some
    back-scatter;
  - powder: the sunlit skin of a dense cloud is a little darker than just inside it (not when seen against the light);
  - the sky's light from above, dimmer towards the base and inside dense cloud, and a little light bounced up from the ground.
- The deck follows the Earth's curve (radius 6360 km: altitude is `y + r^2 / 2R` at horizontal distance r from the camera), so it
  reaches the horizon instead of ending at a cut-off distance, and the ground hides the part beyond. The volume marches the first 120 km
  of the path through the deck. The air in front of a cloud is added with the aerial perspective table (at the cloud's
  transmittance-weighted distance); beyond the table's range the clouds sink into the sky's own colour, so a deck fades into the haze at
  the horizon.
- The layer mode is the cheap one: one plane through the middle of the clouds, read five times per pixel. The type's column gives
  the cloud's depth; the detail channels fray the thin edges and make the light lumpy; two reads along the light's path up through the
  cloud shade the side away from it. Looking up you see the base, lit through the whole column (dark middles, bright edges); low over
  the horizon you see the sides. It uses the same lighting as the volume.
- At night the moon lights the clouds as brightly as its light reaches the ground, but in a cool grey-blue (night vision) rather than
  the orange of a low moon.
- The type sets how high the cloud rises over each point (`top_min + top_shape * shape` of the deck's thickness, `cloud_type_params()`),
  and a tileable 3D noise (32^3 Perlin-Worley and Worley, packed into a 2D atlas of bordered slices because the engine has no 3D textures,
  `cloud_detail_noise()`) carves billows into the surface and frays the edges. The 3D noise has no mips, so it fades out with distance:
  far clouds keep their shape and lose the small billows. Light is marched in steps that start short and double outwards, so the lit
  side of a dense storm cloud is resolved.
- Shadows, the sun's dimming and the layer mode use the type's column (`cloud_column()`): a stratus sheet shades less than a cumulus
  tower over the same spot.
- The steps are short near the camera and long far away, and each reads the noise at a mip that matches its length, so a long step
  averages the cloud instead of landing in or out of it. The start of each ray is offset by interleaved gradient noise, an even
  per-pixel pattern, instead of random grain. When something averages frames (TAA, or the clouds' own temporal filter) the offsets move
  on by the golden ratio every frame, so the remaining pattern averages away.
- At full size without `temporal` the sky pass marches the clouds itself. Otherwise they get their own pass first: into an image at the
  chosen size (rgb their light with the air in front, a their transmittance), which the sky pass scales up; the stars, moon and sun
  stay sharp at full size. With `temporal` each frame's rays also start at another point inside the pixel, and the result is blended
  (10% new) with the last frame's, found where the clouds were (reprojected by their distance with last frame's camera).
- Stars, the moon and the sun's disc sit behind the clouds: they are dimmed by the marched transmittance and by the deck's smooth
  coarse shape, so a frayed edge never lets a star through.
- The deck drifts with the scene's first `Wind` (times `wind_scale`) plus its own wind, while the clock runs.
- Cloud shadows: every surface lit by the directional light looks up through the deck along the light and is shaded by it, so
  shadows move over the ground with the clouds.
- Clouds dim the sun: `SkySystem` works out how much light gets through above the scene origin (`SkyState::cloud_transmittance`).
  With `shadow` at 1 the moving shadows do the dimming; turned down, the driven light is lowered evenly by that amount instead (at 0
  the whole scene darkens as a cloud passes the origin).
- Clouds in the ambient light: `SkySystem` looks up from the scene origin over the whole sky and works out how much of it the deck
  hides (`SkyState::cloud_cover`) and how much of the light on the clouds gets through to their bases (`cloud_through`). Surfaces
  facing up get the light of the cloud bases instead of the blue sky they hide, so an overcast scene turns grey and soft rather than
  blue. A surface facing down keeps the light bounced from the ground.
- Clouds in reflections: a reflected ray that goes up reads the deck where it crosses the deck's middle (a coarser read on rougher
  surfaces), so water and shiny surfaces show the clouds, with a silver lining towards the light; far ones fade into the haze. Above
  the deck nothing changes.

`run_clouds_vulkan` / `run_clouds_d3d12` render `samples/assets/clouds_scene.json` and report how much light gets through.

## Light shafts

Rays from the sun or moon (crepuscular rays) through gaps in the clouds and past trees, hills and buildings in front of it. After
depth of field, a half-size pass starts at each pixel and steps 48 times towards the light's position on screen, adding up the sky
it passes (only the sky: pixels at the far plane, so whatever stands in front of the light blocks it), each step a little weaker
and less the farther it is from the light. The bright disc itself is capped so it does not swamp the rays. A second pass scales
the rays up and adds them to the image.

They need the sky to be drawn. `Sky.light_shafts` sets their strength (0 turns the passes off). They fade out as the light leaves the
screen (gone 35% of the screen past the edge), when it is behind the camera, and as it sinks below the horizon. Cost: two
fullscreen passes, the first at half size with 48 samples.

## Weather

A `Weather` component on the sky's entity (`engine/sky/weather.h`) picks a preset; the sky blends to it:

| Field | Default | Meaning |
|---|---|---|
| `preset` | "fair" | `clear`, `fair`, `cloudy`, `overcast`, `hazy` or `storm`; an unknown name keeps the weather as it is |
| `transition` | 60 | seconds to blend to a new preset while the clock runs (0: at once) |
| `drive_wind` | 1 | the weather sets the speed and gusts of the scene's `Wind` while playing |

| Preset | Coverage | Density | Base / thickness (m) | Type | Haze | Exposure | Wind (m/s) |
|---|---|---|---|---|---|---|---|
| clear | 0 | - | - | - | 0.8 | 0 | 3 |
| fair | 0.35 | 1 | 1500 / 1200 | 2 cumulus | 1 | 0 | 5 |
| cloudy | 0.62 | 1.2 | 1400 / 1500 | 1.3 stratocumulus, lumpier | 1.3 | -0.2 | 7 |
| overcast | 0.90 | 1.6 | 1100 / 1600 | 0.3 stratus | 1.8 | -0.4 | 6 |
| hazy | 0.15 | 0.8 | 1800 / 900 | 1 stratocumulus | 4 | 0 | 2 |
| storm | 0.97 | 3 | 900 / 2600 | 3 cumulonimbus | 2.5 | -0.9 | 16 |

- A preset sets the cloud coverage, density, height, thickness, detail and type, the haze (it multiplies `Sky.mie`: a hazy sky is whiter and the distance fades
  sooner), a change of exposure (a storm stays dark rather than being metered up to mid grey) and the wind's speed and gusts. The `Clouds` component keeps the
  rest (layer or volumetric, size, drift, shadows); without one the weather draws volumetric clouds.
- When the preset changes while the clock runs, every value eases (smoothstep) from what the sky shows at that moment to the new preset over `transition`
  seconds, so a change in the middle of a blend carries on smoothly. Outside play (the editor) the new preset shows at once.
- The haze changes the atmosphere tables (about 100 ms to build): it moves in steps of 0.05, so a blend rebuilds them a few dozen times, and interactive hosts
  build them on a worker thread while the old ones stay in use.
- Under a closed deck the clouds' own ambient light turns grey (light scattered inside them rather than the blue sky).
- Scripts read the sky and change the weather, the clock and the clouds through the script ABI ([SCRIPTING.md](SCRIPTING.md)); the editor's **Sky & Weather** panel edits
  it all ([EDITOR.md](EDITOR.md#sky-and-weather)).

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
  and rebuilds on the worker thread; the auto exposure settings it hands on; the cloud noise (tiling, coverage), cloud shadows, the
  dimmed light, the drift with the wind, and the layer and off modes.
- `vulkan_scene` / `d3d12_scene` (lighting checks): auto exposure lifts a scene 5 stops darker but keeps it darker, the bias
  brightens, the exposure eases over time and settles, and switching it off gives back the exact image without it.
- `test_sky` (weather): the presets, the blend over its transition (and how often it rebuilds the atmosphere), changes outside play, unknown names, the setter
  with its own transition and on a sky without weather, the clock setter, garbage values, the wind it sets.
- `sky_host`: the script ABI's sky and weather functions (`sky_info`, `sky_set_time`, `sky_set_time_speed`, `weather_set`, `clouds_get`, `clouds_set`).
- `editor_sky_vulkan` / `editor_sky_d3d12`: the editor's Sky & Weather panel with a storm blended in by the time-lapse.
- `run_clouds_vulkan` / `run_clouds_d3d12`: `samples/assets/clouds_scene.json` with a volumetric deck at coverage 0.5 drifting in the
  wind; the run reports the light through the clouds above the origin.
- `run_sky_vulkan` / `run_sky_d3d12`: `samples/assets/sky_scene.json` in `ignis_run` with the clock at half an hour per second. After
  two seconds of play it is 18:30 in Munich and the light follows the sun.
