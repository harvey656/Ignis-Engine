//! Engine installs: one folder per version under `versions/`, made by verifying and unpacking a release archive.
use std::fs;
use std::io::{Read, Write};
use std::path::{Component, Path, PathBuf};

use serde::Deserialize;
use sha2::{Digest, Sha256};

use crate::github::Available;
use crate::http::{Http, Progress};
use crate::manifest::Archive;
use crate::paths::{platform, Dirs, EXE_SUFFIX};
use crate::version::Version;
use crate::{err, Error, Result};

/// `ignis-install.json` at the root of every engine folder.
#[derive(Deserialize, Clone, Debug)]
pub struct InstallInfo {
    pub format: String, pub version: u32, pub engine: String, pub platform: String,
    pub editor: String, pub runner: String, pub rust_bindings: String, pub sample_projects: String,
}

#[derive(Clone, Debug)]
pub struct Installed { pub version: Version, pub dir: PathBuf, pub info: InstallInfo }

impl Installed {
    pub fn editor(&self) -> PathBuf { self.dir.join(&self.info.editor) }
    pub fn runner(&self) -> PathBuf { self.dir.join(&self.info.runner) }
    pub fn rust_bindings(&self) -> PathBuf { self.dir.join(&self.info.rust_bindings) }
    pub fn samples_dir(&self) -> PathBuf { self.dir.join(&self.info.sample_projects) }
}

fn read_info(dir: &Path) -> Result<InstallInfo> {
    let text = fs::read_to_string(dir.join("ignis-install.json")).map_err(|e| Error(format!("not an Ignis install ({e})")))?;
    let info: InstallInfo = serde_json::from_str(&text)?;
    if info.format != "ignis-install" || info.version != 1 { return err("unsupported ignis-install.json"); }
    // the entries are relative paths inside the install
    for p in [&info.editor, &info.runner, &info.rust_bindings, &info.sample_projects] {
        if Path::new(p).components().any(|c| !matches!(c, Component::Normal(_))) { return err(format!("bad path '{p}' in ignis-install.json")); }
    }
    Ok(info)
}

/// The installed versions, newest first. Folders that are not valid installs (a half-finished download, a stray directory) are ignored.
pub fn list_installed(dirs: &Dirs) -> Vec<Installed> {
    let mut out = Vec::new();
    let Ok(rd) = fs::read_dir(dirs.versions()) else { return out };
    for e in rd.flatten() {
        let Some(v) = e.file_name().to_str().and_then(Version::parse) else { continue };
        if let Ok(info) = read_info(&e.path()) {
            if Version::parse(&info.engine) == Some(v) { out.push(Installed { version: v, dir: e.path(), info }); }
        }
    }
    out.sort_by_key(|a| std::cmp::Reverse(a.version));
    out
}
pub fn find_installed(dirs: &Dirs, v: Version) -> Option<Installed> { list_installed(dirs).into_iter().find(|i| i.version == v) }

pub fn sha256_file(path: &Path) -> Result<String> {
    let mut f = fs::File::open(path)?;
    let (mut h, mut buf) = (Sha256::new(), vec![0u8; 1 << 20]);
    loop { let n = f.read(&mut buf)?; if n == 0 { break; } h.update(&buf[..n]); }
    Ok(h.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

const MAX_TOTAL: u64 = 4 << 30;
const MAX_ENTRIES: usize = 100_000;

/// A path from an archive, accepted only if it is relative and stays inside the destination.
fn safe_entry_path(p: &Path) -> Option<PathBuf> {
    let mut out = PathBuf::new();
    for c in p.components() {
        match c { Component::Normal(n) => out.push(n), Component::CurDir => {}, _ => return None }
    }
    if out.as_os_str().is_empty() { None } else { Some(out) }
}

pub(crate) fn extract_tar_gz(archive: &Path, dest: &Path) -> Result<()> {
    let gz = flate2::read::GzDecoder::new(fs::File::open(archive)?);
    let mut tar = tar::Archive::new(gz);
    let (mut total, mut count) = (0u64, 0usize);
    for entry in tar.entries()? {
        let mut entry = entry?;
        count += 1;
        if count > MAX_ENTRIES { return err("the archive has too many entries"); }
        let t = entry.header().entry_type();
        if t.is_symlink() || t.is_hard_link() { return err("the archive contains a link, which is not allowed"); }
        let Some(rel) = safe_entry_path(&entry.path()?) else { return err(format!("unsafe path in the archive: {}", entry.path()?.display())) };
        let target = dest.join(&rel);
        if t.is_dir() { fs::create_dir_all(&target)?; continue; }
        if !t.is_file() { continue; }
        total += entry.size();
        if total > MAX_TOTAL { return err("the archive is too large when unpacked"); }
        if let Some(p) = target.parent() { fs::create_dir_all(p)?; }
        let mode = entry.header().mode().unwrap_or(0o644);
        let mut out = fs::File::create(&target)?;
        std::io::copy(&mut entry, &mut out)?;
        out.flush()?;
        drop(out);
        #[cfg(unix)]
        { use std::os::unix::fs::PermissionsExt; fs::set_permissions(&target, fs::Permissions::from_mode(mode & 0o755 | 0o600))?; }
        #[cfg(not(unix))]
        { let _ = mode; }
    }
    Ok(())
}

fn extract_zip(archive: &Path, dest: &Path) -> Result<()> {
    let mut zip = zip::ZipArchive::new(fs::File::open(archive)?).map_err(|e| Error(format!("not a valid zip: {e}")))?;
    if zip.len() > MAX_ENTRIES { return err("the archive has too many entries"); }
    let mut total = 0u64;
    for i in 0..zip.len() {
        let mut f = zip.by_index(i).map_err(|e| Error(format!("bad zip entry: {e}")))?;
        let Some(rel) = f.enclosed_name().and_then(|p| safe_entry_path(&p)) else { return err(format!("unsafe path in the archive: {}", f.name())) };
        if f.is_symlink() { return err("the archive contains a link, which is not allowed"); }
        let target = dest.join(&rel);
        if f.is_dir() { fs::create_dir_all(&target)?; continue; }
        total += f.size();
        if total > MAX_TOTAL { return err("the archive is too large when unpacked"); }
        if let Some(p) = target.parent() { fs::create_dir_all(p)?; }
        let mut out = fs::File::create(&target)?;
        std::io::copy(&mut f, &mut out)?;
        drop(out);
        #[cfg(unix)]
        if let Some(mode) = f.unix_mode() { use std::os::unix::fs::PermissionsExt; fs::set_permissions(&target, fs::Permissions::from_mode(mode & 0o755 | 0o600))?; }
    }
    Ok(())
}

/// Unpacks `archive` (checked against `expect` when given: size and SHA-256) into `versions/<version>`. The files are unpacked next to it first and moved into place
/// only once the folder is a valid install of that version for this platform, so a failure leaves nothing behind.
pub fn install_archive(dirs: &Dirs, archive: &Path, expect: Option<&Archive>, version: Version) -> Result<Installed> {
    let final_dir = dirs.version_dir(version);
    if final_dir.exists() { return err(format!("Ignis {version} is already installed")); }
    if let Some(a) = expect {
        let len = fs::metadata(archive)?.len();
        if len != a.size { return err(format!("the download is {len} bytes, the release says {}", a.size)); }
        let sum = sha256_file(archive)?;
        if !sum.eq_ignore_ascii_case(&a.sha256) { return err("the download's SHA-256 does not match the release manifest; it was not installed"); }
    }
    fs::create_dir_all(dirs.versions())?;
    let tmp = dirs.versions().join(format!(".installing-{version}-{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp)?;
    let result = (|| -> Result<()> {
        let name = archive.file_name().and_then(|n| n.to_str()).unwrap_or("");
        if name.ends_with(".tar.gz") || name.ends_with(".tgz") { extract_tar_gz(archive, &tmp)? }
        else if name.ends_with(".zip") { extract_zip(archive, &tmp)? }
        else { return err("unknown archive type (expected .tar.gz or .zip)"); }
        let info = read_info(&tmp)?;
        if Version::parse(&info.engine) != Some(version) { return err(format!("the archive holds Ignis {}, not {version}", info.engine)); }
        if info.platform != platform() { return err(format!("the archive is for {}, this is {}", info.platform, platform())); }
        for exe in [&info.editor, &info.runner] { if !tmp.join(exe).is_file() { return err(format!("the archive has no {exe}")); } }
        if !tmp.join(&info.rust_bindings).join("Cargo.toml").is_file() { return err("the archive has no Rust bindings"); }
        Ok(())
    })();
    match result {
        Ok(()) => { fs::rename(&tmp, &final_dir).map_err(|e| { let _ = fs::remove_dir_all(&tmp); Error(format!("cannot move the install into place: {e}")) })?; }
        Err(e) => { let _ = fs::remove_dir_all(&tmp); return Err(e); }
    }
    find_installed(dirs, version).ok_or_else(|| Error("the install is not valid".into()))
}

/// Downloads the release archive into `downloads/`, installs it and deletes the download.
pub fn download_and_install(http: &dyn Http, dirs: &Dirs, a: &Available, progress: Progress) -> Result<Installed> {
    if find_installed(dirs, a.version).is_some() { return err(format!("Ignis {} is already installed", a.version)); }
    let file = Path::new(&a.archive.file).file_name().ok_or_else(|| Error("bad archive name".into()))?;
    let dest = dirs.downloads().join(file);
    http.download(&a.url, &dest, progress)?;
    let r = install_archive(dirs, &dest, Some(&a.archive), a.version);
    let _ = fs::remove_file(&dest);
    r
}

/// Removes an installed version (only a folder directly under `versions/` whose name is a version).
pub fn uninstall(dirs: &Dirs, v: Version) -> Result<()> {
    let dir = dirs.version_dir(v);
    if !dir.is_dir() { return err(format!("Ignis {v} is not installed")); }
    fs::remove_dir_all(&dir)?;
    Ok(())
}

#[allow(dead_code)]
pub(crate) fn exe_name(base: &str) -> String { format!("{base}{EXE_SUFFIX}") }

#[cfg(test)]
pub(crate) mod testutil {
    //! Builds a miniature engine archive for tests.
    use super::*;
    pub fn info_json(version: &str, plat: &str) -> String {
        format!(r#"{{"format":"ignis-install","version":1,"engine":"{version}","platform":"{plat}","editor":"ignis_editor{s}","runner":"ignis_run{s}","rust_bindings":"bindings/ignis-rs","sample_projects":"projects/samples"}}"#, s = EXE_SUFFIX)
    }
    /// (path, contents, mode) entries of a valid mini engine.
    pub fn engine_files(version: &str, plat: &str) -> Vec<(String, Vec<u8>, u32)> {
        vec![
            ("ignis-install.json".into(), info_json(version, plat).into_bytes(), 0o644),
            (format!("ignis_editor{EXE_SUFFIX}"), b"#!/bin/sh\necho editor \"$@\" > \"$IGNIS_TEST_OUT\"\n".to_vec(), 0o755),
            (format!("ignis_run{EXE_SUFFIX}"), b"#!/bin/sh\necho run \"$@\" > \"$IGNIS_TEST_OUT\"\n".to_vec(), 0o755),
            ("bindings/ignis-rs/Cargo.toml".into(), b"[package]\nname=\"ignis-rs\"\n".to_vec(), 0o644),
        ]
    }
    pub fn make_tar_gz(path: &Path, files: &[(String, Vec<u8>, u32)]) {
        let gz = flate2::write::GzEncoder::new(fs::File::create(path).unwrap(), flate2::Compression::fast());
        let mut tar = tar::Builder::new(gz);
        for (name, data, mode) in files {
            let mut h = tar::Header::new_gnu();
            h.set_size(data.len() as u64);
            h.set_mode(*mode);
            h.set_cksum();
            tar.append_data(&mut h, name, data.as_slice()).unwrap();
        }
        tar.into_inner().unwrap().finish().unwrap();
    }
    pub fn make_zip(path: &Path, files: &[(String, Vec<u8>, u32)]) {
        let mut z = zip::ZipWriter::new(fs::File::create(path).unwrap());
        for (name, data, mode) in files {
            z.start_file(name, zip::write::SimpleFileOptions::default().unix_permissions(*mode)).unwrap();
            z.write_all(data).unwrap();
        }
        z.finish().unwrap();
    }
    pub fn archive_entry(path: &Path, file: &str) -> Archive {
        Archive { platform: platform().into(), file: file.into(), size: fs::metadata(path).unwrap().len(), sha256: sha256_file(path).unwrap() }
    }
}

#[cfg(test)]
mod tests {
    use super::testutil::*;
    use super::*;
    use crate::http::fake::FakeHttp;

    #[test]
    fn installs_verifies_lists_and_uninstalls() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let ar = tmp.path().join("ignis-0.0.1-linux-x64.tar.gz");
        make_tar_gz(&ar, &engine_files("0.0.1", platform()));
        let entry = archive_entry(&ar, "ignis-0.0.1-linux-x64.tar.gz");
        assert!(list_installed(&dirs).is_empty());
        // a wrong checksum or size is refused and leaves nothing
        let mut bad = entry.clone(); bad.sha256 = "0".repeat(64);
        assert!(install_archive(&dirs, &ar, Some(&bad), Version(0, 0, 1)).unwrap_err().0.contains("SHA-256"));
        let mut bad = entry.clone(); bad.size += 1;
        assert!(install_archive(&dirs, &ar, Some(&bad), Version(0, 0, 1)).is_err());
        assert!(list_installed(&dirs).is_empty() && !dirs.version_dir(Version(0, 0, 1)).exists());
        // a good one installs
        let inst = install_archive(&dirs, &ar, Some(&entry), Version(0, 0, 1)).unwrap();
        assert_eq!(inst.version, Version(0, 0, 1));
        assert!(inst.editor().is_file() && inst.runner().is_file() && inst.rust_bindings().join("Cargo.toml").is_file());
        #[cfg(unix)]
        { use std::os::unix::fs::PermissionsExt; assert!(fs::metadata(inst.editor()).unwrap().permissions().mode() & 0o100 != 0, "executables keep their execute bit"); }
        assert_eq!(list_installed(&dirs).len(), 1);
        assert!(install_archive(&dirs, &ar, Some(&entry), Version(0, 0, 1)).unwrap_err().0.contains("already"));
        // no temp folders left behind
        assert!(fs::read_dir(dirs.versions()).unwrap().flatten().all(|e| !e.file_name().to_string_lossy().starts_with('.')));
        uninstall(&dirs, Version(0, 0, 1)).unwrap();
        assert!(list_installed(&dirs).is_empty());
        assert!(uninstall(&dirs, Version(0, 0, 1)).is_err());
    }

    #[test]
    fn rejects_wrong_content() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let ar = tmp.path().join("a.tar.gz");
        make_tar_gz(&ar, &engine_files("0.0.2", platform()));
        assert!(install_archive(&dirs, &ar, None, Version(0, 0, 1)).unwrap_err().0.contains("holds Ignis 0.0.2"));
        make_tar_gz(&ar, &engine_files("0.0.1", "windows-x64"));
        if platform() != "windows-x64" { assert!(install_archive(&dirs, &ar, None, Version(0, 0, 1)).unwrap_err().0.contains("is for")); }
        let mut files = engine_files("0.0.1", platform());
        files.retain(|f| !f.0.starts_with("ignis_run"));
        make_tar_gz(&ar, &files);
        assert!(install_archive(&dirs, &ar, None, Version(0, 0, 1)).is_err());
        let junk = tmp.path().join("x.rar");
        fs::write(&junk, b"x").unwrap();
        assert!(install_archive(&dirs, &junk, None, Version(0, 0, 1)).is_err());
        assert!(list_installed(&dirs).is_empty());
    }

    #[test]
    fn refuses_hostile_archives() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        for bad in ["../escape.txt", "/abs/escape.txt", "a/../../escape.txt"] {
            // build the tar by hand: tar::Builder refuses '..' in append_data, so write the header bytes directly
            let ar = tmp.path().join("evil.tar.gz");
            let gz = flate2::write::GzEncoder::new(fs::File::create(&ar).unwrap(), flate2::Compression::fast());
            let mut tar = tar::Builder::new(gz);
            let mut h = tar::Header::new_gnu();
            let data = b"x";
            h.set_size(1); h.set_mode(0o644);
            { let name = bad.as_bytes(); let raw = h.as_old_mut(); raw.name[..name.len()].copy_from_slice(name); }
            h.set_cksum();
            tar.append(&h, &data[..]).unwrap();
            tar.into_inner().unwrap().finish().unwrap();
            let r = install_archive(&dirs, &ar, None, Version(0, 0, 1));
            assert!(r.is_err(), "{bad} must be refused");
            assert!(!tmp.path().join("escape.txt").exists() && !tmp.path().join("home/escape.txt").exists());
        }
        // a symlink entry
        let ar = tmp.path().join("link.tar.gz");
        let gz = flate2::write::GzEncoder::new(fs::File::create(&ar).unwrap(), flate2::Compression::fast());
        let mut tar = tar::Builder::new(gz);
        let mut h = tar::Header::new_gnu();
        h.set_entry_type(tar::EntryType::Symlink); h.set_size(0);
        tar.append_link(&mut h, "link", "/etc/passwd").unwrap();
        tar.into_inner().unwrap().finish().unwrap();
        assert!(install_archive(&dirs, &ar, None, Version(0, 0, 1)).unwrap_err().0.contains("link"));
        assert!(list_installed(&dirs).is_empty());
    }

    #[test]
    fn zip_archives_work_too() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let ar = tmp.path().join("ignis-0.0.1-x.zip");
        make_zip(&ar, &engine_files("0.0.1", platform()));
        let inst = install_archive(&dirs, &ar, Some(&archive_entry(&ar, "ignis-0.0.1-x.zip")), Version(0, 0, 1)).unwrap();
        assert!(inst.runner().is_file());
    }

    #[test]
    fn download_and_install_end_to_end() {
        let tmp = tempfile::tempdir().unwrap();
        let dirs = Dirs::at(tmp.path().join("home"));
        let ar = tmp.path().join("ignis-0.0.3-linux-x64.tar.gz");
        make_tar_gz(&ar, &engine_files("0.0.3", platform()));
        let mut http = FakeHttp::default();
        http.files.insert("https://dl/a".into(), fs::read(&ar).unwrap());
        let a = Available { version: Version(0, 0, 3), notes: String::new(), date: String::new(), archive: archive_entry(&ar, "ignis-0.0.3-linux-x64.tar.gz"), url: "https://dl/a".into(), prerelease: false };
        let mut seen = 0u32;
        let inst = download_and_install(&http, &dirs, &a, &mut |_, _| { seen += 1; true }).unwrap();
        assert_eq!(inst.version, Version(0, 0, 3));
        assert!(seen >= 1);
        assert!(!dirs.downloads().join("ignis-0.0.3-linux-x64.tar.gz").exists(), "the download is deleted after installing");
        // a tampered download is not installed and not kept
        let mut http = FakeHttp::default();
        let mut tampered = fs::read(&ar).unwrap(); let n = tampered.len(); tampered[n / 2] ^= 0xff;
        http.files.insert("https://dl/a".into(), tampered);
        let dirs2 = Dirs::at(tmp.path().join("home2"));
        assert!(download_and_install(&http, &dirs2, &a, &mut |_, _| true).is_err());
        assert!(list_installed(&dirs2).is_empty() && !dirs2.downloads().join("ignis-0.0.3-linux-x64.tar.gz").exists());
        // cancelling stops it
        let mut http = FakeHttp::default();
        http.files.insert("https://dl/a".into(), fs::read(&ar).unwrap());
        assert!(download_and_install(&http, &dirs2, &a, &mut |_, _| false).is_err());
        assert!(list_installed(&dirs2).is_empty());
    }
}
