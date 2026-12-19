#pragma once

// Frond's stand-in for the SPIN service's certificates. Blazer 2 trusts one root, "Certicom A",
// stored in ROM. Handspring's key for it can't be had, so Frond swaps those 248 bytes in the
// loaded ROM image for its own root of the same length and name, and serves a leaf for the SPIN
// host signed by it. The keys are made at first use and live only in memory; the root changes
// from run to run, and the swap is redone each time a ROM is loaded.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "K163.h"

namespace frondWeb {

class SpinPki {
   public:
    static constexpr size_t rootSize = 248;

    // Made on first call, thread safe.
    static const SpinPki& Get();
    // Builds a set from given keys, for the tests; the per-signature secrets come from random.
    static SpinPki Make(const k163::Scalar& rootKey, const k163::Scalar& leafKey, const std::string& host,
                        const k163::Random& random);

    // Replaces every copy of Blazer's "Certicom A" root in a ROM image (byte order as in the
    // file) with Get()'s root. Returns how many it swapped.
    static int SwapTrustAnchor(uint8_t* image, size_t size);
    // Same, with a given root, for the tests.
    static int SwapTrustAnchor(uint8_t* image, size_t size, const std::vector<uint8_t>& root);

    static void SystemRandom(uint8_t* data, size_t size);

    // Get()'s leaf with the given host name as its CN, made on first use (thread safe). Blazer
    // checks the CN against the TLS host it connected to: spin.handspring.com on the Treo 300,
    // sproxy.handspring.com on the 270 and 180.
    static const std::vector<uint8_t>& Leaf(const std::string& host);

    k163::Scalar rootKey{}, leafKey{};
    std::vector<uint8_t> root, leaf;
};

}  // namespace frondWeb
