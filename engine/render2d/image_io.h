// Kinex (D3 Engine) — PNG encode/decode (stb_image / stb_image_write from D3Graphics third_party).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace d3 {

// Any format stb_image reads (PNG, JPG, TGA, BMP), converted to RGBA8. Max 8192x8192.
bool load_image_rgba8(const std::filesystem::path& file, int& width, int& height, std::vector<std::uint8_t>& rgba,
                      std::string& error);
// RGBA8, top row first.
std::vector<std::uint8_t> encode_png(const std::vector<std::uint8_t>& rgba, int width, int height);
bool write_png(const std::filesystem::path& file, const std::vector<std::uint8_t>& rgba, int width, int height,
               std::string& error);

}  // namespace d3
