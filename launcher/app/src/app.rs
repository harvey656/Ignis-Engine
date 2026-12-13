use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::Arc;

use eframe::egui::{self, Align, Color32, Layout, RichText, Sense, TextureHandle, Vec2};
use ignis_launcher_core::config::Config;
use ignis_launcher_core::github::{self, Available};
use ignis_launcher_core::http::UreqHttp;
use ignis_launcher_core::install::{self, Installed};
use ignis_launcher_core::paths::{platform, Dirs};
use ignis_launcher_core::projects::{self, Project, Sample};
use ignis_launcher_core::self_update::{self, Update};
use ignis_launcher_core::version::Version;
use ignis_launcher_core::{launch, Result};

use crate::style::{self, ACCENT, BAD, CARD, CARD_HOVER, OK, TEXT_DIM, WARN};

#[derive(Default)]
pub struct Options { pub screenshot: Option<PathBuf>, pub tab: Option<String>, /// Test aid: show the update banner for this version without asking GitHub.
    pub fake_update: Option<String> }

#[derive(Clone, Copy, PartialEq, Eq)]
enum Tab { Library, Samples, Engine, Settings }

/// What a background thread reports back.
enum Msg {
    Updates(Result<(Vec<Available>, Vec<String>)>),
    Installed(Result<Installed>),
    Built { dir: PathBuf, ok: bool, log: String },
    LauncherCheck(Result<(Option<Update>, Vec<String>)>, bool),   // (result, asked by the user)
    LauncherDownloaded(Result<(PathBuf, Update)>),
}

#[derive(Default)]
struct Progress { done: AtomicU64, total: AtomicU64, cancel: AtomicBool }

/// A project entry of the library: a good one, or a folder that cannot be read (moved, damaged) shown with the reason.
enum Entry { Ok(Project), Broken { dir: PathBuf, why: String } }

#[derive(Default)]
struct CreateDialog { open: bool, sample: String, name: String, folder: String, folder_edited: bool, location: String, engine: Option<Version>, error: String }

/// Things the UI asks for while drawing; they are carried out afterwards (drawing borrows the state).
enum Action {
    OpenEditor(PathBuf), Play(PathBuf), BuildScript(PathBuf), Reveal(PathBuf), Remove(PathBuf), SetEngine(PathBuf, Version),
    Install(Available), Uninstall(Version), CancelInstall, CheckUpdates, InstallFile(String), AddProject(String), MakeDefault(Version),
    ChooseSample(String), Create,
    CheckLauncher, UpdateLauncher, SkipLauncher, ToggleLauncherNotes, CancelLauncher,
}

pub struct LauncherApp {
    opts: Options,
    dirs: Dirs,
    config: Config,
    installs: Vec<Installed>,
    entries: Vec<Entry>,
    samples: Vec<Sample>,
    available: Vec<Available>,
    skipped: Vec<String>,
    checked: bool,
    checking: bool,
    install_job: Option<(Version, Arc<Progress>)>,
    launcher_update: Option<Update>,
    launcher_checking: bool,
    launcher_checked: bool,
    launcher_job: Option<Arc<Progress>>,
    launcher_notes: bool,
    building: HashSet<PathBuf>,
    tab: Tab,
    status: Option<(String, Color32)>,
    add_path: String,
    file_path: String,
    expanded_notes: HashSet<Version>,
    create: CreateDialog,
    textures: HashMap<PathBuf, Option<TextureHandle>>,
    tx: Sender<Msg>,
    rx: Receiver<Msg>,
    frame: u32,
    quit_for_update: bool,
}

impl LauncherApp {
    pub fn new(opts: Options, cc: &eframe::CreationContext<'_>) -> Self {
        let dirs = Dirs::standard();
        let (config, status) = match Config::load(&dirs) {
            Ok(c) => (c, None),
            Err(e) => (Config::default(), Some((format!("launcher.json could not be read ({e}); starting with defaults, it will not be overwritten until you change something"), WARN))),
        };
        let (tx, rx) = channel();
        let tab = match opts.tab.as_deref() { Some("samples") => Tab::Samples, Some("engine") => Tab::Engine, Some("settings") => Tab::Settings, _ => Tab::Library };
        let mut app = LauncherApp {
            opts, dirs, config, installs: Vec::new(), entries: Vec::new(), samples: Vec::new(), available: Vec::new(), skipped: Vec::new(), checked: false, checking: false,
            install_job: None, launcher_update: None, launcher_checking: false, launcher_checked: false, launcher_job: None, launcher_notes: false, building: HashSet::new(), tab, status, add_path: String::new(), file_path: String::new(), expanded_notes: HashSet::new(),
            create: CreateDialog::default(), textures: HashMap::new(), tx, rx, frame: 0, quit_for_update: false,
        };
        app.refresh();
        self_update::clean_downloads(&app.dirs);   // leftovers of an earlier update (the installer has finished with them by now)
        if app.config.check_on_start && app.opts.screenshot.is_none() { app.check_updates(&cc.egui_ctx); }
        if let Some(v) = app.opts.fake_update.clone().and_then(|v| Version::parse(&v)) {
            let file = self_update::File { platform: platform().into(), kind: "installer".into(), file: "fake".into(), size: 1, sha256: "0".repeat(64) };
            app.launcher_update = Some(Update { version: v, notes: "A test banner: nothing is downloaded.".into(), date: String::new(), file, url: String::new(), prerelease: false });
        } else if app.config.check_launcher && app.opts.screenshot.is_none() { app.check_launcher(&cc.egui_ctx, false); }
        app
    }

    // ---- state ---------------------------------------------------------------------------------------------------------------------------------------

    fn refresh(&mut self) {
        self.installs = install::list_installed(&self.dirs);
        self.entries = self.config.projects.iter().map(|r| match projects::open_project(Path::new(&r.dir)) {
            Ok(p) => Entry::Ok(p),
            Err(e) => Entry::Broken { dir: PathBuf::from(&r.dir), why: e.0 },
        }).collect();
        // most recently opened first
        let opened = |d: &Path| self.config.projects.iter().find(|r| Path::new(&r.dir) == d).map(|r| r.last_opened).unwrap_or(0);
        self.entries.sort_by_key(|e| std::cmp::Reverse(opened(match e { Entry::Ok(p) => &p.dir, Entry::Broken { dir, .. } => dir })));
        self.samples = self.default_install().map(projects::list_samples).unwrap_or_default();
    }
    fn default_install(&self) -> Option<&Installed> {
        Version::parse(&self.config.default_engine).and_then(|v| self.installs.iter().find(|i| i.version == v)).or_else(|| self.installs.first())
    }
    fn install_of(&self, v: Version) -> Option<&Installed> { self.installs.iter().find(|i| i.version == v) }
    fn say(&mut self, msg: impl Into<String>, color: Color32) { self.status = Some((msg.into(), color)); }
    fn save_config(&mut self) {
        if let Err(e) = self.config.save(&self.dirs) { self.say(format!("could not save the settings: {e}"), BAD); }
    }
    fn newest_available(&self) -> Option<&Available> { self.available.iter().max_by_key(|a| a.version) }
    fn update_waiting(&self) -> Option<&Available> {
        let newest = self.newest_available()?;
        let have = self.installs.first().map(|i| i.version);
        (!matches!(have, Some(h) if h >= newest.version)).then_some(newest)
    }

    // ---- background work -----------------------------------------------------------------------------------------------------------------------------

    fn check_updates(&mut self, ctx: &egui::Context) {
        if self.checking { return; }
        self.checking = true;
        let (tx, ctx, repo) = (self.tx.clone(), ctx.clone(), self.config.repo.clone());
        std::thread::spawn(move || { let _ = tx.send(Msg::Updates(github::available(&UreqHttp::new(), &repo, platform()))); ctx.request_repaint(); });
    }
    fn check_launcher(&mut self, ctx: &egui::Context, asked: bool) {
        if self.launcher_checking { return; }
        self.launcher_checking = true;
        let (tx, ctx, repo, pre) = (self.tx.clone(), ctx.clone(), self.config.launcher_repo().to_string(), self.config.launcher_prereleases);
        std::thread::spawn(move || {
            let r = self_update::find(&UreqHttp::new(), &repo, platform(), self_update::current_version(), pre);
            let _ = tx.send(Msg::LauncherCheck(r, asked));
            ctx.request_repaint();
        });
    }
    /// Downloads and verifies the installer; when it is ready the launcher starts it and quits (see `poll`).
    fn update_launcher(&mut self, ctx: &egui::Context) {
        let Some(u) = self.launcher_update.clone() else { return };
        if self.launcher_job.is_some() { return; }
        if self.opts.fake_update.is_some() { return self.say("this is a test banner: there is nothing to download", WARN); }
        let progress = Arc::new(Progress::default());
        self.launcher_job = Some(progress.clone());
        let (tx, ctx, dirs) = (self.tx.clone(), ctx.clone(), self.dirs.clone());
        std::thread::spawn(move || {
            let r = self_update::download(&UreqHttp::new(), &dirs, &u, &mut |done, total| {
                progress.done.store(done, Ordering::Relaxed);
                progress.total.store(total.unwrap_or(u.file.size), Ordering::Relaxed);
                ctx.request_repaint();
                !progress.cancel.load(Ordering::Relaxed)
            }).map(|p| (p, u));
            let _ = tx.send(Msg::LauncherDownloaded(r));
            ctx.request_repaint();
        });
    }
    fn start_install(&mut self, ctx: &egui::Context, a: Available) {
        if self.install_job.is_some() { return; }
        let progress = Arc::new(Progress::default());
        self.install_job = Some((a.version, progress.clone()));
        let (tx, ctx, dirs) = (self.tx.clone(), ctx.clone(), self.dirs.clone());
        std::thread::spawn(move || {
            let r = install::download_and_install(&UreqHttp::new(), &dirs, &a, &mut |done, total| {
                progress.done.store(done, Ordering::Relaxed);
                progress.total.store(total.unwrap_or(a.archive.size), Ordering::Relaxed);
                ctx.request_repaint();
                !progress.cancel.load(Ordering::Relaxed)
            });
            let _ = tx.send(Msg::Installed(r));
            ctx.request_repaint();
        });
    }
    fn install_file(&mut self, ctx: &egui::Context, path: String) {
        // a local archive named ignis-<x.y.z>-<platform>.<ext>; no checksum to compare, so this is for archives the user built or already trusts
        let p = PathBuf::from(path.trim());
        let version = p.file_name().and_then(|n| n.to_str()).and_then(|n| n.strip_prefix("ignis-")).and_then(|n| n.split('-').next()).and_then(Version::parse);
        let Some(v) = version else { return self.say("the file name must look like ignis-0.0.1-linux-x64.tar.gz", BAD) };
        if self.install_job.is_some() { return; }
        self.install_job = Some((v, Arc::new(Progress::default())));
        let (tx, ctx, dirs) = (self.tx.clone(), ctx.clone(), self.dirs.clone());
        std::thread::spawn(move || { let _ = tx.send(Msg::Installed(install::install_archive(&dirs, &p, None, v))); ctx.request_repaint(); });
    }
    fn build_script(&mut self, ctx: &egui::Context, dir: PathBuf) {
        let Some(Entry::Ok(project)) = self.entries.iter().find(|e| matches!(e, Entry::Ok(p) if p.dir == dir)) else { return };
        let mut cmd = match launch::build_script_command(project) { Ok(c) => c, Err(e) => return self.say(e.0, BAD) };
        if !self.building.insert(dir.clone()) { return; }
        self.say(format!("building the script of {} ...", project.manifest.name), TEXT_DIM);
        let (tx, ctx) = (self.tx.clone(), ctx.clone());
        std::thread::spawn(move || {
            let out = cmd.output();
            let (ok, log) = match out {
                Ok(o) => (o.status.success(), String::from_utf8_lossy(&o.stderr).lines().rev().take(12).collect::<Vec<_>>().into_iter().rev().collect::<Vec<_>>().join("\n")),
                Err(e) => (false, e.to_string()),
            };
            let _ = tx.send(Msg::Built { dir, ok, log });
            ctx.request_repaint();
        });
    }
    fn poll(&mut self) {
        while let Ok(m) = self.rx.try_recv() {
            match m {
                Msg::Updates(r) => {
                    self.checking = false;
                    match r {
                        Ok((list, skipped)) => {
                            self.checked = true;
                            self.skipped = skipped;
                            self.available = list;
                            if self.status.as_ref().is_some_and(|s| s.1 == BAD) { self.status = None; }
                        }
                        Err(e) => self.say(format!("could not check for updates: {e}"), WARN),
                    }
                }
                Msg::Installed(r) => {
                    self.install_job = None;
                    match r {
                        Ok(i) => { self.say(format!("Ignis {} is installed", i.version), OK); self.refresh(); }
                        Err(e) => self.say(format!("install failed: {e}"), BAD),
                    }
                }
                Msg::LauncherCheck(r, asked) => {
                    self.launcher_checking = false;
                    self.launcher_checked = true;
                    match r {
                        Ok((u, skipped)) => {
                            let skipped_version = Version::parse(&self.config.skipped_launcher);
                            self.launcher_update = u.filter(|u| asked || Some(u.version) != skipped_version);
                            if asked {
                                match &self.launcher_update {
                                    Some(u) => self.say(format!("launcher {} is available", u.version), OK),
                                    None => self.say(format!("the launcher is up to date ({})", self_update::current_version()), OK),
                                }
                            }
                            if let Some(s) = skipped.first() { self.say(format!("skipped a launcher release — {s}"), WARN); }
                        }
                        Err(e) => if asked { self.say(format!("could not check for a launcher update: {e}"), WARN) },
                    }
                }
                Msg::LauncherDownloaded(r) => {
                    self.launcher_job = None;
                    let started = r.and_then(|(path, u)| {
                        let cmd = self_update::install_command(&self.dirs, &path, &u)?;
                        self_update::start_install(cmd)?;
                        Ok(u)
                    });
                    match started {
                        Ok(u) => { self.say(format!("installing launcher {} — the launcher restarts", u.version), OK); self.quit_for_update = true; }
                        Err(e) => self.say(format!("the launcher update failed: {e}"), BAD),
                    }
                }
                Msg::Built { dir, ok, log } => {
                    self.building.remove(&dir);
                    if ok { self.say("script built", OK); } else { self.say(format!("the script did not build:\n{log}"), BAD); }
                    self.refresh();
                }
            }
        }
    }

    // ---- actions ---------------------------------------------------------------------------------------------------------------------------------------

    fn project(&self, dir: &Path) -> Option<&Project> { self.entries.iter().find_map(|e| match e { Entry::Ok(p) if p.dir == dir => Some(p), _ => None }) }

    /// The install to start a project with: the version it is pinned to.
    fn engine_for(&self, p: &Project) -> std::result::Result<&Installed, String> {
        let v = p.manifest.engine_version().ok_or("the project has no valid engine version")?;
        self.install_of(v).ok_or_else(|| format!("Ignis {v} is not installed (install it from the Engine tab, or switch the project to an installed version)"))
    }
    fn launch(&mut self, dir: &Path, play: bool) {
        let Some(project) = self.project(dir) else { return };
        let started = match self.engine_for(project) {
            Ok(install) => launch::spawn(if play { launch::play_command(install, project) } else { launch::editor_command(install, project) }).map(|_| ()).map_err(|e| e.0),
            Err(e) => Err(e),
        };
        match started {
            Ok(()) => {
                let name = project.manifest.name.clone();
                self.config.touch(dir);
                self.save_config();
                self.say(format!("{} {name}", if play { "playing" } else { "opening" }), OK);
            }
            Err(e) => self.say(e, BAD),
        }
    }
    fn reveal(&mut self, dir: &Path) {
        let opener = if cfg!(windows) { "explorer" } else if cfg!(target_os = "macos") { "open" } else { "xdg-open" };
        if std::process::Command::new(opener).arg(dir).spawn().is_err() { self.say(format!("could not open {}", dir.display()), BAD); }
    }
    fn add_project(&mut self, path: &str) {
        match projects::open_project(Path::new(path.trim())) {
            Ok(p) => {
                if self.config.add_project(&p.dir) { self.save_config(); self.say(format!("added {}", p.manifest.name), OK); } else { self.say("that project is already in the list", WARN); }
                self.refresh();
            }
            Err(e) => self.say(e.0, BAD),
        }
    }
    fn create_project(&mut self) {
        let c = &self.create;
        let Some(v) = c.engine else { return };
        let Some(install) = self.install_of(v) else { return };
        let r = projects::create_from_sample(install, &c.sample, Path::new(c.location.trim()), c.folder.trim(), Some(&c.name));
        match r {
            Ok(p) => {
                self.config.projects_dir = self.create.location.trim().to_string();
                self.config.add_project(&p.dir);
                self.save_config();
                self.create.open = false;
                self.say(format!("created {} in {}", p.manifest.name, p.dir.display()), OK);
                self.refresh();
                self.tab = Tab::Library;
            }
            Err(e) => self.create.error = e.0,
        }
    }
    fn apply(&mut self, ctx: &egui::Context, a: Action) {
        match a {
            Action::OpenEditor(d) => self.launch(&d, false),
            Action::Play(d) => self.launch(&d, true),
            Action::BuildScript(d) => self.build_script(ctx, d),
            Action::Reveal(d) => self.reveal(&d),
            Action::Remove(d) => { self.config.remove_project(&d); self.save_config(); self.refresh(); self.say("removed from the list (the folder was not touched)", TEXT_DIM); }
            Action::SetEngine(d, v) => {
                if let Some(p) = self.project(&d).cloned() {
                    match projects::set_engine(&p, v) { Ok(_) => { self.say(format!("{} now uses Ignis {v}", p.manifest.name), OK); self.refresh(); } Err(e) => self.say(e.0, BAD) }
                }
            }
            Action::Install(av) => self.start_install(ctx, av),
            Action::Uninstall(v) => match install::uninstall(&self.dirs, v) { Ok(()) => { self.say(format!("removed Ignis {v}"), TEXT_DIM); self.refresh(); } Err(e) => self.say(e.0, BAD) },
            Action::CancelInstall => if let Some((_, p)) = &self.install_job { p.cancel.store(true, Ordering::Relaxed); },
            Action::CheckUpdates => self.check_updates(ctx),
            Action::InstallFile(p) => self.install_file(ctx, p),
            Action::AddProject(p) => self.add_project(&p),
            Action::MakeDefault(v) => { self.config.default_engine = v.to_string(); self.save_config(); self.refresh(); }
            Action::ChooseSample(id) => {
                let Some(s) = self.samples.iter().find(|s| s.id == id) else { return };
                let Some(v) = self.default_install().map(|i| i.version) else { return };
                self.create = CreateDialog {
                    open: true, sample: id, name: s.project.manifest.name.clone(), folder: projects::suggest_folder_name(&s.project.manifest.name), folder_edited: false,
                    location: self.config.projects_dir(&self.dirs).to_string_lossy().into_owned(), engine: Some(v), error: String::new(),
                };
            }
            Action::Create => self.create_project(),
            Action::CheckLauncher => self.check_launcher(ctx, true),
            Action::UpdateLauncher => self.update_launcher(ctx),
            Action::SkipLauncher => {
                if let Some(u) = self.launcher_update.take() { self.config.skipped_launcher = u.version.to_string(); self.save_config(); self.say(format!("launcher {} will not be offered again (Settings > Check now still shows it)", u.version), TEXT_DIM); }
            }
            Action::ToggleLauncherNotes => self.launcher_notes = !self.launcher_notes,
            Action::CancelLauncher => if let Some(p) = &self.launcher_job { p.cancel.store(true, Ordering::Relaxed); },
        }
    }

    // ---- drawing -----------------------------------------------------------------------------------------------------------------------------------------

    fn thumbnail(&mut self, ctx: &egui::Context, path: &Path) -> Option<TextureHandle> {
        if let Some(t) = self.textures.get(path) { return t.clone(); }
        let tex = std::fs::read(path).ok().and_then(|bytes| image::load_from_memory(&bytes).ok()).map(|img| {
            let rgba = img.to_rgba8();
            let size = [rgba.width() as usize, rgba.height() as usize];
            ctx.load_texture(path.to_string_lossy(), egui::ColorImage::from_rgba_unmultiplied(size, rgba.as_raw()), egui::TextureOptions::LINEAR)
        });
        self.textures.insert(path.to_path_buf(), tex.clone());
        tex
    }

    /// The 16:9 picture of a card: the thumbnail, or a gradient with the initial.
    fn card_art(&mut self, ui: &mut egui::Ui, width: f32, name: &str, thumb: Option<PathBuf>) {
        let (rect, _) = ui.allocate_exact_size(Vec2::new(width, width * 9.0 / 16.0), Sense::hover());
        let rounding = egui::CornerRadius { nw: 8, ne: 8, sw: 0, se: 0 };
        match thumb.and_then(|t| self.thumbnail(ui.ctx(), &t)) {
            Some(tex) => { egui::Image::new(&tex).corner_radius(rounding).paint_at(ui, rect); }
            None => {
                let (a, b) = style::gradient_for(name);
                let painter = ui.painter_at(rect);
                painter.rect_filled(rect, rounding, a);
                painter.rect_filled(egui::Rect::from_min_max(egui::pos2(rect.min.x, rect.center().y), rect.max), egui::CornerRadius::ZERO, b);
                painter.text(rect.center(), egui::Align2::CENTER_CENTER, name.chars().next().unwrap_or('?').to_uppercase().to_string(), egui::FontId::proportional(56.0), Color32::from_white_alpha(90));
            }
        }
    }

    fn sidebar(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        ui.add_space(18.0);
        ui.horizontal(|ui| {
            ui.add_space(14.0);
            ui.label(RichText::new("🔥").size(26.0));
            ui.vertical(|ui| {
                ui.add_space(-2.0);
                ui.label(RichText::new("IGNIS").size(22.0).strong().color(ACCENT));
                ui.label(RichText::new(format!("launcher {}", env!("CARGO_PKG_VERSION"))).small().color(TEXT_DIM));
            });
        });
        ui.add_space(22.0);
        for (tab, label, badge) in [(Tab::Library, "Library", None), (Tab::Samples, "Samples", None), (Tab::Engine, "Engine", self.update_waiting().map(|_| "●")), (Tab::Settings, "Settings", None)] {
            let selected = self.tab == tab;
            let (rect, resp) = ui.allocate_exact_size(Vec2::new(ui.available_width(), 38.0), Sense::click());
            let fill = if selected { Color32::from_rgb(0x2a, 0x2e, 0x38) } else if resp.hovered() { Color32::from_rgb(0x1a, 0x1d, 0x24) } else { Color32::TRANSPARENT };
            ui.painter().rect_filled(rect.shrink2(Vec2::new(8.0, 0.0)), 8.0, fill);
            if selected { ui.painter().rect_filled(egui::Rect::from_min_size(rect.min + Vec2::new(0.0, 8.0), Vec2::new(3.0, 22.0)), 2.0, ACCENT); }
            ui.painter().text(rect.left_center() + Vec2::new(26.0, 0.0), egui::Align2::LEFT_CENTER, label, egui::FontId::proportional(16.0), if selected { Color32::WHITE } else { TEXT_DIM });
            if let Some(b) = badge { ui.painter().text(rect.right_center() - Vec2::new(22.0, 0.0), egui::Align2::CENTER_CENTER, b, egui::FontId::proportional(14.0), ACCENT); }
            if resp.clicked() { self.tab = tab; }
        }
        ui.add_space(26.0);
        ui.horizontal(|ui| {
            ui.add_space(16.0);
            ui.vertical(|ui| {
                ui.label(RichText::new("Default engine").small().color(TEXT_DIM));
                match self.default_install().map(|i| i.version) {
                    Some(current) => {
                        egui::ComboBox::from_id_salt("default_engine").selected_text(format!("Ignis {current}")).width(150.0).show_ui(ui, |ui| {
                            for i in &self.installs { if ui.selectable_label(i.version == current, format!("Ignis {}", i.version)).clicked() { actions.push(Action::MakeDefault(i.version)); } }
                        });
                    }
                    None => { ui.label(RichText::new("none installed").color(WARN)); }
                }
            });
        });
    }

    fn library(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        ui.horizontal(|ui| {
            ui.heading("Library");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui.add(egui::Button::new("Add").min_size(Vec2::new(60.0, 30.0))).clicked() && !self.add_path.trim().is_empty() { actions.push(Action::AddProject(std::mem::take(&mut self.add_path))); }
                ui.add(egui::TextEdit::singleline(&mut self.add_path).hint_text("path to a project folder or .ignisproject (or drop one here)").desired_width(380.0));
            });
        });
        if self.installs.is_empty() { self.no_engine_banner(ui); }
        else if let Some(a) = self.update_waiting().cloned() {
            let first = self.installs.first().map(|i| i.version);
            egui::Frame::new().fill(Color32::from_rgb(0x2a, 0x1d, 0x14)).corner_radius(8.0).inner_margin(12.0).show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(RichText::new(format!("Ignis {} is available", a.version)).color(ACCENT).strong());
                    if let Some(f) = first { ui.label(RichText::new(format!("(you have {f})")).color(TEXT_DIM)); }
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| { if ui.button("Go to Engine").clicked() { self.tab = Tab::Engine; } });
                });
            });
        }
        ui.add_space(4.0);
        if self.entries.is_empty() {
            ui.add_space(40.0);
            ui.vertical_centered(|ui| {
                ui.label(RichText::new("No projects yet").size(22.0));
                ui.label(RichText::new("Start from a sample, or add a project folder you already have.").color(TEXT_DIM));
                ui.add_space(8.0);
                if ui.add(egui::Button::new(RichText::new("Browse samples").strong()).fill(ACCENT).min_size(Vec2::new(160.0, 38.0))).clicked() { self.tab = Tab::Samples; }
            });
            return;
        }
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            let card_w = 270.0;
            let n = self.entries.len();
            card_grid(ui, n, card_w, |ui, i| {
                // (cloned so drawing can borrow self again for textures)
                let entry = match &self.entries[i] { Entry::Ok(p) => Ok(p.clone()), Entry::Broken { dir, why } => Err((dir.clone(), why.clone())) };
                match entry {
                    Ok(p) => self.project_card(ui, card_w, &p, actions),
                    Err((dir, why)) => Self::broken_card(ui, card_w, &dir, &why, actions),
                }
            });
        });
    }

    fn broken_card(ui: &mut egui::Ui, w: f32, dir: &Path, why: &str, actions: &mut Vec<Action>) {
        egui::Frame::new().fill(CARD).corner_radius(10.0).inner_margin(12.0).show(ui, |ui| ui.vertical(|ui| {
            ui.set_width(w - 24.0);
            ui.label(RichText::new(dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()).strong());
            ui.label(RichText::new("cannot be opened").color(BAD));
            ui.label(RichText::new(why).small().color(TEXT_DIM));
            if ui.button("Remove from list").clicked() { actions.push(Action::Remove(dir.to_path_buf())); }
        }));
    }

    fn project_card(&mut self, ui: &mut egui::Ui, w: f32, p: &Project, actions: &mut Vec<Action>) {
        let pinned = p.manifest.engine_version();
        let installed = pinned.and_then(|v| self.install_of(v)).is_some();
        let building = self.building.contains(&p.dir);
        let frame = egui::Frame::new().fill(CARD).corner_radius(10.0).show(ui, |ui| ui.vertical(|ui| {
            ui.set_width(w);
            ui.spacing_mut().item_spacing = Vec2::new(8.0, 6.0);
            self.card_art(ui, w, &p.manifest.name, p.thumbnail());
            ui.add_space(2.0);
            egui::Frame::new().inner_margin(egui::Margin::symmetric(12, 4)).show(ui, |ui| {
                ui.set_width(w - 24.0);
                ui.label(RichText::new(&p.manifest.name).size(17.0).strong());
                ui.horizontal(|ui| {
                    let col = if installed { TEXT_DIM } else { BAD };
                    ui.label(RichText::new(format!("Ignis {}", p.manifest.engine)).small().color(col));
                    if !installed { ui.label(RichText::new("not installed").small().color(BAD)); }
                    if p.has_script() {
                        if building { ui.label(RichText::new("building…").small().color(WARN)); }
                        else if p.script_built() { ui.label(RichText::new("script ready").small().color(OK)); }
                        else { ui.label(RichText::new("script not built").small().color(WARN)); }
                    }
                });
                if !p.manifest.description.is_empty() {
                    ui.label(RichText::new(truncate(&p.manifest.description, 90)).small().color(TEXT_DIM));
                }
                ui.add_space(4.0);
                ui.horizontal(|ui| {
                    if ui.add_enabled(installed, egui::Button::new(RichText::new("Open").strong()).fill(if installed { ACCENT } else { CARD_HOVER })).clicked() { actions.push(Action::OpenEditor(p.dir.clone())); }
                    if ui.add_enabled(installed, egui::Button::new("Play")).clicked() { actions.push(Action::Play(p.dir.clone())); }
                    ui.menu_button("More", |ui| {
                        if p.has_script() && ui.add_enabled(!building, egui::Button::new("Build script")).clicked() { actions.push(Action::BuildScript(p.dir.clone())); ui.close_menu(); }
                        ui.menu_button("Use engine", |ui| {
                            for i in &self.installs {
                                if ui.selectable_label(pinned == Some(i.version), format!("Ignis {}", i.version)).clicked() { actions.push(Action::SetEngine(p.dir.clone(), i.version)); ui.close_menu(); }
                            }
                            if self.installs.is_empty() { ui.label("no versions installed"); }
                        });
                        if ui.button("Show folder").clicked() { actions.push(Action::Reveal(p.dir.clone())); ui.close_menu(); }
                        if ui.button("Remove from list").clicked() { actions.push(Action::Remove(p.dir.clone())); ui.close_menu(); }
                    });
                });
            });
            ui.add_space(6.0);
        }));
        if frame.response.hovered() { ui.painter().rect_stroke(frame.response.rect, 10.0, egui::Stroke::new(1.0_f32, style::ACCENT_DIM), egui::StrokeKind::Inside); }
    }

    fn no_engine_banner(&mut self, ui: &mut egui::Ui) {
        egui::Frame::new().fill(Color32::from_rgb(0x2d, 0x1a, 0x1a)).corner_radius(8.0).inner_margin(12.0).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("No engine version is installed.").color(BAD).strong());
                ui.label(RichText::new("Install one to open projects.").color(TEXT_DIM));
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| { if ui.button("Go to Engine").clicked() { self.tab = Tab::Engine; } });
            });
        });
    }

    fn samples_tab(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        ui.heading("Samples");
        ui.label(RichText::new("Each sample is copied into a new project folder of your own; the original stays untouched.").color(TEXT_DIM));
        if self.installs.is_empty() { self.no_engine_banner(ui); return; }
        if self.samples.is_empty() { ui.label("This engine version ships no samples."); return; }
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            let w = 270.0;
            let samples = self.samples.clone();
            card_grid(ui, samples.len(), w, |ui, i| {
                let s = &samples[i];
                egui::Frame::new().fill(CARD).corner_radius(10.0).show(ui, |ui| ui.vertical(|ui| {
                    ui.set_width(w);
                    self.card_art(ui, w, &s.project.manifest.name, s.project.thumbnail());
                    egui::Frame::new().inner_margin(egui::Margin::symmetric(12, 6)).show(ui, |ui| {
                        ui.set_width(w - 24.0);
                        ui.label(RichText::new(&s.project.manifest.name).size(17.0).strong());
                        ui.label(RichText::new(truncate(&s.project.manifest.description, 130)).small().color(TEXT_DIM));
                        if s.project.has_script() { ui.label(RichText::new("includes a Rust script").small().color(WARN)); }
                        ui.add_space(4.0);
                        if ui.add(egui::Button::new(RichText::new("Create project").strong()).fill(ACCENT)).clicked() { actions.push(Action::ChooseSample(s.id.clone())); }
                    });
                    ui.add_space(6.0);
                }));
            });
        });
    }

    fn create_window(&mut self, ctx: &egui::Context, actions: &mut Vec<Action>) {
        if !self.create.open { return; }
        let mut open = true;
        egui::Window::new("Create project").open(&mut open).collapsible(false).resizable(false).anchor(egui::Align2::CENTER_CENTER, Vec2::ZERO).show(ctx, |ui| {
            ui.set_width(460.0);
            let c = &mut self.create;
            egui::Grid::new("create_grid").num_columns(2).spacing([12.0, 10.0]).show(ui, |ui| {
                ui.label("Name");
                if ui.add(egui::TextEdit::singleline(&mut c.name).desired_width(320.0)).changed() && !c.folder_edited { c.folder = projects::suggest_folder_name(&c.name); }
                ui.end_row();
                ui.label("Folder");
                if ui.add(egui::TextEdit::singleline(&mut c.folder).desired_width(320.0)).changed() { c.folder_edited = true; }
                ui.end_row();
                ui.label("Location");
                ui.add(egui::TextEdit::singleline(&mut c.location).desired_width(320.0));
                ui.end_row();
                ui.label("Engine");
                let current = c.engine;
                egui::ComboBox::from_id_salt("create_engine").selected_text(current.map(|v| format!("Ignis {v}")).unwrap_or_default()).show_ui(ui, |ui| {
                    for i in &self.installs { if ui.selectable_label(current == Some(i.version), format!("Ignis {}", i.version)).clicked() { c.engine = Some(i.version); } }
                });
                ui.end_row();
            });
            let target = Path::new(c.location.trim()).join(c.folder.trim());
            ui.label(RichText::new(format!("Creates {}", target.display())).small().color(TEXT_DIM));
            if !c.error.is_empty() { ui.label(RichText::new(&c.error).color(BAD)); }
            let ok = projects::valid_folder_name(c.folder.trim()) && !c.name.trim().is_empty() && !c.location.trim().is_empty();
            ui.horizontal(|ui| {
                if ui.add_enabled(ok, egui::Button::new(RichText::new("Create").strong()).fill(ACCENT)).clicked() { actions.push(Action::Create); }
                if ui.button("Cancel").clicked() { c.open = false; }
            });
        });
        if !open { self.create.open = false; }
    }

    fn engine_tab(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        ui.horizontal(|ui| {
            ui.heading("Engine versions");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let label = if self.checking { "Checking…" } else { "Check for updates" };
                if ui.add_enabled(!self.checking, egui::Button::new(label)).clicked() { actions.push(Action::CheckUpdates); }
            });
        });
        if let Some((v, p)) = &self.install_job {
            let (done, total) = (p.done.load(Ordering::Relaxed), p.total.load(Ordering::Relaxed));
            ui.horizontal(|ui| {
                ui.label(format!("Installing Ignis {v}"));
                let frac = if total > 0 { done as f32 / total as f32 } else { 0.0 };
                ui.add(egui::ProgressBar::new(frac).desired_width(300.0).text(if total > 0 { format!("{:.1} / {:.1} MB", done as f64 / 1e6, total as f64 / 1e6) } else { "unpacking…".into() }));
                if ui.button("Cancel").clicked() { actions.push(Action::CancelInstall); }
            });
        }
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            ui.label(RichText::new("Installed").size(18.0).strong());
            if self.installs.is_empty() { ui.label(RichText::new("Nothing installed yet. Pick a version below.").color(TEXT_DIM)); }
            let default = self.default_install().map(|i| i.version);
            for i in &self.installs {
                egui::Frame::new().fill(CARD).corner_radius(8.0).inner_margin(12.0).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(format!("Ignis {}", i.version)).size(16.0).strong());
                        if default == Some(i.version) { ui.label(RichText::new("default").small().color(OK)); }
                        let used = self.entries.iter().filter(|e| matches!(e, Entry::Ok(p) if p.manifest.engine_version() == Some(i.version))).count();
                        if used > 0 { ui.label(RichText::new(format!("{used} project{}", if used == 1 { "" } else { "s" })).small().color(TEXT_DIM)); }
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if ui.button("Uninstall").clicked() { actions.push(Action::Uninstall(i.version)); }
                            if default != Some(i.version) && ui.button("Make default").clicked() { actions.push(Action::MakeDefault(i.version)); }
                            if ui.button("Show folder").clicked() { actions.push(Action::Reveal(i.dir.clone())); }
                        });
                    });
                    ui.label(RichText::new(i.dir.display().to_string()).small().color(TEXT_DIM));
                });
            }
            ui.add_space(8.0);
            ui.label(RichText::new("Available").size(18.0).strong());
            if !self.checked && !self.checking { ui.label(RichText::new("Press “Check for updates” to list the versions published on GitHub.").color(TEXT_DIM)); }
            if self.checking { ui.label(RichText::new("Looking for releases…").color(TEXT_DIM)); }
            if self.checked && self.available.is_empty() { ui.label(RichText::new("No releases found for this platform.").color(TEXT_DIM)); }
            let busy = self.install_job.is_some();
            let avail = self.available.clone();
            for a in avail {
                let have = self.install_of(a.version).is_some();
                egui::Frame::new().fill(CARD).corner_radius(8.0).inner_margin(12.0).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(format!("Ignis {}", a.version)).size(16.0).strong());
                        if a.prerelease { ui.label(RichText::new("pre-release").small().color(WARN)); }
                        ui.label(RichText::new(format!("{:.1} MB", a.archive.size as f64 / 1e6)).small().color(TEXT_DIM));
                        if !a.date.is_empty() { ui.label(RichText::new(a.date.get(..10).unwrap_or(&a.date)).small().color(TEXT_DIM)); }
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if have { ui.label(RichText::new("✔ installed").color(OK)); }
                            else if ui.add_enabled(!busy, egui::Button::new(RichText::new("Install").strong()).fill(if busy { CARD_HOVER } else { ACCENT })).clicked() { actions.push(Action::Install(a.clone())); }
                            if !a.notes.is_empty() {
                                let open = self.expanded_notes.contains(&a.version);
                                if ui.button(if open { "Hide notes" } else { "Notes" }).clicked() { if open { self.expanded_notes.remove(&a.version); } else { self.expanded_notes.insert(a.version); } }
                            }
                        });
                    });
                    if self.expanded_notes.contains(&a.version) { ui.label(RichText::new(&a.notes).small().color(TEXT_DIM)); }
                });
            }
            for s in &self.skipped { ui.label(RichText::new(format!("skipped {s}")).small().color(TEXT_DIM)); }
            ui.add_space(8.0);
            ui.label(RichText::new("From a file").size(18.0).strong());
            ui.label(RichText::new("An engine archive you built or downloaded yourself (ignis-<version>-<platform>.zip / .tar.gz). Nothing is checked against a manifest, so only use archives you trust.").small().color(TEXT_DIM));
            ui.horizontal(|ui| {
                ui.add(egui::TextEdit::singleline(&mut self.file_path).hint_text("path to the archive").desired_width(480.0));
                if ui.add_enabled(!busy && !self.file_path.trim().is_empty(), egui::Button::new("Install")).clicked() { actions.push(Action::InstallFile(self.file_path.clone())); }
            });
        });
    }

    /// "A new launcher is available": shown above every tab until it is installed or skipped.
    fn launcher_banner(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        let Some(u) = self.launcher_update.clone() else { return };
        egui::Frame::new().fill(CARD).stroke(egui::Stroke::new(1.0_f32, ACCENT)).corner_radius(8.0).inner_margin(12.0).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.horizontal(|ui| {
                ui.label(RichText::new(format!("Launcher {} is available", u.version)).size(16.0).strong().color(ACCENT));
                ui.label(RichText::new(format!("you have {}", self_update::current_version())).small().color(TEXT_DIM));
                if u.prerelease { ui.label(RichText::new("pre-release").small().color(WARN)); }
                ui.label(RichText::new(format!("{:.1} MB", u.file.size as f64 / 1e6)).small().color(TEXT_DIM));
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    match &self.launcher_job {
                        Some(p) => {
                            if ui.button("Cancel").clicked() { actions.push(Action::CancelLauncher); }
                            let (done, total) = (p.done.load(Ordering::Relaxed), p.total.load(Ordering::Relaxed));
                            ui.add(egui::ProgressBar::new(if total > 0 { done as f32 / total as f32 } else { 0.0 }).desired_width(220.0).text("downloading…"));
                        }
                        None => {
                            if ui.add(egui::Button::new(RichText::new("Update and restart").strong()).fill(ACCENT)).clicked() { actions.push(Action::UpdateLauncher); }
                            if ui.button("Skip this version").clicked() { actions.push(Action::SkipLauncher); }
                            if !u.notes.is_empty() && ui.button(if self.launcher_notes { "Hide notes" } else { "Notes" }).clicked() { actions.push(Action::ToggleLauncherNotes); }
                        }
                    }
                });
            });
            if self.launcher_notes { ui.label(RichText::new(&u.notes).small().color(TEXT_DIM)); }
        });
        ui.add_space(10.0);
    }

    fn settings_tab(&mut self, ui: &mut egui::Ui, actions: &mut Vec<Action>) {
        ui.heading("Settings");
        let mut changed = false;
        egui::Grid::new("settings").num_columns(2).spacing([14.0, 12.0]).show(ui, |ui| {
            ui.label("Check for engine updates on start");
            changed |= ui.checkbox(&mut self.config.check_on_start, "").changed();
            ui.end_row();
            ui.label("New projects go in");
            let mut dir = self.config.projects_dir(&self.dirs).to_string_lossy().into_owned();
            if ui.add(egui::TextEdit::singleline(&mut dir).desired_width(420.0)).changed() { self.config.projects_dir = dir; changed = true; }
            ui.end_row();
            ui.label("Engine releases come from");
            if ui.add(egui::TextEdit::singleline(&mut self.config.repo).desired_width(420.0).hint_text("owner/name on GitHub")).changed() { changed = true; }
            ui.end_row();
            ui.label("Check for a new launcher on start");
            changed |= ui.checkbox(&mut self.config.check_launcher, "").changed();
            ui.end_row();
            ui.label("Launcher updates come from");
            if ui.add(egui::TextEdit::singleline(&mut self.config.launcher_repo).desired_width(420.0).hint_text(format!("owner/name on GitHub (default {})", ignis_launcher_core::config::DEFAULT_LAUNCHER_REPO))).changed() { changed = true; }
            ui.end_row();
            ui.label("Launcher pre-releases");
            changed |= ui.checkbox(&mut self.config.launcher_prereleases, "also offer pre-releases").changed();
            ui.end_row();
            ui.label(format!("Launcher {}", self_update::current_version()));
            ui.horizontal(|ui| {
                if ui.add_enabled(!self.launcher_checking && self.launcher_job.is_none(), egui::Button::new("Check now")).clicked() { actions.push(Action::CheckLauncher); }
                if self.launcher_checking { ui.label(RichText::new("looking…").color(TEXT_DIM)); }
                else if self.launcher_update.is_none() && self.launcher_checked { ui.label(RichText::new("up to date").color(OK)); }
            });
            ui.end_row();
            ui.label("Launcher data");
            ui.label(RichText::new(self.dirs.root.display().to_string()).color(TEXT_DIM));
            ui.end_row();
        });
        let launcher_repo_ok = self.config.launcher_repo.trim().is_empty() || github::valid_repo(self.config.launcher_repo.trim());
        if !github::valid_repo(&self.config.repo) || !launcher_repo_ok { ui.label(RichText::new("that is not a GitHub repository (owner/name)").color(BAD)); }
        else if changed { self.save_config(); }
        ui.add_space(14.0);
        ui.label(RichText::new("Projects are folders you choose; the launcher only reads their .ignisproject file and never writes inside them except when it creates one from a sample or changes its engine version.").small().color(TEXT_DIM));
    }
}

/// Lays `n` cards of width `w` out in rows that fit the available width (egui's wrapped layout does not wrap framed cards reliably).
fn card_grid(ui: &mut egui::Ui, n: usize, w: f32, mut card: impl FnMut(&mut egui::Ui, usize)) {
    let gap = 16.0;
    let cols = (((ui.available_width() + gap) / (w + gap)).floor() as usize).max(1);
    let mut i = 0;
    while i < n {
        ui.horizontal_top(|ui| {
            ui.spacing_mut().item_spacing.x = gap;
            for _ in 0..cols { if i < n { card(ui, i); i += 1; } }
        });
        ui.add_space(6.0);
    }
}

fn truncate(s: &str, n: usize) -> String {
    if s.chars().count() <= n { s.to_string() } else { format!("{}…", s.chars().take(n).collect::<String>().trim_end()) }
}

impl eframe::App for LauncherApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.poll();
        self.frame += 1;
        // dropped project folders / manifests
        let dropped: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect());
        let mut actions: Vec<Action> = dropped.into_iter().map(|p| Action::AddProject(p.to_string_lossy().into_owned())).collect();

        egui::TopBottomPanel::bottom("status").frame(egui::Frame::new().fill(style::SIDEBAR).inner_margin(egui::Margin::symmetric(16, 8))).show(ctx, |ui| {
            let mut clear = false;
            match &self.status {
                Some((m, c)) => { ui.horizontal(|ui| { ui.label(RichText::new(m).color(*c)); ui.with_layout(Layout::right_to_left(Align::Center), |ui| { if ui.small_button("✕").clicked() { clear = true; } }); }); }
                None => { ui.label(RichText::new(format!("{} installed · {} projects · {}", self.installs.len(), self.entries.len(), platform())).small().color(TEXT_DIM)); }
            }
            if clear { self.status = None; }
        });
        egui::SidePanel::left("sidebar").exact_width(210.0).resizable(false).frame(egui::Frame::new().fill(style::SIDEBAR)).show(ctx, |ui| self.sidebar(ui, &mut actions));
        egui::CentralPanel::default().frame(egui::Frame::new().fill(style::BG).inner_margin(egui::Margin::same(24))).show(ctx, |ui| {
            self.launcher_banner(ui, &mut actions);
            match self.tab {
            Tab::Library => self.library(ui, &mut actions),
            Tab::Samples => self.samples_tab(ui, &mut actions),
            Tab::Engine => self.engine_tab(ui, &mut actions),
            Tab::Settings => self.settings_tab(ui, &mut actions),
            }
        });
        self.create_window(ctx, &mut actions);
        for a in actions { self.apply(ctx, a); }

        if self.quit_for_update { ctx.send_viewport_cmd(egui::ViewportCommand::Close); }

        // --screenshot: let the first frames settle, ask for one, save it, quit
        if let Some(path) = self.opts.screenshot.clone() {
            if self.frame == 8 { ctx.send_viewport_cmd(egui::ViewportCommand::Screenshot(egui::UserData::default())); }
            let shot = ctx.input(|i| i.events.iter().find_map(|e| if let egui::Event::Screenshot { image, .. } = e { Some(image.clone()) } else { None }));
            if let Some(img) = shot {
                let bytes: Vec<u8> = img.pixels.iter().flat_map(|c| c.to_array()).collect();
                match image::save_buffer(&path, &bytes, img.width() as u32, img.height() as u32, image::ColorType::Rgba8) {
                    Ok(()) => println!("wrote {}", path.display()),
                    Err(e) => eprintln!("could not write {}: {e}", path.display()),
                }
                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
            }
            ctx.request_repaint();
        }
    }
}
