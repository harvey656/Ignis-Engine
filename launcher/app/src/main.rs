//! The Ignis launcher: pick an engine version, keep projects, start from a sample. All the logic lives in `ignis-launcher-core`; this is the window.
//!
//!   ignis-launcher                         open the launcher
//!   ignis-launcher --screenshot OUT.png    render a few frames, save a screenshot and exit (used by tests; add --tab library|samples|engine|settings; --fake-update 9.9.9 shows the launcher-update banner without asking GitHub)
//!   IGNIS_HOME=DIR ignis-launcher          keep installs, downloads and the project list in DIR instead of the per-user folder
#![cfg_attr(all(windows, not(debug_assertions)), windows_subsystem = "windows")]
mod app;
mod style;

fn main() -> eframe::Result {
    let mut opts = app::Options::default();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--screenshot" => opts.screenshot = args.next().map(Into::into),
            "--tab" => opts.tab = args.next(),
            "--fake-update" => opts.fake_update = args.next(),
            "--version" => { println!("ignis-launcher {}", env!("CARGO_PKG_VERSION")); return Ok(()); }
            other => { eprintln!("unknown argument: {other}\nusage: ignis-launcher [--screenshot OUT.png] [--tab library|samples|engine|settings] [--fake-update VERSION] [--version]"); std::process::exit(2); }
        }
    }
    let native = eframe::NativeOptions {
        viewport: eframe::egui::ViewportBuilder::default().with_inner_size([1100.0, 700.0]).with_min_inner_size([820.0, 520.0]).with_title("Ignis Launcher"),
        ..Default::default()
    };
    eframe::run_native("Ignis Launcher", native, Box::new(move |cc| { style::apply(&cc.egui_ctx); Ok(Box::new(app::LauncherApp::new(opts, cc))) }))
}
