#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pi::ai {

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t length);
std::array<uint8_t, 32> hmacSha256(const uint8_t* key, size_t keyLength, const uint8_t* data,
                                   size_t length);
std::string toHex(const uint8_t* data, size_t length);
std::string sha256Hex(std::string_view data);
std::string hmacSha256Hex(std::string_view key, std::string_view data);

}  // namespace pi::ai
