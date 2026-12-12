//! A seeded random generator for deterministic (lockstep) simulations.

/// A seeded random generator that gives the same sequence on every machine (PCG32, the same as the engine's `DetRng`). Use it for everything random in a lockstep simulation, seeded
/// with `P2PStats::seed`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DetRng { state: u64, inc: u64 }
impl DetRng {
    pub fn new(seed: u64) -> Self { Self::with_stream(seed, 54) }
    pub fn with_stream(seed: u64, stream: u64) -> Self {
        let mut r = DetRng { state: 0, inc: (stream << 1) | 1 };
        r.next_u32();
        r.state = r.state.wrapping_add(seed);
        r.next_u32();
        r
    }
    pub fn next_u32(&mut self) -> u32 {
        let old = self.state;
        self.state = old.wrapping_mul(6364136223846793005).wrapping_add(self.inc);
        let xorshifted = (((old >> 18) ^ old) >> 27) as u32;
        let rot = (old >> 59) as u32;
        xorshifted.rotate_right(rot)
    }
    /// In `0..n` without modulo bias (0 for `n <= 1`).
    pub fn below(&mut self, n: u32) -> u32 {
        if n <= 1 { return 0; }
        let threshold = n.wrapping_neg() % n;
        loop { let r = self.next_u32(); if r >= threshold { return r % n; } }
    }
    /// Inclusive range.
    pub fn range(&mut self, lo: i32, hi: i32) -> i32 { if hi <= lo { lo } else { lo.wrapping_add(self.below((hi as i64 - lo as i64 + 1) as u32) as i32) } }
    /// In `[0, 1)`; built from integers only.
    pub fn next01(&mut self) -> f32 { (self.next_u32() >> 8) as f32 * (1.0 / 16777216.0) }
    pub fn uniform(&mut self, lo: f32, hi: f32) -> f32 { lo + (hi - lo) * self.next01() }
    /// The generator's state, for saving and restoring a simulation (rollback).
    pub fn state(&self) -> u64 { self.state }
    pub fn set_state(&mut self, s: u64) { self.state = s; }
}

#[cfg(test)]
mod det_rng_tests {
    use super::DetRng;
    #[test]
    fn pcg32_reference_sequence() {
        let mut r = DetRng::with_stream(42, 54);
        for want in [0xa15c02b7u32, 0x7b47f409, 0xba1d3330, 0x83d2f293, 0xbfa4784b, 0xcbed606e] { assert_eq!(r.next_u32(), want); }
    }
    #[test]
    fn range_and_state() {
        let mut r = DetRng::new(5);
        for _ in 0..2000 { let v = r.below(6); assert!(v < 6); let q = r.range(-3, 3); assert!((-3..=3).contains(&q)); let f = r.next01(); assert!((0.0..1.0).contains(&f)); }
        let st = r.state();
        let a = r.next_u32();
        r.set_state(st);
        assert_eq!(r.next_u32(), a);
    }
}
