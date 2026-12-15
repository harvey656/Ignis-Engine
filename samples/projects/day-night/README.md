# Day and Night

A valley through a whole day with Lumina's physical sky: the sun, moon and stars move with the clock (a day lasts six minutes), the light and the
exposure follow them, volumetric clouds drift with the wind and cast shadows, and the weather moves on every three game hours (fair, cloudy, overcast,
storm, ... clear, hazy), blending over 45 seconds.

* Play: `ignis_run --project .ignisproject` (build the script first: `cargo build --release` in `script/`; without it the day still runs, the weather stays fair).
* Keys: 1-4 clear / fair / cloudy / overcast now, Q / E an hour back / forward, F stops / restarts the clock. They are input actions
  (`weather.*`, `clock.*`): rebind them in the editor's Edit > Project Settings > Input, or in `config/settings.json`.
* In the editor, the Lighting workspace's **Sky & Weather** panel sets the time, place and weather; its time-lapse previews the day without playing.

See docs/LIGHTING.md for the sky, clouds and weather.
