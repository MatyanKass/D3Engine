// stb implementation unit + PNG helpers.
#include "render2d/image_io.h"

#include <fstream>
#include <sstream>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
// Only PNG and JPEG: BMP/TGA/PSD/GIF/HDR/PIC/PNM decoders are compiled out (smaller attack surface).
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace d3 {

bool load_image_rgba8(const std::filesystem::path& file, int& width, int& height, std::vector<std::uint8_t>& rgba,
                      std::string& error) {
  std::error_code ec;
  const auto bytes = std::filesystem::file_size(file, ec);
  if (ec || bytes > (64u << 20)) {
    error = ec ? "cannot open file" : "image file larger than 64 MB";
    return false;
  }
  std::ifstream f(file, std::ios::binary);
  if (!f) {
    error = "cannot open file";
    return false;
  }
  std::ostringstream ss;
  ss << f.rdbuf();
  const std::string data = ss.str();
  if (data.size() > (64u << 20)) {
    error = "image file larger than 64 MB";
    return false;
  }
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(data.data()), int(data.size()), &w, &h, &n) ||
      w <= 0 || h <= 0 || w > 8192 || h > 8192) {
    error = "not a supported image or larger than 8192x8192";
    return false;
  }
  stbi_uc* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(data.data()), int(data.size()), &w, &h, &n, 4);
  if (!px) {
    error = stbi_failure_reason() ? stbi_failure_reason() : "decode failed";
    return false;
  }
  rgba.assign(px, px + size_t(w) * size_t(h) * 4);
  stbi_image_free(px);
  width = w;
  height = h;
  return true;
}

std::vector<std::uint8_t> encode_png(const std::vector<std::uint8_t>& rgba, int width, int height) {
  std::vector<std::uint8_t> out;
  if (width <= 0 || height <= 0 || rgba.size() < size_t(width) * size_t(height) * 4) return out;
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) {
        auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
        v->insert(v->end(), static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + size);
      },
      &out, width, height, 4, rgba.data(), width * 4);
  return out;
}

bool write_png(const std::filesystem::path& file, const std::vector<std::uint8_t>& rgba, int width, int height,
               std::string& error) {
  const std::vector<std::uint8_t> png = encode_png(rgba, width, height);
  if (png.empty()) {
    error = "PNG encoding failed";
    return false;
  }
  std::ofstream f(file, std::ios::binary | std::ios::trunc);
  if (!f) {
    const std::u8string u = file.generic_u8string();
    error = "cannot write " + std::string(u.begin(), u.end());
    return false;
  }
  f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
  if (!f) {
    error = "write failed";
    return false;
  }
  return true;
}

}  // namespace d3
