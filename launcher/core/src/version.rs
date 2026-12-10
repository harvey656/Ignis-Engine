//! `major.minor.patch` versions (a leading `v` is accepted when parsing a tag).
use std::fmt;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub struct Version(pub u32, pub u32, pub u32);

impl Version {
    /// "0.0.1" or "v0.0.1"; nothing else (no pre-release suffixes, no missing parts).
    pub fn parse(s: &str) -> Option<Version> {
        let s = s.strip_prefix('v').unwrap_or(s);
        let mut it = s.split('.');
        let mut part = || -> Option<u32> {
            let p = it.next()?;
            if p.is_empty() || p.len() > 6 || !p.bytes().all(|b| b.is_ascii_digit()) { return None; }
            p.parse().ok()
        };
        let v = Version(part()?, part()?, part()?);
        if it.next().is_some() { return None; }
        Some(v)
    }
    /// Same major and minor: a project made with this version opens in the other without a warning.
    pub fn compatible(&self, other: &Version) -> bool { self.0 == other.0 && self.1 == other.1 }
}
impl fmt::Display for Version {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result { write!(f, "{}.{}.{}", self.0, self.1, self.2) }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn parse_and_order() {
        assert_eq!(Version::parse("0.0.1"), Some(Version(0, 0, 1)));
        assert_eq!(Version::parse("v12.3.456"), Some(Version(12, 3, 456)));
        for bad in ["", "1.2", "1.2.3.4", "a.b.c", "1..3", "1.2.3-beta", "v", "-1.0.0", "1.2.x", " 1.2.3"] { assert_eq!(Version::parse(bad), None, "{bad}"); }
        assert!(Version(0, 0, 2) > Version(0, 0, 1) && Version(0, 1, 0) > Version(0, 0, 99) && Version(1, 0, 0) > Version(0, 99, 99));
        assert_eq!(Version(1, 2, 3).to_string(), "1.2.3");
        assert!(Version(0, 0, 1).compatible(&Version(0, 0, 9)) && !Version(0, 0, 1).compatible(&Version(0, 1, 0)));
    }
}
