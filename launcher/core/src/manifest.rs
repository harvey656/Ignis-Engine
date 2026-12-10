//! `ignis-manifest.json`, published with each release: the archives of that engine version with their sizes and SHA-256 sums.
use serde::{Deserialize, Serialize};

use crate::version::Version;
use crate::{err, Result};

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct Archive { pub platform: String, pub file: String, pub size: u64, pub sha256: String }

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Manifest {
    pub format: String,
    pub version: u32,
    pub engine: String,
    #[serde(default)] pub date: String,
    #[serde(default)] pub notes: String,
    pub archives: Vec<Archive>,
}

impl Manifest {
    pub fn engine_version(&self) -> Option<Version> { Version::parse(&self.engine) }
    pub fn archive_for(&self, platform: &str) -> Option<&Archive> { self.archives.iter().find(|a| a.platform == platform) }
}

/// Parses and validates a manifest; every archive must have a plain file name and a 64-digit hex checksum.
pub fn parse_manifest(text: &str) -> Result<Manifest> {
    let m: Manifest = serde_json::from_str(text)?;
    if m.format != "ignis-manifest" { return err("not an Ignis release manifest"); }
    if m.version != 1 { return err(format!("unsupported manifest version {} (this launcher reads version 1; update the launcher)", m.version)); }
    if m.engine_version().is_none() { return err(format!("bad engine version '{}'", m.engine)); }
    for a in &m.archives {
        if a.file.is_empty() || a.file.contains(['/', '\\', ':']) || a.file.contains("..") { return err(format!("bad archive file name '{}'", a.file)); }
        if a.sha256.len() != 64 || !a.sha256.bytes().all(|b| b.is_ascii_hexdigit()) { return err(format!("bad SHA-256 for {}", a.file)); }
        if a.size == 0 { return err(format!("{} has no size", a.file)); }
    }
    Ok(m)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn sample(extra: &str) -> String {
        format!(r#"{{"format":"ignis-manifest","version":1,"engine":"0.0.1","date":"2026-01-01T00:00:00Z","notes":"first",
          "archives":[{{"platform":"linux-x64","file":"ignis-0.0.1-linux-x64.tar.gz","size":10,"sha256":"{}"}}{extra}]}}"#, "ab".repeat(32))
    }
    #[test]
    fn parses() {
        let m = parse_manifest(&sample("")).unwrap();
        assert_eq!(m.engine_version(), Some(Version(0, 0, 1)));
        assert_eq!(m.archive_for("linux-x64").unwrap().size, 10);
        assert!(m.archive_for("windows-x64").is_none());
    }
    #[test]
    fn rejects() {
        assert!(parse_manifest("nope").is_err());
        assert!(parse_manifest(&sample("").replace("ignis-manifest", "x")).is_err());
        assert!(parse_manifest(&sample("").replace("\"version\":1", "\"version\":2")).is_err());
        assert!(parse_manifest(&sample("").replace("\"0.0.1\"", "\"latest\"")).is_err());
        assert!(parse_manifest(&sample("").replace(&"ab".repeat(32), "abcd")).is_err());
        assert!(parse_manifest(&sample("").replace("ignis-0.0.1-linux-x64.tar.gz", "../evil.tar.gz")).is_err());
        assert!(parse_manifest(&sample("").replace("\"size\":10", "\"size\":0")).is_err());
    }
}
