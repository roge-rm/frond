#include "K163.h"

#include <cstring>

namespace frondWeb::k163 {

namespace {

constexpr int bits = 163;
constexpr uint64_t topMask = (uint64_t(1) << (bits - 128)) - 1;

// XORs a 64-bit value into a little-endian word array at an absolute bit position.
void XorAt(uint64_t* words, int position, uint64_t value) {
    const int word = position / 64, shift = position % 64;
    words[word] ^= value << shift;
    if (shift) words[word + 1] ^= value >> (64 - shift);
}

// Reduces a product of up to 6 words modulo x^163 + x^7 + x^6 + x^3 + 1.
Field Reduce(uint64_t* c) {
    for (int i = 5; i >= 3; --i) {
        const uint64_t t = c[i];
        c[i] = 0;
        const int at = 64 * i - bits;
        for (int offset : {0, 3, 6, 7}) XorAt(c, at + offset, t);
    }
    const uint64_t t = c[2] >> (bits - 128);
    c[2] &= topMask;
    for (int offset : {0, 3, 6, 7}) XorAt(c, offset, t);
    return Field{{c[0], c[1], c[2]}};
}

Field FieldOne() { return Field{{1, 0, 0}}; }

// Half-trace: a solution z of z^2 + z = c when c has trace 0 (m is odd).
Field HalfTrace(const Field& c) {
    Field h, t = c;
    for (int i = 0; i <= (bits - 1) / 2; ++i) {
        h = Add(h, t);
        t = Square(Square(t));
    }
    return h;
}

// Integers modulo the group order n, as six little-endian 32-bit limbs.
struct Big {
    uint32_t l[6]{};
};

Big BigFrom(const Scalar& s) {
    Big out;
    for (int i = 0; i < 21; ++i) out.l[i / 4] |= uint32_t(s[20 - i]) << (8 * (i % 4));
    return out;
}

Scalar ScalarFrom(const Big& b) {
    Scalar out{};
    for (int i = 0; i < 21; ++i) out[20 - i] = uint8_t(b.l[i / 4] >> (8 * (i % 4)));
    return out;
}

int Compare(const Big& a, const Big& b) {
    for (int i = 5; i >= 0; --i)
        if (a.l[i] != b.l[i]) return a.l[i] < b.l[i] ? -1 : 1;
    return 0;
}

void Subtract(Big& a, const Big& b) {
    uint64_t borrow = 0;
    for (int i = 0; i < 6; ++i) {
        const uint64_t d = uint64_t(a.l[i]) - b.l[i] - borrow;
        a.l[i] = uint32_t(d);
        borrow = (d >> 32) & 1;
    }
}

bool IsZero(const Big& a) {
    for (auto limb : a.l)
        if (limb) return false;
    return true;
}

const Big& N() {
    static const Big n = BigFrom(Order());
    return n;
}

// Reduces a value below 2^192 modulo n by repeated subtraction of shifted n.
Big ModN(Big a) {
    while (Compare(a, N()) >= 0) Subtract(a, N());
    return a;
}

Big AddMod(const Big& a, const Big& b) {
    Big out;
    uint64_t carry = 0;
    for (int i = 0; i < 6; ++i) {
        const uint64_t sum = uint64_t(a.l[i]) + b.l[i] + carry;
        out.l[i] = uint32_t(sum);
        carry = sum >> 32;
    }
    return ModN(out);
}

Big MultiplyMod(const Big& a, const Big& b) {
    uint32_t product[12]{};
    for (int i = 0; i < 6; ++i) {
        uint64_t carry = 0;
        for (int j = 0; j < 6; ++j) {
            const uint64_t t = uint64_t(a.l[i]) * b.l[j] + product[i + j] + carry;
            product[i + j] = uint32_t(t);
            carry = t >> 32;
        }
        product[i + 6] = uint32_t(carry);
    }
    // Shift the product in from the top, one bit at a time, keeping the remainder below n.
    Big r;
    for (int bit = 12 * 32 - 1; bit >= 0; --bit) {
        for (int i = 5; i > 0; --i) r.l[i] = r.l[i] << 1 | r.l[i - 1] >> 31;
        r.l[0] = r.l[0] << 1 | ((product[bit / 32] >> (bit % 32)) & 1);
        if (Compare(r, N()) >= 0) Subtract(r, N());
    }
    return r;
}

// a^(n-2) mod n, the inverse since n is prime.
Big InvertMod(const Big& a) {
    Big e = N();
    Big two;
    two.l[0] = 2;
    Subtract(e, two);
    Big result;
    result.l[0] = 1;
    for (int bit = 191; bit >= 0; --bit) {
        result = MultiplyMod(result, result);
        if ((e.l[bit / 32] >> (bit % 32)) & 1) result = MultiplyMod(result, a);
    }
    return result;
}

Big FromField(const Field& x) {
    uint8_t bytes[21];
    x.To(bytes);
    Scalar s;
    std::memcpy(s.data(), bytes, 21);
    return ModN(BigFrom(s));
}

}  // namespace

Field Field::From(const uint8_t* bytes21) {
    Field out;
    for (int i = 0; i < 21; ++i) out.w[i / 8] |= uint64_t(bytes21[20 - i]) << (8 * (i % 8));
    out.w[2] &= topMask;
    return out;
}

void Field::To(uint8_t* bytes21) const {
    for (int i = 0; i < 21; ++i) bytes21[20 - i] = uint8_t(w[i / 8] >> (8 * (i % 8)));
}

Field Add(const Field& a, const Field& b) { return Field{{a.w[0] ^ b.w[0], a.w[1] ^ b.w[1], a.w[2] ^ b.w[2]}}; }

Field Multiply(const Field& a, const Field& b) {
    // b times every 4-bit polynomial; b has 163 bits, so each fits in three words.
    uint64_t table[16][3];
    std::memset(table[0], 0, sizeof(table[0]));
    std::memcpy(table[1], b.w, sizeof(table[1]));
    for (int i = 2; i < 16; i += 2) {
        const auto* half = table[i / 2];
        table[i][0] = half[0] << 1;
        table[i][1] = half[1] << 1 | half[0] >> 63;
        table[i][2] = half[2] << 1 | half[1] >> 63;
        for (int k = 0; k < 3; ++k) table[i + 1][k] = table[i][k] ^ b.w[k];
    }
    uint64_t c[6]{};
    for (int nibble = 40; nibble >= 0; --nibble) {
        for (int i = 5; i > 0; --i) c[i] = c[i] << 4 | c[i - 1] >> 60;
        c[0] <<= 4;
        const auto* row = table[(a.w[nibble / 16] >> (4 * (nibble % 16))) & 15];
        c[0] ^= row[0];
        c[1] ^= row[1];
        c[2] ^= row[2];
    }
    return Reduce(c);
}

Field Square(const Field& a) { return Multiply(a, a); }

Field Invert(const Field& a) {
    // a^(2^163 - 2): a^(2^162 - 1) by square and multiply, then one more square.
    Field r = a;
    for (int i = 1; i < bits - 1; ++i) r = Multiply(Square(r), a);
    return Square(r);
}

const Point& Generator() {
    static const Point g = [] {
        static const uint8_t x[21] = {0x02, 0xfe, 0x13, 0xc0, 0x53, 0x7b, 0xbc, 0x11, 0xac, 0xaa, 0x07,
                                      0xd7, 0x93, 0xde, 0x4e, 0x6d, 0x5e, 0x5c, 0x94, 0xee, 0xe8};
        static const uint8_t y[21] = {0x02, 0x89, 0x07, 0x0f, 0xb0, 0x5d, 0x38, 0xff, 0x58, 0x32, 0x1f,
                                      0x2e, 0x80, 0x05, 0x36, 0xd5, 0x38, 0xcc, 0xda, 0xa3, 0xd9};
        Point p;
        p.x = Field::From(x);
        p.y = Field::From(y);
        return p;
    }();
    return g;
}

const Scalar& Order() {
    static const Scalar n = {0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
                             0x01, 0x08, 0xa2, 0xe0, 0xcc, 0x0d, 0x99, 0xf8, 0xa5, 0xef};
    return n;
}

bool OnCurve(const Point& p) {
    if (p.infinity) return true;
    // y^2 + xy = x^3 + x^2 + 1
    const Field x2 = Square(p.x);
    const Field left = Add(Square(p.y), Multiply(p.x, p.y));
    const Field right = Add(Add(Multiply(x2, p.x), x2), FieldOne());
    return left == right;
}

Point Add(const Point& p, const Point& q) {
    if (p.infinity) return q;
    if (q.infinity) return p;
    Field lambda;
    if (p.x == q.x) {
        // q = -p (y differs by x) or a point of order 2 doubles to infinity.
        if (!(p.y == q.y) || p.x.Zero()) return Point{{}, {}, true};
        lambda = Add(p.x, Multiply(p.y, Invert(p.x)));
        Point r;
        r.x = Add(Add(Square(lambda), lambda), FieldOne());
        r.y = Add(Add(Square(p.x), Multiply(lambda, r.x)), r.x);
        return r;
    }
    lambda = Multiply(Add(p.y, q.y), Invert(Add(p.x, q.x)));
    Point r;
    r.x = Add(Add(Add(Add(Square(lambda), lambda), p.x), q.x), FieldOne());
    r.y = Add(Add(Multiply(lambda, Add(p.x, r.x)), r.x), p.y);
    return r;
}

Point Multiply(const Scalar& k, const Point& p) {
    int top = -1;
    for (int i = 0; i < 21 * 8; ++i)
        if ((k[20 - i / 8] >> (i % 8)) & 1) top = i;
    if (top < 0 || p.infinity) return Point{{}, {}, true};
    if (p.x.Zero()) return (k[20] & 1) ? p : Point{{}, {}, true};  // order 2

    // Hankerson, Menezes and Vanstone, Algorithm 3.40 (b = 1).
    const Field& x = p.x;
    Field x1 = x, z1 = FieldOne();
    Field z2 = Square(x), x2 = Add(Square(z2), FieldOne());
    for (int i = top - 1; i >= 0; --i) {
        if ((k[20 - i / 8] >> (i % 8)) & 1) {
            const Field t = z1;
            z1 = Square(Add(Multiply(x1, z2), Multiply(x2, t)));
            x1 = Add(Multiply(x, z1), Multiply(Multiply(x1, x2), Multiply(t, z2)));
            const Field u = x2;
            const Field z2sq = Square(z2);
            x2 = Add(Square(Square(x2)), Square(z2sq));
            z2 = Multiply(Square(u), z2sq);
        } else {
            const Field t = z2;
            z2 = Square(Add(Multiply(x1, z2), Multiply(x2, z1)));
            x2 = Add(Multiply(x, z2), Multiply(Multiply(x1, z1), Multiply(x2, t)));
            const Field u = x1;
            const Field z1sq = Square(z1);
            x1 = Add(Square(Square(x1)), Square(z1sq));
            z1 = Multiply(Square(u), z1sq);
        }
    }
    if (z1.Zero()) return Point{{}, {}, true};
    if (z2.Zero()) return Point{x, Add(x, p.y), false};  // kP = -P
    // Mxy: y from x(kP) and x((k+1)P).
    const Field x3 = Multiply(x1, Invert(z1));
    const Field a = Multiply(Add(x1, Multiply(x, z1)), Add(x2, Multiply(x, z2)));
    const Field b = Multiply(Add(Square(x), p.y), Multiply(z1, z2));
    const Field d = Invert(Multiply(x, Multiply(z1, z2)));
    Point r;
    r.x = x3;
    r.y = Add(Multiply(Multiply(Add(x, x3), Add(a, b)), d), p.y);
    return r;
}

std::array<uint8_t, 22> Compress(const Point& p) {
    std::array<uint8_t, 22> out{};
    const Field z = p.x.Zero() ? Field{} : Multiply(p.y, Invert(p.x));
    out[0] = uint8_t(0x02 | (z.w[0] & 1));
    p.x.To(out.data() + 1);
    return out;
}

bool Decompress(const uint8_t* data, size_t length, Point& out) {
    if (length != 22 || (data[0] != 2 && data[0] != 3)) return false;
    const Field x = Field::From(data + 1);
    uint8_t check[21];
    x.To(check);
    if (std::memcmp(check, data + 1, 21) != 0) return false;  // x past 163 bits
    if (x.Zero()) return false;
    // z^2 + z = x + a + b/x^2, then y = xz.
    const Field beta = Add(Add(x, FieldOne()), Invert(Square(x)));
    Field z = HalfTrace(beta);
    if (!(Add(Square(z), z) == beta)) return false;
    if ((z.w[0] & 1) != (data[0] & 1u)) z.w[0] ^= 1;
    out = Point{x, Multiply(x, z), false};
    return OnCurve(out);
}

Scalar RandomScalar(const Random& random) {
    const Big& n = N();
    for (;;) {
        Scalar s;
        random(s.data(), s.size());
        s[0] &= 0x07;
        const Big b = BigFrom(s);
        if (!IsZero(b) && Compare(b, n) < 0) return s;
    }
}

bool SharedX(const Scalar& d, const uint8_t* peer, size_t length, std::array<uint8_t, 21>& x) {
    Point q;
    if (!Decompress(peer, length, q)) return false;
    const Point shared = Multiply(d, q);
    if (shared.infinity) return false;
    shared.x.To(x.data());
    return true;
}

bool Sign(const Scalar& d, const uint8_t* digest, const Scalar& k, Scalar& r, Scalar& s) {
    Scalar e{};
    std::memcpy(e.data() + 1, digest, 20);
    const Point kg = Multiply(k, Generator());
    if (kg.infinity) return false;
    const Big rb = FromField(kg.x);
    if (IsZero(rb)) return false;
    const Big sb = MultiplyMod(InvertMod(BigFrom(k)), AddMod(ModN(BigFrom(e)), MultiplyMod(BigFrom(d), rb)));
    if (IsZero(sb)) return false;
    r = ScalarFrom(rb);
    s = ScalarFrom(sb);
    return true;
}

bool Verify(const Point& q, const uint8_t* digest, const Scalar& r, const Scalar& s) {
    const Big rb = BigFrom(r), sb = BigFrom(s);
    if (IsZero(rb) || IsZero(sb) || Compare(rb, N()) >= 0 || Compare(sb, N()) >= 0) return false;
    Scalar e{};
    std::memcpy(e.data() + 1, digest, 20);
    const Big w = InvertMod(sb);
    const Big u1 = MultiplyMod(ModN(BigFrom(e)), w);
    const Big u2 = MultiplyMod(rb, w);
    const Point x = Add(Multiply(ScalarFrom(u1), Generator()), Multiply(ScalarFrom(u2), q));
    if (x.infinity) return false;
    return Compare(FromField(x.x), rb) == 0;
}

namespace {
void AppendInteger(std::vector<uint8_t>& out, const Scalar& v) {
    size_t start = 0;
    while (start + 1 < v.size() && v[start] == 0) ++start;
    const bool pad = v[start] & 0x80;
    out.push_back(0x02);
    out.push_back(uint8_t(v.size() - start + pad));
    if (pad) out.push_back(0);
    out.insert(out.end(), v.begin() + start, v.end());
}

bool ReadInteger(const uint8_t*& at, const uint8_t* end, Scalar& v) {
    if (end - at < 2 || at[0] != 0x02) return false;
    size_t length = at[1];
    const uint8_t* body = at + 2;
    if (length > size_t(end - body) || length == 0) return false;
    at = body + length;
    while (length > 1 && body[0] == 0) ++body, --length;
    if (length > v.size()) return false;
    v.fill(0);
    std::memcpy(v.data() + v.size() - length, body, length);
    return true;
}
}  // namespace

std::vector<uint8_t> SignatureDer(const Scalar& r, const Scalar& s) {
    std::vector<uint8_t> body;
    AppendInteger(body, r);
    AppendInteger(body, s);
    std::vector<uint8_t> out{0x30, uint8_t(body.size())};
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool ParseSignatureDer(const uint8_t* data, size_t length, Scalar& r, Scalar& s) {
    if (length < 2 || data[0] != 0x30 || data[1] != length - 2) return false;
    const uint8_t* at = data + 2;
    const uint8_t* end = data + length;
    return ReadInteger(at, end, r) && ReadInteger(at, end, s) && at == end;
}

}  // namespace frondWeb::k163
