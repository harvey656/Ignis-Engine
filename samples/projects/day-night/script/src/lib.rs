//! Day and Night: the clock runs at 240x (a day in six minutes) and every three game hours the weather moves on along a loop of presets, blending over
//! 45 seconds. The keys are the project's input actions (config/settings.json, Edit > Project Settings > Input): weather.clear / fair / cloudy /
//! overcast (1-4) pick the weather now, clock.back / clock.forward (Q / E) move the clock an hour, clock.pause (F) stops / runs the clock.
//! Each change is written to the log ("daynight: ...").
use ignis_rs::{export_script, Context, Key, Script, WEATHER_PRESETS};

/// The weather after each three-hour mark, round and round.
const LOOP: [&str; 8] = ["cloudy", "overcast", "storm", "cloudy", "fair", "clear", "hazy", "fair"];
const SPEED: f32 = 240.0;

/// An input action of the project went down this frame; a host without input actions falls back to a fixed key.
fn pressed(ctx: &Context, action: &str, fallback: Key) -> bool {
    match ctx.action(action) {
        Some(s) => s.pressed,
        None => ctx.input.pressed(fallback),
    }
}

struct DayNight {
    last_mark: Option<u32>,
    step: usize,
    paused: bool,
}

fn clock(h: f32) -> String {
    let m = (h * 60.0).round() as u32 % (24 * 60);
    format!("{:02}:{:02}", m / 60, m % 60)
}

impl DayNight {
    fn set(&self, ctx: &mut Context, preset: &str, seconds: Option<f32>, why: &str) {
        if ctx.set_weather(preset, seconds).is_ok() {
            let h = ctx.sky().map(|s| s.hours).unwrap_or(0.0);
            ctx.log(&format!("daynight: {}, the weather turns {preset} ({why})", clock(h)));
        }
    }
}

impl Script for DayNight {
    fn start(ctx: &mut Context) -> Self {
        let mut d = DayNight { last_mark: None, step: 0, paused: false };
        match ctx.sky() {
            Some(s) => {
                d.last_mark = Some((s.hours / 3.0) as u32);
                ctx.log(&format!("daynight: {} on {}-{:02}-{:02}, {} weather, a day lasts {:.0} minutes", clock(s.hours), s.year, s.month, s.day,
                                 if s.weather.is_empty() { "no" } else { &s.weather }, 24.0 * 60.0 / SPEED));
            }
            None => ctx.log("daynight: this scene has no Sky"),
        }
        d
    }
    fn update(&mut self, ctx: &mut Context) {
        let keys = [Key::Num1, Key::Num2, Key::Num3, Key::Num4];
        for (i, k) in keys.iter().enumerate() {
            if pressed(ctx, &format!("weather.{}", WEATHER_PRESETS[i]), *k) { self.set(ctx, WEATHER_PRESETS[i], Some(8.0), "key"); }
        }
        let Some(s) = ctx.sky() else { return };
        if pressed(ctx, "clock.forward", Key::E) { let _ = ctx.set_time_of_day((s.hours + 1.0) % 24.0); }
        if pressed(ctx, "clock.back", Key::Q) { let _ = ctx.set_time_of_day((s.hours + 23.0) % 24.0); }
        if pressed(ctx, "clock.pause", Key::F) {
            self.paused = !self.paused;
            let _ = ctx.set_time_speed(if self.paused { 0.0 } else { SPEED });
            ctx.log(&format!("daynight: the clock {} at {}", if self.paused { "stops" } else { "runs" }, clock(s.hours)));
        }
        // every three game hours the weather moves on
        let mark = (s.hours / 3.0) as u32;
        if self.last_mark != Some(mark) {
            self.last_mark = Some(mark);
            let next = LOOP[self.step % LOOP.len()];
            self.step += 1;
            self.set(ctx, next, None, "three hours on");
        }
    }
}

export_script!(DayNight);
