//! Day and Night: the clock runs at 240x (a day in six minutes) and every three game hours the weather moves on along a loop of presets, blending over
//! 45 seconds. The keys are the project's input actions (config/settings.json, Edit > Project Settings > Input): weather.clear / fair / cloudy /
//! overcast (1-4) pick the weather now, clock.back / clock.forward (Q / E) move the clock an hour, clock.pause (F) stops / runs the clock,
//! clouds.look (C) steps through the clouds' cost (full size; half size + temporal; quarter size + temporal), clouds.mode (M) switches between the
//! volumetric clouds and the cheap layer, sky.shafts (L) turns the light shafts off and on. Each change is written to the log ("daynight: ...").
use ignis_rs::{export_script, CloudSettings, Context, Key, Script, WEATHER_PRESETS};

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
/// The same with a key by name as the fallback.
fn pressed_named(ctx: &Context, action: &str, key: &str) -> bool {
    ctx.action(action).or_else(|| ctx.key(key)).is_some_and(|s| s.pressed)
}

/// The clouds' cost steps: (resolution, temporal, name).
const LOOKS: [(u32, u32, &str); 3] = [(0, 0, "full size"), (1, 1, "half size + temporal"), (2, 1, "quarter size + temporal")];
const SHAFTS: f32 = 0.6;

fn describe(c: &CloudSettings) -> String {
    let look = LOOKS.iter().find(|l| l.0 == c.resolution && l.1 == c.temporal).map(|l| l.2).unwrap_or("custom");
    format!("{} clouds, {look}, light shafts {:.1}", if c.mode == 1 { "layer" } else if c.mode == 0 { "no" } else { "volumetric" }, c.light_shafts)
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
    /// The cloud keys: cost, mode, light shafts.
    fn clouds(&self, ctx: &mut Context) {
        let Some(mut c) = ctx.clouds() else { return };
        let before = c;
        if pressed_named(ctx, "clouds.look", "C") {
            let i = LOOKS.iter().position(|l| l.0 == c.resolution && l.1 == c.temporal).map_or(0, |i| (i + 1) % LOOKS.len());
            (c.resolution, c.temporal) = (LOOKS[i].0, LOOKS[i].1);
        }
        if pressed_named(ctx, "clouds.mode", "M") { c.mode = if c.mode == 2 { 1 } else { 2 }; }
        if pressed_named(ctx, "sky.shafts", "L") { c.light_shafts = if c.light_shafts > 0.0 { 0.0 } else { SHAFTS }; }
        if c != before && ctx.set_clouds(&c).is_ok() { ctx.log(&format!("daynight: {}", describe(&c))); }
    }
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
        if let Some(c) = ctx.clouds() { ctx.log(&format!("daynight: {}", describe(&c))); }
        d
    }
    fn update(&mut self, ctx: &mut Context) {
        let keys = [Key::Num1, Key::Num2, Key::Num3, Key::Num4];
        for (i, k) in keys.iter().enumerate() {
            if pressed(ctx, &format!("weather.{}", WEATHER_PRESETS[i]), *k) { self.set(ctx, WEATHER_PRESETS[i], Some(8.0), "key"); }
        }
        self.clouds(ctx);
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
