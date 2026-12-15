//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --scene samples/assets/clouds_scene.json --script target/release/libweather.so
//! Weather and time of day from a script. Keys 1-4 pick clear / fair / overcast / storm (blended over 8 seconds); Q and E move the clock an hour back and
//! forward. Headless runs have no keyboard, so frame 30 brings a storm in over a second and frame 120 reports what the sky shows.
use ignis_rs::{export_script, Context, Key, Script, WEATHER_PRESETS};

struct Weather;

fn report(ctx: &Context) {
    let Some(s) = ctx.sky() else { ctx.log("weather: no sky in this scene"); return };
    ctx.log(&format!(
        "weather: {} ({:.0}%), clouds {:.2}, {:.0}% of the light through, wind {:.1} m/s; {:02}:{:02}, sun {:.1} deg{}",
        if s.weather.is_empty() { "(none)" } else { &s.weather },
        s.weather_progress * 100.0,
        s.cloud_coverage,
        s.cloud_transmittance * 100.0,
        s.wind,
        s.hours as u32,
        ((s.hours.fract()) * 60.0).round() as u32 % 60,
        s.sun_elevation,
        if s.night { ", night" } else { "" }
    ));
}

impl Script for Weather {
    fn start(ctx: &mut Context) -> Self {
        if ctx.sky().is_none() {
            ctx.log("weather: the scene has no Sky (try samples/assets/clouds_scene.json)");
        } else {
            report(ctx);   // as the scene has it
            let _ = ctx.set_time_of_day(17.0);
            let _ = ctx.set_weather("fair", Some(0.0));
        }
        Weather
    }
    fn update(&mut self, ctx: &mut Context) {
        let keys = [(Key::Num1, "clear"), (Key::Num2, "fair"), (Key::Num3, "overcast"), (Key::Num4, "storm")];
        for (k, preset) in keys {
            if ctx.input.pressed(k) && ctx.set_weather(preset, Some(8.0)).is_ok() {
                ctx.log(&format!("weather: turning {preset}"));
            }
        }
        if let Some(s) = ctx.sky() {
            if ctx.input.pressed(Key::E) { let _ = ctx.set_time_of_day((s.hours + 1.0) % 24.0); }
            if ctx.input.pressed(Key::Q) { let _ = ctx.set_time_of_day((s.hours + 23.0) % 24.0); }
        }
        if ctx.frame == 30 {
            debug_assert!(WEATHER_PRESETS.contains(&"storm"));
            if ctx.set_weather("storm", Some(1.0)).is_ok() { ctx.log("weather: a storm is coming"); }
        }
        if ctx.frame == 120 { report(ctx); }
    }
}

export_script!(Weather);
