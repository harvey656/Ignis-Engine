//! The logic behind the Ignis launcher, free of any UI so it can be tested: where things live ([`paths`]), engine versions ([`version`], [`install`]), finding and
//! downloading new ones from GitHub Releases ([`github`], [`manifest`], [`http`]), projects and the sample templates ([`projects`], [`config`]) and starting the
//! tools ([`launch`]). The launcher is released on its own, apart from the engine, and updates itself from those releases ([`self_update`]).
//!
//! Safety rules the code keeps: downloads must be `https`, an archive is only unpacked after its SHA-256 matches the release manifest, archive entries that would
//! land outside the install folder (absolute paths, `..`, links) are refused, and nothing here writes inside a project folder except creating it from a sample.
pub mod config;
pub mod github;
pub mod http;
pub mod install;
pub mod launch;
pub mod manifest;
pub mod paths;
pub mod projects;
pub mod self_update;
pub mod version;

/// The launcher's own error type: a message meant for the user.
#[derive(Debug)]
pub struct Error(pub String);
impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { f.write_str(&self.0) }
}
impl std::error::Error for Error {}
pub type Result<T> = std::result::Result<T, Error>;
pub(crate) fn err<T>(msg: impl Into<String>) -> Result<T> { Err(Error(msg.into())) }
impl From<std::io::Error> for Error { fn from(e: std::io::Error) -> Self { Error(e.to_string()) } }
impl From<serde_json::Error> for Error { fn from(e: serde_json::Error) -> Self { Error(format!("invalid JSON: {e}")) } }
