//! The launcher's look: dark panels, an ember-orange accent, generous rounding.
use eframe::egui::{self, Color32, CornerRadius, FontFamily, FontId, Stroke, TextStyle};

pub const ACCENT: Color32 = Color32::from_rgb(0xf0, 0x76, 0x2c);
pub const ACCENT_DIM: Color32 = Color32::from_rgb(0x9a, 0x4b, 0x1c);
pub const BG: Color32 = Color32::from_rgb(0x14, 0x16, 0x1b);
pub const SIDEBAR: Color32 = Color32::from_rgb(0x0e, 0x10, 0x14);
pub const CARD: Color32 = Color32::from_rgb(0x1e, 0x21, 0x28);
pub const CARD_HOVER: Color32 = Color32::from_rgb(0x27, 0x2b, 0x34);
pub const TEXT_DIM: Color32 = Color32::from_rgb(0x8c, 0x95, 0xa8);
pub const OK: Color32 = Color32::from_rgb(0x5c, 0xc8, 0x7a);
pub const WARN: Color32 = Color32::from_rgb(0xe8, 0xb3, 0x4a);
pub const BAD: Color32 = Color32::from_rgb(0xe5, 0x5d, 0x5d);

pub fn apply(ctx: &egui::Context) {
    let mut v = egui::Visuals::dark();
    v.panel_fill = BG;
    v.window_fill = Color32::from_rgb(0x1a, 0x1d, 0x23);
    v.extreme_bg_color = Color32::from_rgb(0x0b, 0x0c, 0x10);
    v.selection.bg_fill = ACCENT_DIM;
    v.selection.stroke = Stroke::new(1.0_f32, ACCENT);
    v.hyperlink_color = ACCENT;
    let r = CornerRadius::same(8);
    for w in [&mut v.widgets.noninteractive, &mut v.widgets.inactive, &mut v.widgets.hovered, &mut v.widgets.active, &mut v.widgets.open] { w.corner_radius = r; }
    v.widgets.inactive.bg_fill = Color32::from_rgb(0x2a, 0x2e, 0x38);
    v.widgets.inactive.weak_bg_fill = Color32::from_rgb(0x2a, 0x2e, 0x38);
    v.widgets.hovered.bg_fill = Color32::from_rgb(0x38, 0x3d, 0x4a);
    v.widgets.hovered.weak_bg_fill = Color32::from_rgb(0x38, 0x3d, 0x4a);
    v.widgets.hovered.bg_stroke = Stroke::new(1.0_f32, ACCENT_DIM);
    v.widgets.active.bg_fill = ACCENT_DIM;
    v.widgets.active.weak_bg_fill = ACCENT_DIM;
    v.window_corner_radius = CornerRadius::same(12);
    ctx.set_visuals(v);
    let mut s = (*ctx.style()).clone();
    s.spacing.item_spacing = egui::vec2(10.0, 10.0);
    s.spacing.button_padding = egui::vec2(14.0, 7.0);
    s.text_styles.insert(TextStyle::Heading, FontId::new(26.0, FontFamily::Proportional));
    s.text_styles.insert(TextStyle::Body, FontId::new(15.0, FontFamily::Proportional));
    s.text_styles.insert(TextStyle::Button, FontId::new(15.0, FontFamily::Proportional));
    s.text_styles.insert(TextStyle::Small, FontId::new(12.5, FontFamily::Proportional));
    ctx.set_style(s);
}

/// A stable, pleasant gradient for a project without a thumbnail, from its name.
pub fn gradient_for(name: &str) -> (Color32, Color32) {
    let mut h: u32 = 2166136261;
    for b in name.bytes() { h = (h ^ b as u32).wrapping_mul(16777619); }
    let hue = (h % 360) as f32;
    (hsv(hue, 0.55, 0.42), hsv((hue + 40.0) % 360.0, 0.65, 0.20))
}
fn hsv(h: f32, s: f32, v: f32) -> Color32 {
    let c = v * s;
    let x = c * (1.0 - ((h / 60.0) % 2.0 - 1.0).abs());
    let m = v - c;
    let (r, g, b) = match (h / 60.0) as u32 { 0 => (c, x, 0.0), 1 => (x, c, 0.0), 2 => (0.0, c, x), 3 => (0.0, x, c), 4 => (x, 0.0, c), _ => (c, 0.0, x) };
    Color32::from_rgb(((r + m) * 255.0) as u8, ((g + m) * 255.0) as u8, ((b + m) * 255.0) as u8)
}
