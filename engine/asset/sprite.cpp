#include "asset/sprite.h"

#include <fstream>
#include <iterator>
#include <vector>

#include "asset/image.h"

namespace ignis {

uint32_t add_sprite_material(SceneAssets& assets, const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (err) *err = "cannot open '" + path + "'";
    return kNoAsset;
  }
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  try {
    const DecodedImage img = decode_image(bytes.data(), bytes.size());
    assets.textures.push_back(make_texture(img.rgba.data(), img.width, img.height, true));
  } catch (const std::exception& e) {
    if (err) *err = "'" + path + "': " + e.what();
    return kNoAsset;
  }
  MaterialData m;
  m.texture = int(assets.textures.size()) - 1;
  m.wrap = WrapMode::Clamp;
  m.alpha = MaterialAlpha::Blend;
  m.unlit = true;
  assets.materials.push_back(m);
  return uint32_t(assets.materials.size() - 1);
}

}  // namespace ignis
