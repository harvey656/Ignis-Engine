//! Projects: reading `.ignisproject` manifests (same rules as `engine/scene/project_manifest.cpp`) and creating a project from a sample template.
use std::fs;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::install::Installed;
use crate::version::Version;
use crate::{err, Error, Result};

pub const MANIFEST_NAME: &str = ".ignisproject";
pub const IGNIS_RS_PLACEHOLDER: &str = "{{IGNIS_RS_PATH}}";

#[derive(Serialize, Deserialize, Clone, Debug, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct Manifest {
    pub format: String,
    pub version: u32,
    pub name: String,
    #[serde(default, skip_serializing_if = "String::is_empty")] pub description: String,
    pub engine: String,
    #[serde(default, skip_serializing_if = "String::is_empty")] pub main_scene: String,
    #[serde(default, skip_serializing_if = "String::is_empty")] pub editor_project: String,
    #[serde(default, skip_serializing_if = "String::is_empty")] pub script: String,
    #[serde(default, skip_serializing_if = "String::is_empty")] pub thumbnail: String,
}

/// A relative path that stays inside the project: non-empty, `/` separators, no `..`, no leading `/`, no `:` or `\` or control characters.
pub fn path_is_safe(rel: &str) -> bool {
    if rel.is_empty() || rel.starts_with('/') || rel.ends_with('/') { return false; }
    if rel.chars().any(|c| c == '\\' || c == ':' || (c as u32) < 0x20) { return false; }
    rel.split('/').all(|p| !p.is_empty() && p != "." && p != "..")
}

/// `{lib:NAME}` -> this platform's cdylib file name (other text is unchanged).
fn expand_lib(s: &str) -> String {
    let key = "{lib:";
    match s.find(key).and_then(|a| s[a..].find('}').map(|b| (a, a + b))) {
        Some((a, b)) => {
            let name = &s[a + key.len()..b];
            let file = if cfg!(windows) { format!("{name}.dll") } else if cfg!(target_os = "macos") { format!("lib{name}.dylib") } else { format!("lib{name}.so") };
            format!("{}{}{}", &s[..a], file, &s[b + 1..])
        }
        None => s.to_string(),
    }
}

impl Manifest {
    pub fn parse(text: &str) -> Result<Manifest> {
        let m: Manifest = serde_json::from_str(text)?;
        if m.format != "ignis-project" { return err("'format' must be \"ignis-project\""); }
        if m.version != 1 { return err("unsupported manifest 'version' (this launcher reads version 1)"); }
        if m.name.is_empty() || m.name.chars().count() > 80 || m.name.chars().any(|c| (c as u32) < 0x20) { return err("'name' is required (1 to 80 characters)"); }
        if Version::parse(&m.engine).is_none() { return err("'engine' must be a version like 0.0.1"); }
        for (key, p) in [("main_scene", &m.main_scene), ("editor_project", &m.editor_project), ("script", &m.script), ("thumbnail", &m.thumbnail)] {
            // the {lib:NAME} template stands for a file name
            let flat = expand_lib(p);
            if !p.is_empty() && !path_is_safe(&flat) { return err(format!("'{key}' must be a relative path inside the project: {p}")); }
        }
        Ok(m)
    }
    pub fn engine_version(&self) -> Option<Version> { Version::parse(&self.engine) }
    pub fn to_json(&self) -> String { serde_json::to_string_pretty(self).unwrap_or_default() + "\n" }
    /// `{lib:NAME}` -> this platform's script library file name.
    pub fn script_path(&self) -> Option<String> { (!self.script.is_empty()).then(|| expand_lib(&self.script)) }
}

/// A project on disk.
#[derive(Clone, Debug)]
pub struct Project { pub dir: PathBuf, pub manifest: Manifest }
impl Project {
    pub fn manifest_path(&self) -> PathBuf { self.dir.join(MANIFEST_NAME) }
    pub fn thumbnail(&self) -> Option<PathBuf> {
        let p = self.dir.join(&self.manifest.thumbnail);
        (!self.manifest.thumbnail.is_empty() && p.is_file()).then_some(p)
    }
    pub fn has_script(&self) -> bool { self.manifest.script_path().is_some() }
    pub fn script_built(&self) -> bool { self.manifest.script_path().is_some_and(|s| self.dir.join(s).is_file()) }
    pub fn script_dir(&self) -> PathBuf { self.dir.join("script") }
}

/// Accepts the project folder or the `.ignisproject` file itself.
pub fn open_project(path: &Path) -> Result<Project> {
    let manifest_path = if path.is_dir() { path.join(MANIFEST_NAME) } else { path.to_path_buf() };
    if manifest_path.file_name().and_then(|n| n.to_str()) != Some(MANIFEST_NAME) { return err(format!("not an Ignis project: expected a folder with a {MANIFEST_NAME} file")); }
    let text = fs::read_to_string(&manifest_path).map_err(|e| Error(format!("cannot read {}: {e}", manifest_path.display())))?;
    let manifest = Manifest::parse(&text).map_err(|e| Error(format!("{}: {e}", manifest_path.display())))?;
    let dir = manifest_path.parent().map(Path::to_path_buf).unwrap_or_default();
    Ok(Project { dir, manifest })
}

/// A sample template inside an engine install.
#[derive(Clone, Debug)]
pub struct Sample { pub id: String, pub project: Project }
pub fn list_samples(install: &Installed) -> Vec<Sample> {
    let mut out = Vec::new();
    if let Ok(rd) = fs::read_dir(install.samples_dir()) {
        for e in rd.flatten() {
            let id = e.file_name().to_string_lossy().into_owned();
            if let Ok(p) = open_project(&e.path()) { out.push(Sample { id, project: p }); }
        }
    }
    out.sort_by(|a, b| a.project.manifest.name.cmp(&b.project.manifest.name));
    out
}

/// A folder name that is safe on Windows and Linux: 1-64 characters, no separators or reserved characters, not `.`/`..`, no trailing dot or space.
pub fn valid_folder_name(name: &str) -> bool {
    if name.is_empty() || name.chars().count() > 64 || name == "." || name == ".." || name.ends_with('.') || name.ends_with(' ') || name.starts_with(' ') { return false; }
    if name.chars().any(|c| "/\\:*?\"<>|".contains(c) || (c as u32) < 0x20) { return false; }
    let upper = name.to_ascii_uppercase();
    let stem = upper.split('.').next().unwrap_or("");
    !matches!(stem, "CON" | "PRN" | "AUX" | "NUL" | "COM1" | "COM2" | "COM3" | "COM4" | "LPT1" | "LPT2" | "LPT3")
}
/// "Beacon Hunt" -> "beacon-hunt" for a suggested folder name.
pub fn suggest_folder_name(display: &str) -> String {
    let mut s: String = display.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_lowercase() } else { '-' }).collect();
    while s.contains("--") { s = s.replace("--", "-"); }
    let s = s.trim_matches('-').to_string();
    if s.is_empty() { "project".into() } else { s }
}

fn copy_tree(from: &Path, to: &Path) -> Result<()> {
    fs::create_dir_all(to)?;
    for e in fs::read_dir(from)? {
        let e = e?;
        let (src, dst) = (e.path(), to.join(e.file_name()));
        let t = e.file_type()?;
        if t.is_symlink() { continue; }   // templates contain none; never follow one out of the install
        if t.is_dir() {
            if e.file_name() == "target" { continue; }   // a build folder
            copy_tree(&src, &dst)?;
        } else { fs::copy(&src, &dst)?; }
    }
    Ok(())
}

/// Creates `<parent>/<folder>` from the sample `sample_id` of `install`: copies the template, points the script crate at the installed `ignis-rs`, sets the project's
/// engine version to the install's (and its name, if given). Refuses an existing non-empty folder. Nothing outside the new folder is written, and a failure removes
/// what was created.
pub fn create_from_sample(install: &Installed, sample_id: &str, parent: &Path, folder: &str, name: Option<&str>) -> Result<Project> {
    if !valid_folder_name(folder) { return err(format!("'{folder}' is not a usable folder name")); }
    if sample_id.contains(['/', '\\']) || sample_id.starts_with('.') { return err("bad sample name"); }
    let sample_dir = install.samples_dir().join(sample_id);
    let template = open_project(&sample_dir).map_err(|e| Error(format!("sample '{sample_id}': {e}")))?;
    let dest = parent.join(folder);
    if dest.exists() && (!dest.is_dir() || fs::read_dir(&dest)?.next().is_some()) { return err(format!("{} already exists and is not empty", dest.display())); }
    let existed = dest.exists();
    let result = (|| -> Result<Project> {
        fs::create_dir_all(&dest)?;
        copy_tree(&template.dir, &dest)?;
        let cargo = dest.join("script").join("Cargo.toml");
        if cargo.is_file() {
            let path = install.rust_bindings();
            let path = path.to_string_lossy().replace('\\', "/");   // TOML basic strings: forward slashes work everywhere
            if path.contains('"') { return err("the engine folder's path contains a quote"); }
            fs::write(&cargo, fs::read_to_string(&cargo)?.replace(IGNIS_RS_PLACEHOLDER, &path))?;
        }
        let mut m = template.manifest.clone();
        m.engine = install.version.to_string();
        if let Some(n) = name.filter(|n| !n.trim().is_empty()) { m.name = n.trim().to_string(); }
        fs::write(dest.join(MANIFEST_NAME), m.to_json())?;
        open_project(&dest)
    })();
    if result.is_err() {
        if existed { if let Ok(rd) = fs::read_dir(&dest) { for e in rd.flatten() { let _ = fs::remove_dir_all(e.path()).or_else(|_| fs::remove_file(e.path())); } } }
        else { let _ = fs::remove_dir_all(&dest); }
    }
    result
}

/// Pins a project to another installed engine version (rewrites only the manifest).
pub fn set_engine(project: &Project, v: Version) -> Result<Project> {
    let mut m = project.manifest.clone();
    m.engine = v.to_string();
    fs::write(project.manifest_path(), m.to_json())?;
    Ok(Project { dir: project.dir.clone(), manifest: m })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::install::{install_archive, testutil::*};
    use crate::paths::{platform, Dirs};

    #[test]
    fn manifest_rules() {
        let ok = |s: &str| Manifest::parse(s).is_ok();
        let base = |extra: &str| format!(r#"{{"format":"ignis-project","version":1,"name":"x","engine":"0.0.1"{extra}}}"#);
        assert!(ok(&base("")) && ok(&base(r#","main_scene":"scenes/a.json","script":"script/target/release/{lib:x}","thumbnail":"t.png""#)));
        for bad in [r#","main_scene":"../x""#, r#","script":"/abs/x.so""#, r#","thumbnail":"C:/x.png""#, r#","editor_project":"a\\b""#, r#","nope":1"#, r#","main_scene":"a//b""#] { assert!(!ok(&base(bad)), "{bad}"); }
        assert!(!ok(r#"{"format":"x","version":1,"name":"x","engine":"0.0.1"}"#));
        assert!(!ok(&base("").replace("0.0.1", "latest")) && !ok(&base("").replace("\"x\"", "\"\"")) && !ok(&base("").replace("\"version\":1", "\"version\":2")));
        let m = Manifest::parse(&base(r#","script":"s/{lib:beacons}""#)).unwrap();
        let p = m.script_path().unwrap();
        assert!(p == "s/libbeacons.so" || p == "s/beacons.dll", "{p}");
    }

    #[test]
    fn folder_names() {
        for good in ["beacon-hunt", "My Project", "a", "x.y", "ünï"] { assert!(valid_folder_name(good), "{good}"); }
        for bad in ["", ".", "..", "a/b", "a\\b", "a:b", "CON", "con.txt", "x.", "x ", " x", "a*b", &"x".repeat(65)] { assert!(!valid_folder_name(bad), "{bad}"); }
        assert_eq!(suggest_folder_name("Beacon Hunt!"), "beacon-hunt");
        assert_eq!(suggest_folder_name("***"), "project");
    }

    fn engine_with_sample(tmp: &Path) -> (Dirs, Installed) {
        let dirs = Dirs::at(tmp.join("home"));
        let mut files = engine_files("0.0.1", platform());
        let m = r#"{"format":"ignis-project","version":1,"name":"Demo","engine":"0.0.1","main_scene":"scenes/main.json","script":"script/target/release/{lib:demo}","thumbnail":"thumbnail.png"}"#;
        files.push(("projects/samples/demo/.ignisproject".into(), m.as_bytes().to_vec(), 0o644));
        files.push(("projects/samples/demo/scenes/main.json".into(), b"{}".to_vec(), 0o644));
        files.push(("projects/samples/demo/thumbnail.png".into(), b"png".to_vec(), 0o644));
        files.push(("projects/samples/demo/script/Cargo.toml".into(), format!("[dependencies]\nignis-rs = {{ path = \"{IGNIS_RS_PLACEHOLDER}\" }}\n").into_bytes(), 0o644));
        files.push(("projects/samples/demo/script/target/junk".into(), b"build output".to_vec(), 0o644));
        let ar = tmp.join("e.tar.gz");
        make_tar_gz(&ar, &files);
        let inst = install_archive(&dirs, &ar, None, Version(0, 0, 1)).unwrap();
        (dirs, inst)
    }

    #[test]
    fn samples_and_creation() {
        let tmp = tempfile::tempdir().unwrap();
        let (_dirs, inst) = engine_with_sample(tmp.path());
        let samples = list_samples(&inst);
        assert_eq!(samples.len(), 1);
        assert_eq!(samples[0].id, "demo");
        let parent = tmp.path().join("projects");
        let p = create_from_sample(&inst, "demo", &parent, "my-demo", Some("  My Demo ")).unwrap();
        assert_eq!(p.manifest.name, "My Demo");
        assert_eq!(p.manifest.engine, "0.0.1");
        assert!(p.dir.join("scenes/main.json").is_file() && p.thumbnail().is_some());
        assert!(!p.dir.join("script/target").exists(), "build output is not copied");
        let cargo = fs::read_to_string(p.dir.join("script/Cargo.toml")).unwrap();
        assert!(!cargo.contains(IGNIS_RS_PLACEHOLDER) && cargo.contains("bindings/ignis-rs"), "{cargo}");
        assert!(!p.script_built() && p.has_script());
        // the destination must be new or empty
        assert!(create_from_sample(&inst, "demo", &parent, "my-demo", None).unwrap_err().0.contains("not empty"));
        fs::create_dir_all(parent.join("empty")).unwrap();
        assert!(create_from_sample(&inst, "demo", &parent, "empty", None).is_ok());
        // hostile names
        for bad in ["../x", "a/b", "CON", ""] { assert!(create_from_sample(&inst, "demo", &parent, bad, None).is_err(), "{bad}"); }
        assert!(create_from_sample(&inst, "../demo", &parent, "z", None).is_err());
        assert!(create_from_sample(&inst, "missing", &parent, "z", None).is_err());
        assert!(!parent.join("z").exists(), "a failed creation leaves nothing behind");
        // opening by folder or by file; engine pinning rewrites only the manifest
        assert!(open_project(&p.dir).is_ok() && open_project(&p.manifest_path()).is_ok() && open_project(&p.dir.join("scenes")).is_err());
        let q = set_engine(&p, Version(0, 0, 2)).unwrap();
        assert_eq!(open_project(&q.dir).unwrap().manifest.engine, "0.0.2");
    }
}

#[cfg(test)]
mod real_samples {
    //! The sample projects shipped in this repository must parse by the launcher's rules and instantiate cleanly.
    use super::*;
    use crate::install::{InstallInfo, Installed};
    use crate::paths::EXE_SUFFIX;

    #[test]
    fn every_shipped_sample_can_be_created() {
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        // the samples are pinned to the engine version of the same commit (CMakeLists.txt `project(... VERSION x.y.z)`; test_project_manifest checks it too)
        let cmake = fs::read_to_string(repo.join("CMakeLists.txt")).unwrap();
        let engine = cmake.lines().find_map(|l| l.trim().strip_prefix("project(").and_then(|r| r.split_whitespace().skip_while(|w| *w != "VERSION").nth(1)))
            .map(|v| v.trim_end_matches(')').to_string()).expect("project(... VERSION x.y.z) in CMakeLists.txt");
        let version = Version::parse(&engine).expect("engine version");
        let fake = Installed {
            version,
            dir: repo.clone(),
            info: InstallInfo { format: "ignis-install".into(), version: 1, engine: engine.clone(), platform: crate::paths::platform().into(), editor: format!("ignis_editor{EXE_SUFFIX}"),
                                runner: format!("ignis_run{EXE_SUFFIX}"), rust_bindings: "bindings/rust/ignis-rs".into(), sample_projects: "samples/projects".into() },
        };
        let samples = list_samples(&fake);
        let ids: Vec<&str> = samples.iter().map(|s| s.id.as_str()).collect();
        for want in ["beacon-hunt", "terrain-sandbox", "physics-playground", "ui-audio-demo", "pathfinding-demo", "multiplayer-demo", "lockstep-demo", "day-night"] { assert!(ids.contains(&want), "missing sample {want}: {ids:?}"); }
        let tmp = tempfile::tempdir().unwrap();
        for s in &samples {
            assert_eq!(s.project.manifest.engine, engine, "{}", s.id);
            if !s.project.manifest.thumbnail.is_empty() { assert!(s.project.thumbnail().is_some(), "{} names a missing thumbnail", s.id); }
            let p = create_from_sample(&fake, &s.id, tmp.path(), &s.id, None).unwrap();
            assert_eq!(p.manifest.engine, engine);
            assert!(p.dir.join(&p.manifest.main_scene).is_file(), "{}: main scene missing", s.id);
            if p.has_script() {
                let cargo = fs::read_to_string(p.dir.join("script/Cargo.toml")).unwrap();
                assert!(!cargo.contains(IGNIS_RS_PLACEHOLDER) && cargo.contains("bindings/rust/ignis-rs"), "{}: {cargo}", s.id);
                assert!(p.dir.join("script/src/lib.rs").is_file());
            }
        }
    }
}
