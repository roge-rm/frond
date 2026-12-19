#pragma once

// The SEC 2 curve sect163k1 (NIST K-163): y^2 + xy = x^3 + x^2 + 1 over GF(2^163), with ECDH and
// ECDSA-SHA1 for the SPIN link. Scalars are 21 bytes, big-endian, below the group order.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace frondWeb::k163 {

// GF(2^163) element, little-endian 64-bit words, reduced by x^163 + x^7 + x^6 + x^3 + 1.
struct Field {
    uint64_t w[3]{};
    bool operator==(const Field& other) const {
        return w[0] == other.w[0] && w[1] == other.w[1] && w[2] == other.w[2];
    }
    bool Zero() const { return !(w[0] | w[1] | w[2]); }
    static Field From(const uint8_t* bytes21);
    void To(uint8_t* bytes21) const;
};

Field Add(const Field& a, const Field& b);
Field Multiply(const Field& a, const Field& b);
Field Square(const Field& a);
Field Invert(const Field& a);

struct Point {
    Field x, y;
    bool infinity{false};
    bool operator==(const Point& other) const {
        return infinity == other.infinity && (infinity || (x == other.x && y == other.y));
    }
};

using Scalar = std::array<uint8_t, 21>;
using Random = std::function<void(uint8_t*, size_t)>;

const Point& Generator();
const Scalar& Order();

bool OnCurve(const Point& p);
Point Add(const Point& p, const Point& q);
// k times p with a Montgomery ladder (Lopez-Dahab coordinates) and y recovered at the end.
Point Multiply(const Scalar& k, const Point& p);

// 22 bytes: 02 or 03, then x. Decompress refuses points off the curve.
std::array<uint8_t, 22> Compress(const Point& p);
bool Decompress(const uint8_t* data, size_t length, Point& out);

// A scalar from 1 to n - 1.
Scalar RandomScalar(const Random& random);

// ECDH: x of d times the peer's compressed point, 21 bytes big-endian. False for a bad point.
bool SharedX(const Scalar& d, const uint8_t* peer, size_t length, std::array<uint8_t, 21>& x);

// ECDSA over a 20-byte SHA-1 digest. Sign takes the per-signature secret k; it returns false
// when k gives r or s of zero, and the caller picks another k.
bool Sign(const Scalar& d, const uint8_t* digest, const Scalar& k, Scalar& r, Scalar& s);
bool Verify(const Point& q, const uint8_t* digest, const Scalar& r, const Scalar& s);

// DER Ecdsa-Sig-Value: SEQUENCE { INTEGER r, INTEGER s }. Parse is for the tests and self-checks.
std::vector<uint8_t> SignatureDer(const Scalar& r, const Scalar& s);
bool ParseSignatureDer(const uint8_t* data, size_t length, Scalar& r, Scalar& s);

}  // namespace frondWeb::k163
