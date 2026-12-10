//! Starting the tools: the editor and the player of a project with its pinned engine version, and building a project's Rust script.
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};

use crate::install::Installed;
use crate::projects::Project;
use crate::{err, Error, Result};

/// `ignis_editor --project <manifest>`, started in the project folder.
pub fn editor_command(install: &Installed, project: &Project) -> Command {
    let mut c = Command::new(install.editor());
    c.arg("--project").arg(project.manifest_path()).current_dir(&project.dir);
    c
}
/// `ignis_run --project <manifest>` (plays the main scene with the script, if built).
pub fn play_command(install: &Installed, project: &Project) -> Command {
    let mut c = Command::new(install.runner());
    c.arg("--project").arg(project.manifest_path()).current_dir(&project.dir);
    c
}
/// `cargo build --release` in the project's `script/` folder (only if there is one).
pub fn build_script_command(project: &Project) -> Result<Command> {
    let dir = project.script_dir();
    if !dir.join("Cargo.toml").is_file() { return err("this project has no script/ crate"); }
    let mut c = Command::new(cargo_path().ok_or_else(|| Error("cargo was not found; install Rust from https://rustup.rs to build scripts".into()))?);
    c.args(["build", "--release"]).current_dir(dir);
    Ok(c)
}

/// `cargo` from PATH, or from `~/.cargo/bin` (rustup's default, which a GUI launch may not have on its PATH).
pub fn cargo_path() -> Option<PathBuf> {
    let exe = if cfg!(windows) { "cargo.exe" } else { "cargo" };
    if let Some(paths) = std::env::var_os("PATH") {
        for p in std::env::split_paths(&paths) { let c = p.join(exe); if c.is_file() { return Some(c); } }
    }
    let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from)?;
    let c = home.join(".cargo").join("bin").join(exe);
    c.is_file().then_some(c)
}

/// Starts the tool and returns at once (the launcher does not wait for it); its output is not captured.
pub fn spawn(mut cmd: Command) -> Result<Child> {
    cmd.stdin(Stdio::null());
    cmd.spawn().map_err(|e| Error(format!("cannot start {}: {e}", Path::new(cmd.get_program()).display())))
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use crate::install::{install_archive, testutil::*};
    use crate::paths::{platform, Dirs};
    use crate::projects::open_project;
    use crate::version::Version;

    #[test]
    fn launches_with_the_project_manifest() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let ar = tmp.path().join("e.tar.gz");
        make_tar_gz(&ar, &engine_files("0.0.1", platform()));
        let inst = install_archive(&dirs, &ar, None, Version(0, 0, 1)).unwrap();
        let pdir = tmp.path().join("proj");
        std::fs::create_dir_all(&pdir).unwrap();
        std::fs::write(pdir.join(".ignisproject"), r#"{"format":"ignis-project","version":1,"name":"P","engine":"0.0.1"}"#).unwrap();
        let project = open_project(&pdir).unwrap();
        let out = tmp.path().join("out.txt");
        let mut cmd = editor_command(&inst, &project);
        cmd.env("IGNIS_TEST_OUT", &out);
        assert!(spawn(cmd).unwrap().wait().unwrap().success());
        let text = std::fs::read_to_string(&out).unwrap();
        assert!(text.starts_with("editor --project ") && text.trim_end().ends_with(".ignisproject"), "{text}");
        let mut cmd = play_command(&inst, &project);
        cmd.env("IGNIS_TEST_OUT", &out);
        assert!(spawn(cmd).unwrap().wait().unwrap().success());
        assert!(std::fs::read_to_string(&out).unwrap().starts_with("run --project "));
        assert!(build_script_command(&project).is_err(), "no script/ crate");
        assert!(spawn(Command::new(tmp.path().join("does-not-exist"))).is_err());
    }
}
