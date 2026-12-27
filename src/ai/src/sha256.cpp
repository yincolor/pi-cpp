#include "pi/ai/sha256.hpp"

#include <cstring>
#include <vector>

namespace pi::ai {

namespace {

constexpr uint32_t kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

inline uint32_t rotateRight(uint32_t value, int bits) {
  return (value >> bits) | (value << (32 - bits));
}

void processBlock(const uint8_t block[64], uint32_t state[8]) {
  uint32_t words[64];
  for (int i = 0; i < 16; ++i) {
    words[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
  }
  for (int i = 16; i < 64; ++i) {
    const uint32_t s0 = rotateRight(words[i - 15], 7) ^ rotateRight(words[i - 15], 18) ^
                        (words[i - 15] >> 3);
    const uint32_t s1 = rotateRight(words[i - 2], 17) ^ rotateRight(words[i - 2], 19) ^
                        (words[i - 2] >> 10);
    words[i] = words[i - 16] + s0 + words[i - 7] + s1;
  }
  uint32_t a = state[0];
  uint32_t b = state[1];
  uint32_t c = state[2];
  uint32_t d = state[3];
  uint32_t e = state[4];
  uint32_t f = state[5];
  uint32_t g = state[6];
  uint32_t h = state[7];
  for (int i = 0; i < 64; ++i) {
    const uint32_t s1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
    const uint32_t choose = (e & f) ^ ((~e) & g);
    const uint32_t temp1 = h + s1 + choose + kRoundConstants[i] + words[i];
    const uint32_t s0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
    const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + majority;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

}  // namespace

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t length) {
  uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                       0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  size_t offset = 0;
  while (length - offset >= 64) {
    processBlock(data + offset, state);
    offset += 64;
  }
  uint8_t tail[128];
  std::memset(tail, 0, sizeof(tail));
  const size_t remaining = length - offset;
  if (remaining > 0) std::memcpy(tail, data + offset, remaining);
  tail[remaining] = 0x80;
  const size_t paddedLength = remaining < 56 ? 64 : 128;
  const uint64_t bitLength = static_cast<uint64_t>(length) * 8;
  for (int i = 0; i < 8; ++i) {
    tail[paddedLength - 1 - i] = static_cast<uint8_t>(bitLength >> (8 * i));
  }
  processBlock(tail, state);
  if (paddedLength == 128) processBlock(tail + 64, state);

  std::array<uint8_t, 32> out{};
  for (int i = 0; i < 8; ++i) {
    out[i * 4] = static_cast<uint8_t>(state[i] >> 24);
    out[i * 4 + 1] = static_cast<uint8_t>(state[i] >> 16);
    out[i * 4 + 2] = static_cast<uint8_t>(state[i] >> 8);
    out[i * 4 + 3] = static_cast<uint8_t>(state[i]);
  }
  return out;
}

std::array<uint8_t, 32> hmacSha256(const uint8_t* key, size_t keyLength, const uint8_t* data,
                                   size_t length) {
  uint8_t normalized[64];
  std::memset(normalized, 0, sizeof(normalized));
  if (keyLength > 64) {
    auto hashed = sha256(key, keyLength);
    std::memcpy(normalized, hashed.data(), hashed.size());
  } else if (keyLength > 0) {
    std::memcpy(normalized, key, keyLength);
  }
  uint8_t innerPad[64];
  uint8_t outerPad[64];
  for (int i = 0; i < 64; ++i) {
    innerPad[i] = static_cast<uint8_t>(normalized[i] ^ 0x36);
    outerPad[i] = static_cast<uint8_t>(normalized[i] ^ 0x5c);
  }
  std::vector<uint8_t> inner;
  inner.reserve(64 + length);
  inner.insert(inner.end(), innerPad, innerPad + 64);
  inner.insert(inner.end(), data, data + length);
  auto innerHash = sha256(inner.data(), inner.size());
  std::vector<uint8_t> outer;
  outer.reserve(64 + 32);
  outer.insert(outer.end(), outerPad, outerPad + 64);
  outer.insert(outer.end(), innerHash.begin(), innerHash.end());
  return sha256(outer.data(), outer.size());
}

std::string toHex(const uint8_t* data, size_t length) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(length * 2);
  for (size_t i = 0; i < length; ++i) {
    out.push_back(digits[data[i] >> 4]);
    out.push_back(digits[data[i] & 0x0f]);
  }
  return out;
}

std::string sha256Hex(std::string_view data) {
  auto digest = sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return toHex(digest.data(), digest.size());
}

std::string hmacSha256Hex(std::string_view key, std::string_view data) {
  auto digest = hmacSha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                           reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return toHex(digest.data(), digest.size());
}

}  // namespace pi::ai
