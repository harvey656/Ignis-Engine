//! The launcher updating itself. The launcher is released apart from the engine: a tag `launcher-vX.Y.Z` carries `ignis-launcher-manifest.json` (the launcher's version
//! and, per platform, the installer file with its size and SHA-256) next to the installers, and engine releases (`vX.Y.Z`) never mention the launcher. Releases may live in
//! the engine's repository or in a repository of their own (`Config::launcher_repo`).
//!
//! The same rules as for engine archives: `https` only, size and checksum are verified before anything runs, file names are plain names. What an update does is
//! run the platform's own installer (the Inno Setup installer on Windows, `install.sh` of the tarball elsewhere) and let the launcher quit; the installer replaces the
//! launcher and starts it again. Nothing is code-signed, so a download is only as trustworthy as the GitHub account that publishes it.
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use serde::{Deserialize, Serialize};

use crate::github::{parse_releases, valid_repo};
use crate::http::{Http, Progress};
use crate::install::{extract_tar_gz, sha256_file};
use crate::paths::Dirs;
use crate::version::Version;
use crate::{err, Error, Result};

pub const TAG_PREFIX: &str = "launcher-v";
pub const MANIFEST_ASSET: &str = "ignis-launcher-manifest.json";

/// The running launcher's version.
pub fn current_version() -> Version { Version::parse(env!("CARGO_PKG_VERSION")).expect("the launcher's own version is x.y.z") }

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct File {
    pub platform: String,
    /// "installer" (Windows: an Inno Setup .exe) or "tarball" (Linux: a .tar.gz with install.sh).
    pub kind: String,
    pub file: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct LauncherManifest {
    pub format: String,
    pub version: u32,
    pub launcher: String,
    #[serde(default)] pub date: String,
    #[serde(default)] pub notes: String,
    pub files: Vec<File>,
}

impl LauncherManifest {
    pub fn launcher_version(&self) -> Option<Version> { Version::parse(&self.launcher) }
    pub fn file_for(&self, platform: &str) -> Option<&File> { self.files.iter().find(|f| f.platform == platform) }
}

pub fn parse_manifest(text: &str) -> Result<LauncherManifest> {
    let m: LauncherManifest = serde_json::from_str(text)?;
    if m.format != "ignis-launcher-manifest" { return err("not an Ignis launcher manifest"); }
    if m.version != 1 { return err(format!("unsupported launcher manifest version {} (update the launcher by hand)", m.version)); }
    if m.launcher_version().is_none() { return err(format!("bad launcher version '{}'", m.launcher)); }
    for f in &m.files {
        if f.file.is_empty() || f.file.contains(['/', '\\', ':']) || f.file.contains("..") { return err(format!("bad file name '{}'", f.file)); }
        if f.sha256.len() != 64 || !f.sha256.bytes().all(|b| b.is_ascii_hexdigit()) { return err(format!("bad SHA-256 for {}", f.file)); }
        if f.size == 0 { return err(format!("{} has no size", f.file)); }
        if f.kind != "installer" && f.kind != "tarball" { return err(format!("unknown file kind '{}'", f.kind)); }
    }
    Ok(m)
}

/// A launcher version that can be installed.
#[derive(Clone, Debug)]
pub struct Update { pub version: Version, pub notes: String, pub date: String, pub file: File, pub url: String, pub prerelease: bool }

/// The newest launcher release above `current` that has a file for `platform` (pre-releases only when asked for). Releases that cannot be used (no manifest, the manifest
/// disagrees with the tag) are skipped and listed in the second result; an older usable one is offered instead.
pub fn find(http: &dyn Http, repo: &str, platform: &str, current: Version, prereleases: bool) -> Result<(Option<Update>, Vec<String>)> {
    if !valid_repo(repo) { return err(format!("'{repo}' is not a GitHub repository (owner/name)")); }
    let releases = parse_releases(&http.get_text(&format!("https://api.github.com/repos/{repo}/releases?per_page=50"))?)?;
    let mut candidates: Vec<_> = releases.iter()
        .filter(|r| !r.draft && (prereleases || !r.prerelease))
        .filter_map(|r| r.tag_name.strip_prefix(TAG_PREFIX).and_then(Version::parse).map(|v| (v, r)))
        .filter(|(v, _)| *v > current)
        .collect();
    candidates.sort_by_key(|c| std::cmp::Reverse(c.0));
    let mut skipped = Vec::new();
    for (tag, r) in candidates {
        let one = || -> Result<Option<Update>> {
            let Some(ma) = r.assets.iter().find(|a| a.name == MANIFEST_ASSET) else { return err(format!("no {MANIFEST_ASSET}")) };
            let m = parse_manifest(&http.get_text(&ma.browser_download_url)?)?;
            if m.launcher_version() != Some(tag) { return err(format!("manifest says {} but the tag is {}", m.launcher, r.tag_name)); }
            let Some(file) = m.file_for(platform) else { return Ok(None) };
            let Some(asset) = r.assets.iter().find(|a| a.name == file.file) else { return err(format!("the release has no asset {}", file.file)) };
            Ok(Some(Update { version: tag, notes: if m.notes.is_empty() { r.body.clone().unwrap_or_default() } else { m.notes.clone() }, date: m.date.clone(),
                             file: file.clone(), url: asset.browser_download_url.clone(), prerelease: r.prerelease }))
        };
        match one() { Ok(Some(u)) => return Ok((Some(u), skipped)), Ok(None) => {}, Err(e) => skipped.push(format!("{}: {}", r.tag_name, e)) }
    }
    Ok((None, skipped))
}

fn work_dir(dirs: &Dirs) -> PathBuf { dirs.downloads().join("launcher") }

/// Downloads the installer into `downloads/launcher/` and checks its size and SHA-256 against the manifest; a download that does not match is deleted.
pub fn download(http: &dyn Http, dirs: &Dirs, u: &Update, progress: Progress) -> Result<PathBuf> {
    let name = Path::new(&u.file.file).file_name().ok_or_else(|| Error("bad file name".into()))?;
    let dest = work_dir(dirs).join(name);
    http.download(&u.url, &dest, progress)?;
    let check = || -> Result<()> {
        let len = fs::metadata(&dest)?.len();
        if len != u.file.size { return err(format!("the download is {len} bytes, the release says {}", u.file.size)); }
        if !sha256_file(&dest)?.eq_ignore_ascii_case(&u.file.sha256) { return err("the download's SHA-256 does not match the release manifest; it was not installed"); }
        Ok(())
    };
    if let Err(e) = check() { let _ = fs::remove_file(&dest); return Err(e); }
    Ok(dest)
}

/// The command that installs a verified download and starts the new launcher afterwards. Windows: the Inno Setup installer, silently (it closes this launcher and starts
/// the new one itself). Elsewhere: `install.sh --run` from the unpacked tarball.
pub fn install_command(dirs: &Dirs, downloaded: &Path, u: &Update) -> Result<Command> {
    match u.file.kind.as_str() {
        "installer" => {
            if !cfg!(windows) { return err("this installer is for Windows"); }
            let mut c = Command::new(downloaded);
            c.args(["/SILENT", "/NORESTART", "/CLOSEAPPLICATIONS"]);
            Ok(c)
        }
        "tarball" => {
            if cfg!(windows) { return err("this update is for Linux"); }
            let unpack = work_dir(dirs).join(format!("unpacked-{}", u.version));
            let _ = fs::remove_dir_all(&unpack);
            fs::create_dir_all(&unpack)?;
            extract_tar_gz(downloaded, &unpack)?;
            let script = fs::read_dir(&unpack)?.flatten().map(|e| e.path().join("install.sh")).find(|p| p.is_file());
            let Some(script) = script else { let _ = fs::remove_dir_all(&unpack); return err("the tarball has no install.sh") };
            let mut c = Command::new("sh");
            c.arg(&script).arg("--run").current_dir(script.parent().unwrap_or(&unpack));
            if let Some(dir) = std::env::current_exe().ok().and_then(|exe| update_in_place(&exe)) { c.arg("--into").arg(dir); }
            Ok(c)
        }
        other => err(format!("unknown update kind '{other}'")),
    }
}

/// Where a Linux update goes: `install.sh` installs into `~/.local/opt/ignis-launcher` by default, which is right for a launcher installed there and for a
/// development build. A launcher run from another launcher folder (an unpacked release tarball: the binary with `icon.png` next to it) is updated where it is,
/// so the copy the user starts is the one that gets newer.
pub fn update_in_place(exe: &Path) -> Option<PathBuf> {
    let dir = exe.parent()?;
    if !dir.join("icon.png").is_file() { return None; }
    let default = std::env::var_os("HOME").map(|h| Path::new(&h).join(".local/opt/ignis-launcher"));
    let same = |a: &Path, b: &Path| a.canonicalize().ok().zip(b.canonicalize().ok()).is_some_and(|(a, b)| a == b);
    if default.as_deref().is_some_and(|d| same(dir, d)) { return None; }
    Some(dir.to_path_buf())
}

/// Starts the installer and returns at once: the caller quits so the installer can replace the launcher's files.
pub fn start_install(mut cmd: Command) -> Result<()> {
    cmd.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
    #[cfg(unix)]
    { use std::os::unix::process::CommandExt; cmd.process_group(0); }   // outlives this process and its terminal
    #[cfg(windows)]
    { use std::os::windows::process::CommandExt; cmd.creation_flags(0x0000_0008 | 0x0000_0200); }   // DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
    cmd.spawn().map(|_| ()).map_err(|e| Error(format!("cannot start the installer: {e}")))
}

/// Removes what earlier updates left in `downloads/launcher/` (call at start: a running installer has replaced us by then).
pub fn clean_downloads(dirs: &Dirs) { let _ = fs::remove_dir_all(work_dir(dirs)); }

#[cfg(test)]
mod tests {
    use super::*;
    use crate::http::fake::FakeHttp;
    #[cfg(unix)]
    use crate::install::testutil::make_tar_gz;
    use sha2::{Digest, Sha256};

    fn sum(b: &[u8]) -> String { Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect() }
    fn manifest(launcher: &str, platform: &str, kind: &str, file: &str, data: &[u8]) -> String {
        format!(r#"{{"format":"ignis-launcher-manifest","version":1,"launcher":"{launcher}","notes":"notes {launcher}","files":[{{"platform":"{platform}","kind":"{kind}","file":"{file}","size":{},"sha256":"{}"}}]}}"#, data.len(), sum(data))
    }
    fn release(tag: &str, pre: bool, manifest_url: &str, file: &str, file_url: &str) -> String {
        format!(r#"{{"tag_name":"{tag}","draft":false,"prerelease":{pre},"assets":[{{"name":"ignis-launcher-manifest.json","browser_download_url":"{manifest_url}"}},{{"name":"{file}","browser_download_url":"{file_url}"}}]}}"#)
    }
    const LIST: &str = "https://api.github.com/repos/o/r/releases?per_page=50";

    #[test]
    fn manifest_validation() {
        let good = manifest("0.2.0", "linux-x64", "tarball", "ignis-launcher-0.2.0-linux-x64.tar.gz", b"abc");
        assert!(parse_manifest(&good).is_ok());
        for bad in [good.replace("ignis-launcher-manifest", "x"), good.replace("\"version\":1", "\"version\":2"), good.replace("0.2.0\",\"notes", "latest\",\"notes"),
                    good.replace("tarball", "script"), good.replace("ignis-launcher-0.2.0-linux-x64.tar.gz", "../evil"), good.replace("\"size\":3", "\"size\":0"),
                    good.replace(&sum(b"abc"), "abcd"), "nope".to_string()] {
            assert!(parse_manifest(&bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn offers_the_newest_launcher_release_above_the_running_one() {
        let (a, b, c) = (b"one".as_slice(), b"two".as_slice(), b"three".as_slice());
        let mut h = FakeHttp::default();
        let list = format!("[{},{},{},{},{{\"tag_name\":\"v9.9.9\",\"draft\":false,\"prerelease\":false,\"assets\":[]}},{{\"tag_name\":\"launcher-vjunk\",\"draft\":false,\"prerelease\":false,\"assets\":[]}}]",
            release("launcher-v0.3.0", true, "https://x/m3", "l3.tar.gz", "https://x/f3"),
            release("launcher-v0.2.0", false, "https://x/m2", "l2.tar.gz", "https://x/f2"),
            release("launcher-v0.1.0", false, "https://x/m1", "l1.tar.gz", "https://x/f1"),
            release("launcher-v0.0.9", false, "https://x/m0", "l0.tar.gz", "https://x/f0"));
        h.files.insert(LIST.into(), list.into_bytes());
        h.files.insert("https://x/m3".into(), manifest("0.3.0", "linux-x64", "tarball", "l3.tar.gz", c).into_bytes());
        h.files.insert("https://x/m2".into(), manifest("0.2.0", "linux-x64", "tarball", "l2.tar.gz", b).into_bytes());
        h.files.insert("https://x/m1".into(), manifest("0.1.0", "linux-x64", "tarball", "l1.tar.gz", a).into_bytes());
        // running 0.1.0: the pre-release 0.3.0 is not offered unless asked for; engine tags and junk are ignored
        let (u, skipped) = find(&h, "o/r", "linux-x64", Version(0, 1, 0), false).unwrap();
        assert!(skipped.is_empty());
        let u = u.unwrap();
        assert_eq!((u.version, u.file.file.as_str(), u.url.as_str(), u.notes.as_str()), (Version(0, 2, 0), "l2.tar.gz", "https://x/f2", "notes 0.2.0"));
        assert_eq!(find(&h, "o/r", "linux-x64", Version(0, 1, 0), true).unwrap().0.unwrap().version, Version(0, 3, 0));
        // up to date: nothing; another platform: nothing
        assert!(find(&h, "o/r", "linux-x64", Version(0, 2, 0), false).unwrap().0.is_none());
        assert!(find(&h, "o/r", "windows-x64", Version(0, 1, 0), false).unwrap().0.is_none());
        assert!(find(&h, "not a repo", "linux-x64", Version(0, 1, 0), false).is_err());
    }

    #[test]
    fn a_broken_release_is_skipped_for_an_older_good_one() {
        let mut h = FakeHttp::default();
        let list = format!("[{},{}]", release("launcher-v0.3.0", false, "https://x/m3", "l3.tar.gz", "https://x/f3"), release("launcher-v0.2.0", false, "https://x/m2", "l2.tar.gz", "https://x/f2"));
        h.files.insert(LIST.into(), list.into_bytes());
        h.files.insert("https://x/m3".into(), manifest("0.2.9", "linux-x64", "tarball", "l3.tar.gz", b"x").into_bytes());   // disagrees with its tag
        h.files.insert("https://x/m2".into(), manifest("0.2.0", "linux-x64", "tarball", "l2.tar.gz", b"y").into_bytes());
        let (u, skipped) = find(&h, "o/r", "linux-x64", Version(0, 1, 0), false).unwrap();
        assert_eq!(u.unwrap().version, Version(0, 2, 0));
        assert_eq!(skipped.len(), 1);
        assert!(skipped[0].starts_with("launcher-v0.3.0") && skipped[0].contains("tag"));
    }

    fn update_for(file: &str, data: &[u8], kind: &str) -> Update {
        Update { version: Version(0, 2, 0), notes: String::new(), date: String::new(), url: "https://x/f".into(), prerelease: false,
                 file: File { platform: "linux-x64".into(), kind: kind.into(), file: file.into(), size: data.len() as u64, sha256: sum(data) } }
    }

    #[test]
    fn downloads_are_verified() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path());
        let mut h = FakeHttp::default();
        h.files.insert("https://x/f".into(), b"payload".to_vec());
        let u = update_for("l.tar.gz", b"payload", "tarball");
        let path = download(&h, &dirs, &u, &mut |_, _| true).unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"payload");
        assert!(path.starts_with(tmp.path().join("downloads").join("launcher")));
        // wrong content or size: refused, and the file is gone
        let mut bad = u.clone(); bad.file.sha256 = "0".repeat(64);
        assert!(download(&h, &dirs, &bad, &mut |_, _| true).unwrap_err().0.contains("SHA-256"));
        assert!(!path.exists());
        let mut bad = u.clone(); bad.file.size += 1;
        assert!(download(&h, &dirs, &bad, &mut |_, _| true).unwrap_err().0.contains("bytes"));
        assert!(!path.exists());
        // cancelled
        assert!(download(&h, &dirs, &u, &mut |_, _| false).is_err());
        clean_downloads(&dirs);
        assert!(!tmp.path().join("downloads").join("launcher").exists());
    }

    #[cfg(unix)]
    #[test]
    fn the_tarball_is_unpacked_and_its_installer_run_with_run() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let out = tmp.path().join("out.txt");
        let script = format!("#!/bin/sh\necho \"$@\" > '{}'\npwd >> '{}'\n", out.display(), out.display());
        let tar = tmp.path().join("l.tar.gz");
        make_tar_gz(&tar, &[("ignis-launcher-0.2.0-linux-x64/install.sh".into(), script.into_bytes(), 0o755), ("ignis-launcher-0.2.0-linux-x64/ignis-launcher".into(), b"bin".to_vec(), 0o755)]);
        let data = fs::read(&tar).unwrap();
        let u = update_for("l.tar.gz", &data, "tarball");
        let mut cmd = install_command(&dirs, &tar, &u).unwrap();
        assert!(cmd.status().unwrap().success());
        let text = fs::read_to_string(&out).unwrap();
        assert!(text.starts_with("--run"), "{text}");
        assert!(text.contains("unpacked-0.2.0/ignis-launcher-0.2.0-linux-x64"), "{text}");
        // a tarball without install.sh, and kinds that do not fit this platform
        make_tar_gz(&tar, &[("x/ignis-launcher".into(), b"bin".to_vec(), 0o755)]);
        assert!(install_command(&dirs, &tar, &u).unwrap_err().0.contains("install.sh"));
        assert!(install_command(&dirs, &tar, &update_for("s.exe", b"x", "installer")).is_err());
        assert!(install_command(&dirs, &tar, &update_for("s", b"x", "script")).is_err());
    }

    #[cfg(unix)]
    #[test]
    fn updates_in_place_only_from_a_launcher_folder() {
        let tmp = tempfile::tempdir().unwrap();
        let dev = tmp.path().join("target/release");
        fs::create_dir_all(&dev).unwrap();
        fs::write(dev.join("ignis-launcher"), b"x").unwrap();
        assert_eq!(update_in_place(&dev.join("ignis-launcher")), None);   // a development build: the default install
        let unpacked = tmp.path().join("ignis-launcher-0.1.0-linux-x64");
        fs::create_dir_all(&unpacked).unwrap();
        fs::write(unpacked.join("ignis-launcher"), b"x").unwrap();
        fs::write(unpacked.join("icon.png"), b"x").unwrap();
        assert_eq!(update_in_place(&unpacked.join("ignis-launcher")), Some(unpacked.clone()));
    }

    /// The real install.sh: a default install (menu entry included), then an update of a copy kept elsewhere (`--into`), which leaves the menu entry alone.
    #[cfg(unix)]
    #[test]
    fn install_sh_installs_and_updates_in_place() {
        let tmp = tempfile::tempdir().unwrap();
        let home = tmp.path().join("home");
        let pkg = tmp.path().join("pkg");
        fs::create_dir_all(&pkg).unwrap();
        fs::write(pkg.join("install.sh"), include_str!("../../installer/linux/install.sh")).unwrap();
        fs::write(pkg.join("ignis-launcher.desktop"), include_str!("../../installer/linux/ignis-launcher.desktop")).unwrap();
        fs::write(pkg.join("ignis-launcher"), b"new binary").unwrap();
        fs::write(pkg.join("icon.png"), b"icon").unwrap();
        let run = |args: &[&str]| std::process::Command::new("sh").arg(pkg.join("install.sh")).args(args).env("HOME", &home).output().unwrap();
        let out = run(&[]);
        assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
        let prefix = home.join(".local/opt/ignis-launcher");
        assert_eq!(fs::read(prefix.join("ignis-launcher")).unwrap(), b"new binary");
        use std::os::unix::fs::PermissionsExt;
        assert!(fs::metadata(prefix.join("ignis-launcher")).unwrap().permissions().mode() & 0o100 != 0);
        let desktop = home.join(".local/share/applications/ignis-launcher.desktop");
        let entry = fs::read_to_string(&desktop).unwrap();
        assert!(entry.contains(prefix.to_str().unwrap()) && !entry.contains("@PREFIX@"), "{entry}");
        // an unpacked copy elsewhere is updated where it is; the menu keeps pointing at the default install
        let other = tmp.path().join("my launcher");
        fs::create_dir_all(&other).unwrap();
        fs::write(other.join("ignis-launcher"), b"old").unwrap();
        let out = run(&["--into", other.to_str().unwrap()]);
        assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
        assert_eq!(fs::read(other.join("ignis-launcher")).unwrap(), b"new binary");
        assert_eq!(fs::read_to_string(&desktop).unwrap(), entry);
        assert!(!other.join("ignis-launcher.new").exists());
        // bad arguments
        assert!(!run(&["--into"]).status.success());
        assert!(!run(&["--bogus"]).status.success());
    }
}
