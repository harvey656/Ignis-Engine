//! `launcher.json`: the list of known projects and the launcher's settings. Written atomically (temp file, then rename).
use std::fs;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::paths::Dirs;
use crate::Result;

pub const DEFAULT_REPO: &str = "harvey656/ignis-engine";
/// Where launcher releases (tags `launcher-vX.Y.Z`) come from unless `launcher_repo` says otherwise. Engine and launcher releases may live in one repository or in two.
pub const DEFAULT_LAUNCHER_REPO: &str = DEFAULT_REPO;

#[derive(Serialize, Deserialize, Clone, Debug, Default, PartialEq, Eq)]
pub struct ProjectRef {
    /// The project's folder.
    pub dir: String,
    #[serde(default)] pub last_opened: u64,   // seconds since the epoch; 0 = never
}

#[derive(Serialize, Deserialize, Clone, Debug)]
pub struct Config {
    #[serde(default)] pub projects: Vec<ProjectRef>,
    /// Where new projects are created ("" = the default folder).
    #[serde(default)] pub projects_dir: String,
    /// The GitHub repository releases are read from.
    #[serde(default = "default_repo")] pub repo: String,
    /// Check for new engine versions when the launcher starts.
    #[serde(default = "yes")] pub check_on_start: bool,
    /// The engine version new projects are made with ("" = the newest installed).
    #[serde(default)] pub default_engine: String,
    /// The GitHub repository launcher updates are read from ("" = DEFAULT_LAUNCHER_REPO).
    #[serde(default)] pub launcher_repo: String,
    /// Check for a new launcher when the launcher starts.
    #[serde(default = "yes")] pub check_launcher: bool,
    /// Offer launcher pre-releases too.
    #[serde(default)] pub launcher_prereleases: bool,
    /// A launcher version the user chose not to be told about again.
    #[serde(default)] pub skipped_launcher: String,
}
fn default_repo() -> String { DEFAULT_REPO.to_string() }
fn yes() -> bool { true }
impl Default for Config {
    fn default() -> Self { Config { projects: Vec::new(), projects_dir: String::new(), repo: default_repo(), check_on_start: true, default_engine: String::new(), launcher_repo: String::new(), check_launcher: true, launcher_prereleases: false, skipped_launcher: String::new() } }
}

impl Config {
    /// Loads the file; a missing file is the defaults, a damaged one is an error (it is not overwritten behind the user's back).
    pub fn load(dirs: &Dirs) -> Result<Config> {
        match fs::read_to_string(dirs.config_file()) {
            Ok(t) => Ok(serde_json::from_str(&t)?),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Config::default()),
            Err(e) => Err(e.into()),
        }
    }
    pub fn save(&self, dirs: &Dirs) -> Result<()> {
        fs::create_dir_all(&dirs.root)?;
        let tmp = dirs.root.join("launcher.json.tmp");
        fs::write(&tmp, serde_json::to_string_pretty(self)?)?;
        fs::rename(&tmp, dirs.config_file())?;
        Ok(())
    }
    pub fn launcher_repo(&self) -> &str { if self.launcher_repo.trim().is_empty() { DEFAULT_LAUNCHER_REPO } else { self.launcher_repo.trim() } }
    pub fn projects_dir(&self, dirs: &Dirs) -> PathBuf { if self.projects_dir.is_empty() { dirs.default_projects_dir() } else { PathBuf::from(&self.projects_dir) } }
    /// Adds a project folder (no duplicates); returns false if it was already listed.
    pub fn add_project(&mut self, dir: &Path) -> bool {
        let s = dir.to_string_lossy().into_owned();
        if self.projects.iter().any(|p| p.dir == s) { return false; }
        self.projects.push(ProjectRef { dir: s, last_opened: 0 });
        true
    }
    /// Takes a project off the list; the folder and its files are not touched.
    pub fn remove_project(&mut self, dir: &Path) -> bool {
        let s = dir.to_string_lossy();
        let n = self.projects.len();
        self.projects.retain(|p| p.dir != s);
        self.projects.len() != n
    }
    pub fn touch(&mut self, dir: &Path) {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        if let Some(p) = self.projects.iter_mut().find(|p| Path::new(&p.dir) == dir) { p.last_opened = now; }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn roundtrip_and_defaults() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path());
        let mut c = Config::load(&dirs).unwrap();
        assert!(c.projects.is_empty() && c.repo == DEFAULT_REPO && c.check_on_start);
        assert!(c.add_project(Path::new("/p/a")) && !c.add_project(Path::new("/p/a")) && c.add_project(Path::new("/p/b")));
        c.touch(Path::new("/p/a"));
        c.save(&dirs).unwrap();
        let back = Config::load(&dirs).unwrap();
        assert_eq!(back.projects.len(), 2);
        assert!(back.projects[0].last_opened > 0 && back.projects[1].last_opened == 0);
        let mut back = back;
        assert!(back.remove_project(Path::new("/p/a")) && !back.remove_project(Path::new("/p/a")));
        assert_eq!(back.projects.len(), 1);
        // old / partial files get defaults; a damaged one is an error and is left alone
        fs::write(dirs.config_file(), "{}").unwrap();
        assert_eq!(Config::load(&dirs).unwrap().repo, DEFAULT_REPO);
        fs::write(dirs.config_file(), "not json").unwrap();
        assert!(Config::load(&dirs).is_err());
        assert_eq!(fs::read_to_string(dirs.config_file()).unwrap(), "not json");
    }
}
