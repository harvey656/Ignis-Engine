//! Finding engine versions on GitHub Releases: the release list, each release's `ignis-manifest.json`, and the download URL of the archive for this platform.
use serde::Deserialize;

use crate::http::Http;
use crate::manifest::{parse_manifest, Archive};
use crate::version::Version;
use crate::{err, Result};

pub const MANIFEST_ASSET: &str = "ignis-manifest.json";

#[derive(Deserialize, Debug, Clone)]
pub struct Asset { pub name: String, pub browser_download_url: String }
#[derive(Deserialize, Debug, Clone)]
pub struct Release {
    pub tag_name: String,
    #[serde(default)] pub draft: bool,
    #[serde(default)] pub prerelease: bool,
    #[serde(default)] pub body: Option<String>,
    #[serde(default)] pub assets: Vec<Asset>,
}

/// A downloadable engine version.
#[derive(Clone, Debug)]
pub struct Available { pub version: Version, pub notes: String, pub date: String, pub archive: Archive, pub url: String, pub prerelease: bool }

/// `owner/name` with the usual characters only (it ends up in a URL).
pub fn valid_repo(repo: &str) -> bool {
    let mut it = repo.split('/');
    let ok = |s: Option<&str>| s.is_some_and(|s| !s.is_empty() && s.len() <= 100 && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_' || b == b'.'));
    ok(it.next()) && ok(it.next()) && it.next().is_none()
}

pub fn parse_releases(text: &str) -> Result<Vec<Release>> { Ok(serde_json::from_str(text)?) }

/// Lists the versions published in `repo` that have an archive for `platform`. Releases that fail (no manifest, bad checksum fields, tag and manifest disagree)
/// are skipped and reported in the second result so the UI can say why a version is missing. Newest first.
pub fn available(http: &dyn Http, repo: &str, platform: &str) -> Result<(Vec<Available>, Vec<String>)> {
    if !valid_repo(repo) { return err(format!("'{repo}' is not a GitHub repository (owner/name)")); }
    let releases = parse_releases(&http.get_text(&format!("https://api.github.com/repos/{repo}/releases?per_page=50"))?)?;
    let (mut out, mut skipped) = (Vec::new(), Vec::new());
    for r in releases.iter().filter(|r| !r.draft) {
        let Some(tag) = Version::parse(&r.tag_name) else { continue };   // not an engine release
        let one = || -> Result<Option<Available>> {
            let Some(ma) = r.assets.iter().find(|a| a.name == MANIFEST_ASSET) else { return err("no ignis-manifest.json") };
            let m = parse_manifest(&http.get_text(&ma.browser_download_url)?)?;
            if m.engine_version() != Some(tag) { return err(format!("manifest says {} but the tag is {}", m.engine, r.tag_name)); }
            let Some(arch) = m.archive_for(platform) else { return Ok(None) };   // a release without this platform is simply not offered here
            let Some(asset) = r.assets.iter().find(|a| a.name == arch.file) else { return err(format!("the release has no asset {}", arch.file)) };
            Ok(Some(Available { version: tag, notes: if m.notes.is_empty() { r.body.clone().unwrap_or_default() } else { m.notes.clone() }, date: m.date.clone(),
                                archive: arch.clone(), url: asset.browser_download_url.clone(), prerelease: r.prerelease }))
        };
        match one() { Ok(Some(a)) => out.push(a), Ok(None) => {}, Err(e) => skipped.push(format!("{}: {}", r.tag_name, e)) }
    }
    out.sort_by_key(|a| std::cmp::Reverse(a.version));
    Ok((out, skipped))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::http::fake::FakeHttp;

    fn manifest(engine: &str, platform: &str, file: &str) -> String {
        format!(r#"{{"format":"ignis-manifest","version":1,"engine":"{engine}","notes":"notes {engine}","archives":[{{"platform":"{platform}","file":"{file}","size":5,"sha256":"{}"}}]}}"#, "cd".repeat(32))
    }
    fn setup() -> FakeHttp {
        let mut h = FakeHttp::default();
        let list = r#"[
          {"tag_name":"v0.0.2","draft":false,"prerelease":false,"body":"b2","assets":[{"name":"ignis-manifest.json","browser_download_url":"https://x/m2"},{"name":"ignis-0.0.2-linux-x64.tar.gz","browser_download_url":"https://x/a2"}]},
          {"tag_name":"v0.0.1","draft":false,"prerelease":false,"assets":[{"name":"ignis-manifest.json","browser_download_url":"https://x/m1"},{"name":"ignis-0.0.1-linux-x64.tar.gz","browser_download_url":"https://x/a1"}]},
          {"tag_name":"v0.0.3","draft":true,"assets":[]},
          {"tag_name":"launcher-1","draft":false,"assets":[]},
          {"tag_name":"v0.0.4","draft":false,"assets":[]},
          {"tag_name":"v0.0.5","draft":false,"assets":[{"name":"ignis-manifest.json","browser_download_url":"https://x/m5"}]},
          {"tag_name":"v0.0.6","draft":false,"assets":[{"name":"ignis-manifest.json","browser_download_url":"https://x/m6"}]}
        ]"#;
        h.files.insert("https://api.github.com/repos/o/r/releases?per_page=50".into(), list.as_bytes().to_vec());
        h.files.insert("https://x/m2".into(), manifest("0.0.2", "linux-x64", "ignis-0.0.2-linux-x64.tar.gz").into_bytes());
        h.files.insert("https://x/m1".into(), manifest("0.0.1", "linux-x64", "ignis-0.0.1-linux-x64.tar.gz").into_bytes());
        h.files.insert("https://x/m5".into(), manifest("0.0.9", "linux-x64", "ignis-0.0.9-linux-x64.tar.gz").into_bytes());     // disagrees with its tag
        h.files.insert("https://x/m6".into(), manifest("0.0.6", "windows-x64", "ignis-0.0.6-windows-x64.zip").into_bytes());    // no linux archive
        h
    }
    #[test]
    fn lists_newest_first_and_skips_bad_releases() {
        let h = setup();
        let (list, skipped) = available(&h, "o/r", "linux-x64").unwrap();
        assert_eq!(list.iter().map(|a| a.version.to_string()).collect::<Vec<_>>(), ["0.0.2", "0.0.1"]);
        assert_eq!(list[0].url, "https://x/a2");
        assert_eq!(list[0].notes, "notes 0.0.2");
        assert_eq!(skipped.len(), 2, "{skipped:?}");   // v0.0.4 (no manifest) and v0.0.5 (mismatch); v0.0.6 just lacks the platform
        assert!(skipped.iter().any(|s| s.starts_with("v0.0.4")) && skipped.iter().any(|s| s.starts_with("v0.0.5")));
        let (win, _) = available(&h, "o/r", "windows-x64").unwrap();
        assert_eq!(win.len(), 0, "windows archive of 0.0.6 has no matching asset -> skipped, not offered");
    }
    #[test]
    fn repo_names() {
        assert!(valid_repo("harvey656/ignis-engine") && valid_repo("a/b.c_d"));
        for bad in ["", "a", "a/b/c", "a b/c", "a/../b", "/b", "a/", "a/b?x=1"] { assert!(!valid_repo(bad), "{bad}"); }
        assert!(available(&FakeHttp::default(), "no spaces/here", "linux-x64").is_err());
    }
}
