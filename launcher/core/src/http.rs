//! Network access behind a trait, so the update logic is tested with a fake. The real implementation only talks `https`.
use std::io::{Read, Write};
use std::path::Path;
use std::time::Duration;

use crate::{err, Result};

/// Called with (bytes so far, total if known); return false to cancel the download.
pub type Progress<'a> = &'a mut dyn FnMut(u64, Option<u64>) -> bool;

pub trait Http {
    fn get_text(&self, url: &str) -> Result<String>;
    /// Downloads to `dest` (created / overwritten; removed again if the download fails or is cancelled).
    fn download(&self, url: &str, dest: &Path, progress: Progress) -> Result<()>;
}

pub struct UreqHttp { agent: ureq::Agent }
impl UreqHttp {
    pub fn new() -> UreqHttp {
        let agent = ureq::AgentBuilder::new()
            .user_agent(concat!("ignis-launcher/", env!("CARGO_PKG_VERSION")))
            .timeout_connect(Duration::from_secs(15))
            .timeout_read(Duration::from_secs(60))
            .build();
        UreqHttp { agent }
    }
    fn check(url: &str) -> Result<()> { if url.starts_with("https://") { Ok(()) } else { err(format!("refusing a non-https URL: {url}")) } }
}
impl Default for UreqHttp { fn default() -> Self { Self::new() } }

impl Http for UreqHttp {
    fn get_text(&self, url: &str) -> Result<String> {
        Self::check(url)?;
        let resp = self.agent.get(url).set("Accept", "application/vnd.github+json").call().map_err(|e| crate::Error(format!("request failed: {e}")))?;
        let mut body = String::new();
        resp.into_reader().take(32 << 20).read_to_string(&mut body)?;   // a manifest or release list is small; refuse anything absurd
        Ok(body)
    }
    fn download(&self, url: &str, dest: &Path, progress: Progress) -> Result<()> {
        Self::check(url)?;
        let resp = self.agent.get(url).call().map_err(|e| crate::Error(format!("download failed: {e}")))?;
        let total = resp.header("Content-Length").and_then(|v| v.parse::<u64>().ok());
        let mut reader = resp.into_reader();
        if let Some(p) = dest.parent() { std::fs::create_dir_all(p)?; }
        let mut file = std::fs::File::create(dest)?;
        let (mut buf, mut done) = (vec![0u8; 256 << 10], 0u64);
        let result: Result<()> = (|| {
            loop {
                let n = reader.read(&mut buf)?;
                if n == 0 { break; }
                file.write_all(&buf[..n])?;
                done += n as u64;
                if !progress(done, total) { return err("cancelled"); }
            }
            file.flush()?;
            Ok(())
        })();
        if result.is_err() { drop(file); let _ = std::fs::remove_file(dest); }
        result
    }
}

#[cfg(test)]
pub mod fake {
    //! A scripted network for tests: URL -> bytes.
    use super::*;
    use std::collections::HashMap;
    use std::sync::Mutex;
    #[derive(Default)]
    pub struct FakeHttp { pub files: HashMap<String, Vec<u8>>, pub requests: Mutex<Vec<String>> }
    impl Http for FakeHttp {
        fn get_text(&self, url: &str) -> Result<String> {
            self.requests.lock().unwrap().push(url.to_string());
            match self.files.get(url) { Some(b) => Ok(String::from_utf8_lossy(b).into_owned()), None => err(format!("404 {url}")) }
        }
        fn download(&self, url: &str, dest: &Path, progress: Progress) -> Result<()> {
            self.requests.lock().unwrap().push(url.to_string());
            let Some(b) = self.files.get(url) else { return err(format!("404 {url}")) };
            if let Some(p) = dest.parent() { std::fs::create_dir_all(p)?; }
            if !progress(b.len() as u64 / 2, Some(b.len() as u64)) { return err("cancelled"); }
            std::fs::write(dest, b)?;
            progress(b.len() as u64, Some(b.len() as u64));
            Ok(())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn refuses_plain_http() {
        let h = UreqHttp::new();
        assert!(h.get_text("http://example.com/x").is_err());
        let d = tempfile::tempdir().unwrap();
        assert!(h.download("ftp://example.com/x", &d.path().join("f"), &mut |_, _| true).is_err());
    }
}
