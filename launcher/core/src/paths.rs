//! Where the launcher keeps things: one folder per user (`IGNIS_HOME` overrides it), with `versions/<x.y.z>/` (one folder per installed engine),
//! `downloads/` and `launcher.json` (the project list and settings).
use std::path::{Path, PathBuf};

use crate::version::Version;

#[derive(Clone, Debug)]
pub struct Dirs { pub root: PathBuf }

/// The archive platform string of this build, matching the release archives' names.
pub fn platform() -> &'static str {
    if cfg!(target_os = "windows") { "windows-x64" } else { "linux-x64" }
}
pub const EXE_SUFFIX: &str = if cfg!(windows) { ".exe" } else { "" };

impl Dirs {
    pub fn at(root: impl Into<PathBuf>) -> Dirs { Dirs { root: root.into() } }
    /// `$IGNIS_HOME`, else `%LOCALAPPDATA%\Ignis` (Windows), else `$XDG_DATA_HOME/ignis` or `~/.local/share/ignis`.
    pub fn standard() -> Dirs {
        if let Some(p) = std::env::var_os("IGNIS_HOME").filter(|p| !p.is_empty()) { return Dirs::at(p); }
        #[cfg(windows)]
        {
            if let Some(p) = std::env::var_os("LOCALAPPDATA") { return Dirs::at(PathBuf::from(p).join("Ignis")); }
        }
        if let Some(p) = std::env::var_os("XDG_DATA_HOME").filter(|p| !p.is_empty()) { return Dirs::at(PathBuf::from(p).join("ignis")); }
        let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from).unwrap_or_else(|| PathBuf::from("."));
        Dirs::at(home.join(".local").join("share").join("ignis"))
    }
    pub fn versions(&self) -> PathBuf { self.root.join("versions") }
    pub fn version_dir(&self, v: Version) -> PathBuf { self.versions().join(v.to_string()) }
    pub fn downloads(&self) -> PathBuf { self.root.join("downloads") }
    pub fn config_file(&self) -> PathBuf { self.root.join("launcher.json") }
    /// The default folder new projects are created in.
    pub fn default_projects_dir(&self) -> PathBuf {
        let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from);
        match home { Some(h) => h.join("IgnisProjects"), None => self.root.join("projects") }
    }
}

/// True if `inner` is `outer` or below it, comparing normalised paths without touching the file system for `..` handling beyond what `canonicalize` gives.
pub fn is_inside(outer: &Path, inner: &Path) -> bool {
    match (outer.canonicalize(), inner.canonicalize()) { (Ok(o), Ok(i)) => i.starts_with(o), _ => false }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn layout() {
        let d = Dirs::at("/x/ignis");
        assert_eq!(d.version_dir(Version(0, 0, 1)), PathBuf::from("/x/ignis/versions/0.0.1"));
        assert_eq!(d.config_file(), PathBuf::from("/x/ignis/launcher.json"));
        assert!(platform() == "linux-x64" || platform() == "windows-x64");
    }
}
