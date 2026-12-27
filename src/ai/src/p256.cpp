#include "pi/ai/p256.hpp"

#include <algorithm>
#include <cstring>
#include <random>
#include <vector>

#include "pi/ai/sha256.hpp"

namespace pi::ai {

namespace {

struct Big {
  std::array<uint32_t, 8> w{};

  static Big fromSmall(uint32_t value) {
    Big out;
    out.w[0] = value;
    return out;
  }

  static Big fromHex(const char* hex) {
    Big out;
    const size_t length = std::strlen(hex);
    for (int limb = 0; limb < 8; ++limb) {
      uint32_t value = 0;
      for (int pos = 0; pos < 8; ++pos) {
        const size_t index = length - static_cast<size_t>((limb * 8) + (7 - pos)) - 1;
        const char c = hex[index];
        uint32_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
        value = (value << 4) | digit;
      }
      out.w[limb] = value;
    }
    return out;
  }

  static Big fromBytes(const uint8_t* bytes) {
    Big out;
    for (int limb = 0; limb < 8; ++limb) {
      const uint8_t* p = bytes + (7 - limb) * 4;
      out.w[limb] = (static_cast<uint32_t>(p[0]) << 24) |
                    (static_cast<uint32_t>(p[1]) << 16) |
                    (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
    }
    return out;
  }

  std::array<uint8_t, 32> toBytes() const {
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 32; ++i) {
      const uint32_t word = w[7 - (i / 4)];
      const int shift = 24 - (i % 4) * 8;
      out[static_cast<size_t>(i)] = static_cast<uint8_t>((word >> shift) & 0xffu);
    }
    return out;
  }

  bool isZero() const {
    for (uint32_t limb : w) {
      if (limb != 0) return false;
    }
    return true;
  }

  int compare(const Big& other) const {
    for (int i = 7; i >= 0; --i) {
      if (w[i] < other.w[i]) return -1;
      if (w[i] > other.w[i]) return 1;
    }
    return 0;
  }
};

const Big kP = Big::fromHex("FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF");
const Big kN = Big::fromHex("FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551");
const Big kGx = Big::fromHex("6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296");
const Big kGy = Big::fromHex("4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5");

Big addRawNoCarry(const Big& a, const Big& b) {
  Big out;
  uint64_t carry = 0;
  for (int i = 0; i < 8; ++i) {
    const uint64_t cur = static_cast<uint64_t>(a.w[i]) + b.w[i] + carry;
    out.w[i] = static_cast<uint32_t>(cur & 0xffffffffu);
    carry = cur >> 32;
  }
  return out;
}

Big twosComplement(const Big& value) {
  Big out;
  uint64_t carry = 1;
  for (int i = 0; i < 8; ++i) {
    const uint64_t sum = static_cast<uint64_t>(static_cast<uint32_t>(~value.w[i])) + carry;
    out.w[i] = static_cast<uint32_t>(sum & 0xffffffffu);
    carry = sum >> 32;
  }
  return out;
}

Big subRaw(const Big& a, const Big& b) {
  Big out;
  uint64_t borrow = 0;
  for (int i = 0; i < 8; ++i) {
    const uint64_t bi = static_cast<uint64_t>(b.w[i]) + borrow;
    const uint64_t ai = a.w[i];
    if (ai >= bi) {
      out.w[i] = static_cast<uint32_t>(ai - bi);
      borrow = 0;
    } else {
      out.w[i] = static_cast<uint32_t>((1ull << 32) + ai - bi);
      borrow = 1;
    }
  }
  return out;
}

Big addMod(const Big& a, const Big& b, const Big& mod) {
  Big out;
  uint64_t carry = 0;
  for (int i = 0; i < 8; ++i) {
    const uint64_t cur = static_cast<uint64_t>(a.w[i]) + b.w[i] + carry;
    out.w[i] = static_cast<uint32_t>(cur & 0xffffffffu);
    carry = cur >> 32;
  }
  if (carry) {
    return addRawNoCarry(out, twosComplement(mod));
  }
  if (out.compare(mod) >= 0) return subRaw(out, mod);
  return out;
}

Big subMod(const Big& a, const Big& b, const Big& mod) {
  if (a.compare(b) >= 0) return subRaw(a, b);
  return subRaw(mod, subRaw(b, a));
}

std::array<uint32_t, 16> mulRaw(const Big& a, const Big& b) {
  std::array<uint32_t, 16> product{};
  for (int i = 0; i < 8; ++i) {
    uint64_t carry = 0;
    for (int j = 0; j < 8; ++j) {
      const uint64_t cur = static_cast<uint64_t>(product[static_cast<size_t>(i + j)]) +
                           static_cast<uint64_t>(a.w[i]) * b.w[j] + carry;
      product[static_cast<size_t>(i + j)] = static_cast<uint32_t>(cur & 0xffffffffu);
      carry = cur >> 32;
    }
    product[static_cast<size_t>(i + 8)] = static_cast<uint32_t>(carry);
  }
  return product;
}

Big mod512(const std::array<uint32_t, 16>& value, const Big& mod) {
  Big rem;
  const Big delta = twosComplement(mod);
  for (int bit = 511; bit >= 0; --bit) {
    const uint32_t inputBit =
        (value[static_cast<size_t>(bit / 32)] >> (bit % 32)) & 1u;
    const bool carry = (rem.w[7] >> 31) != 0;
    for (int i = 7; i > 0; --i) {
      rem.w[i] = (rem.w[i] << 1) | (rem.w[i - 1] >> 31);
    }
    rem.w[0] = (rem.w[0] << 1) | inputBit;
    if (carry) {
      rem = addRawNoCarry(rem, delta);
    } else if (rem.compare(mod) >= 0) {
      rem = subRaw(rem, mod);
    }
  }
  return rem;
}

Big mulMod(const Big& a, const Big& b, const Big& mod) {
  return mod512(mulRaw(a, b), mod);
}

Big powMod(Big base, const Big& exponent, const Big& mod) {
  Big result = Big::fromSmall(1);
  for (int bit = 255; bit >= 0; --bit) {
    result = mulMod(result, result, mod);
    if ((exponent.w[static_cast<size_t>(bit / 32)] >> (bit % 32)) & 1u) {
      result = mulMod(result, base, mod);
    }
  }
  return result;
}

Big invMod(const Big& value, const Big& mod) {
  return powMod(value, subRaw(mod, Big::fromSmall(2)), mod);
}

struct AffinePoint {
  Big x;
  Big y;
  bool infinity = true;
};

struct JacPoint {
  Big X;
  Big Y;
  Big Z;
  bool infinity = true;
};

JacPoint jacDouble(const JacPoint& p) {
  if (p.infinity || p.Y.isZero()) return JacPoint{};
  const Big z2 = mulMod(p.Z, p.Z, kP);
  const Big xMinusZ2 = subMod(p.X, z2, kP);
  const Big xPlusZ2 = addMod(p.X, z2, kP);
  const Big m = mulMod(Big::fromSmall(3), mulMod(xMinusZ2, xPlusZ2, kP), kP);
  const Big y2 = mulMod(p.Y, p.Y, kP);
  const Big s = mulMod(Big::fromSmall(4), mulMod(p.X, y2, kP), kP);
  const Big x3 = subMod(mulMod(m, m, kP), addMod(s, s, kP), kP);
  const Big y4 = mulMod(y2, y2, kP);
  const Big eightY4 = mulMod(Big::fromSmall(8), y4, kP);
  const Big y3 = subMod(mulMod(m, subMod(s, x3, kP), kP), eightY4, kP);
  const Big z3 = mulMod(Big::fromSmall(2), mulMod(p.Y, p.Z, kP), kP);
  JacPoint out;
  out.X = x3;
  out.Y = y3;
  out.Z = z3;
  out.infinity = false;
  return out;
}

JacPoint jacAddMixed(const JacPoint& p, const AffinePoint& q) {
  if (q.infinity) return p;
  if (p.infinity) {
    JacPoint out;
    out.X = q.x;
    out.Y = q.y;
    out.Z = Big::fromSmall(1);
    out.infinity = false;
    return out;
  }
  const Big z1z1 = mulMod(p.Z, p.Z, kP);
  const Big u2 = mulMod(q.x, z1z1, kP);
  const Big s2 = mulMod(q.y, mulMod(p.Z, z1z1, kP), kP);
  const Big h = subMod(u2, p.X, kP);
  const Big r = subMod(s2, p.Y, kP);
  if (h.isZero()) {
    if (r.isZero()) return jacDouble(p);
    return JacPoint{};
  }
  const Big hh = mulMod(h, h, kP);
  const Big hhh = mulMod(h, hh, kP);
  const Big v = mulMod(p.X, hh, kP);
  const Big x3 = subMod(subMod(mulMod(r, r, kP), hhh, kP), addMod(v, v, kP), kP);
  const Big y3 = subMod(mulMod(r, subMod(v, x3, kP), kP), mulMod(p.Y, hhh, kP), kP);
  const Big z3 = mulMod(p.Z, h, kP);
  JacPoint out;
  out.X = x3;
  out.Y = y3;
  out.Z = z3;
  out.infinity = false;
  return out;
}

AffinePoint toAffine(const JacPoint& p) {
  if (p.infinity) return AffinePoint{};
  const Big zInv = invMod(p.Z, kP);
  const Big zInv2 = mulMod(zInv, zInv, kP);
  const Big zInv3 = mulMod(zInv2, zInv, kP);
  AffinePoint out;
  out.x = mulMod(p.X, zInv2, kP);
  out.y = mulMod(p.Y, zInv3, kP);
  out.infinity = false;
  return out;
}

AffinePoint scalarMult(const Big& scalar, const AffinePoint& base) {
  JacPoint result;
  for (int bit = 255; bit >= 0; --bit) {
    result = jacDouble(result);
    if ((scalar.w[static_cast<size_t>(bit / 32)] >> (bit % 32)) & 1u) {
      result = jacAddMixed(result, base);
    }
  }
  return toAffine(result);
}

AffinePoint generator() {
  AffinePoint g;
  g.x = kGx;
  g.y = kGy;
  g.infinity = false;
  return g;
}

std::array<uint8_t, 32> randomBytes32() {
  std::array<uint8_t, 32> bytes{};
  std::random_device device;
  for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(device() & 0xffu);
  return bytes;
}

}  // namespace

bool generateP256KeyPair(P256KeyPair* out, std::string* error) {
  if (!out) {
    if (error) *error = "missing key output";
    return false;
  }
  for (int attempt = 0; attempt < 64; ++attempt) {
    const auto bytes = randomBytes32();
    const Big d = Big::fromBytes(bytes.data());
    if (d.isZero() || d.compare(kN) >= 0) continue;
    const AffinePoint pub = scalarMult(d, generator());
    if (pub.infinity) continue;
    out->privateKey = bytes;
    out->x = pub.x.toBytes();
    out->y = pub.y.toBytes();
    return true;
  }
  if (error) *error = "failed to generate P-256 key pair";
  return false;
}

bool p256PublicFromPrivate(const std::array<uint8_t, 32>& privateKey,
                           std::array<uint8_t, 32>* x, std::array<uint8_t, 32>* y,
                           std::string* error) {
  const Big d = Big::fromBytes(privateKey.data());
  if (d.isZero() || d.compare(kN) >= 0) {
    if (error) *error = "invalid P-256 private key";
    return false;
  }
  const AffinePoint pub = scalarMult(d, generator());
  if (pub.infinity) {
    if (error) *error = "invalid P-256 public key";
    return false;
  }
  if (x) *x = pub.x.toBytes();
  if (y) *y = pub.y.toBytes();
  return true;
}

bool p256Sign(const std::array<uint8_t, 32>& privateKey, const uint8_t* message, size_t size,
              std::array<uint8_t, 64>* signature, std::string* error) {
  const Big d = Big::fromBytes(privateKey.data());
  if (d.isZero() || d.compare(kN) >= 0) {
    if (error) *error = "invalid P-256 private key";
    return false;
  }
  const auto digest = sha256(message, size);
  Big z = Big::fromBytes(digest.data());
  if (z.compare(kN) >= 0) z = subRaw(z, kN);
  for (int attempt = 0; attempt < 128; ++attempt) {
    const auto kBytes = randomBytes32();
    const Big k = Big::fromBytes(kBytes.data());
    if (k.isZero() || k.compare(kN) >= 0) continue;
    const AffinePoint point = scalarMult(k, generator());
    if (point.infinity) continue;
    Big r = point.x;
    if (r.compare(kN) >= 0) r = subRaw(r, kN);
    if (r.isZero()) continue;
    const Big kInv = invMod(k, kN);
    const Big rd = mulMod(r, d, kN);
    const Big sum = addMod(z, rd, kN);
    const Big s = mulMod(kInv, sum, kN);
    if (s.isZero()) continue;
    if (signature) {
      const auto rBytes = r.toBytes();
      const auto sBytes = s.toBytes();
      std::copy(rBytes.begin(), rBytes.end(), signature->begin());
      std::copy(sBytes.begin(), sBytes.end(), signature->begin() + 32);
    }
    return true;
  }
  if (error) *error = "failed to sign with P-256 key";
  return false;
}

}  // namespace pi::ai
