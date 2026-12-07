#include <cstdio>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "h4350_doc.h"

int main() {
    using namespace H4350Doc;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
        std::fprintf(stderr, "Could not open binary streams for the h4350 DiskOnChip image.\n");
        return 1;
    }
#endif
    // The importer sends the checked OS, followed by the IPL and bootloader if present.
    std::vector<uint8_t> input(osBytes + iplBytes + bootloaderBytes);
    const size_t size = std::fread(input.data(), 1, input.size(), stdin);
    if ((size != osBytes && size != input.size()) || std::fgetc(stdin) != EOF || std::ferror(stdin)) {
        std::fprintf(stderr, "Expected the h4350 OS payload and optional IPL and bootloader.\n");
        return 1;
    }
    auto image = MakeImage(input.data(), size == input.size() ? input.data() + osBytes : nullptr,
                           size == input.size() ? input.data() + osBytes + iplBytes : nullptr);
    if (std::fwrite(image.data(), 1, image.size(), stdout) != image.size() || std::fflush(stdout)) {
        std::fprintf(stderr, "Could not write the h4350 DiskOnChip image.\n");
        return 1;
    }
    return 0;
}
