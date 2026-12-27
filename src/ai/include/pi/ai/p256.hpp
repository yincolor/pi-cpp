#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace pi::ai {

// Minimal in-tree NIST P-256 (secp256r1) support for ES256 DPoP proofs.
// Keys and signatures use big-endian fixed-width byte arrays.
struct P256KeyPair {
  std::array<uint8_t, 32> privateKey{};
  std::array<uint8_t, 32> x{};
  std::array<uint8_t, 32> y{};
};

bool generateP256KeyPair(P256KeyPair* out, std::string* error = nullptr);

bool p256PublicFromPrivate(const std::array<uint8_t, 32>& privateKey,
                           std::array<uint8_t, 32>* x, std::array<uint8_t, 32>* y,
                           std::string* error = nullptr);

// Produces a raw R||S 64-byte ECDSA-SHA256 signature.
bool p256Sign(const std::array<uint8_t, 32>& privateKey, const uint8_t* message, size_t size,
              std::array<uint8_t, 64>* signature, std::string* error = nullptr);

}  // namespace pi::ai
