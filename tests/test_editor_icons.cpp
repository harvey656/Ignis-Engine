// Every icon the editor names is in the embedded Lucide font, and the embedded Inter faces cover printable Latin-1.
#include "editor_icons.h"
#include "ui/font.h"

#include <cstdio>
#include <vector>

extern const unsigned char ignis_font_lucide[];
extern const size_t ignis_font_lucide_size;
extern const unsigned char ignis_font_inter[];
extern const size_t ignis_font_inter_size;
extern const unsigned char ignis_font_inter_bold[];
extern const size_t ignis_font_inter_bold_size;

namespace {
std::shared_ptr<ignis::ui::Font> load(const unsigned char* p, size_t n, const char* what) {
  std::string err;
  auto f = ignis::ui::Font::from_memory(std::vector<uint8_t>(p, p + n), &err);
  if (!f) std::fprintf(stderr, "%s: %s\n", what, err.c_str());
  return f;
}
}  // namespace

int main() {
  int fails = 0;
  auto lucide = load(ignis_font_lucide, ignis_font_lucide_size, "lucide");
  auto inter = load(ignis_font_inter, ignis_font_inter_size, "inter");
  auto bold = load(ignis_font_inter_bold, ignis_font_inter_bold_size, "inter bold");
  if (!lucide || !inter || !bold) return 1;
  size_t n = 0;
  for (const auto& icon : ignis::editor::kIcons) {
    ++n;
    if (icon.codepoint < 0xE000 || icon.codepoint > 0xF8FF) { std::fprintf(stderr, "%s: U+%04X is outside the private use area\n", icon.name, icon.codepoint); ++fails; }
    if (!lucide->has_glyph(icon.codepoint)) { std::fprintf(stderr, "%s: U+%04X missing from lucide.ttf\n", icon.name, icon.codepoint); ++fails; }
  }
  for (uint32_t c = 0x20; c <= 0xFF; ++c) {
    if ((c >= 0x7F && c < 0xA0) || c == 0xAD) continue;  // controls and the soft hyphen (format characters a font may leave out)
    if (!inter->has_glyph(c)) { std::fprintf(stderr, "inter: U+%04X missing\n", c); ++fails; }
    if (!bold->has_glyph(c)) { std::fprintf(stderr, "inter bold: U+%04X missing\n", c); ++fails; }
  }
  if (n < 50) { std::fprintf(stderr, "only %zu icons\n", n); ++fails; }
  if (fails) return 1;
  std::printf("editor icons ok (%zu icons)\n", n);
  return 0;
}
