#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "clie_hhe_import.h"

int main(int argc, char** argv) {
    const bool allowUnsupported = argc == 2 && std::strcmp(argv[1], "--allow-unsupported") == 0;
    if (argc != 1 && !allowUnsupported) {
        std::fprintf(stderr, "Usage: clie-hhe-import [--allow-unsupported] < split.zip > rom.bin\n");
        return 2;
    }

#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
        std::fprintf(stderr, "Could not open binary streams for the CLIÉ ROM image.\n");
        return 1;
    }
#endif

    std::vector<uint8_t> archive(clieHheFirmware::maxArchiveSize);
    const size_t size = std::fread(archive.data(), 1, archive.size(), stdin);
    if (std::fgetc(stdin) != EOF || std::ferror(stdin)) {
        std::fprintf(stderr, "Could not read the split ROM ZIP or it exceeds 32 MiB.\n");
        return 1;
    }

    clieHheFirmware::RomImage image;
    std::string error;
    if (!clieHheFirmware::Build(archive.data(), size, image, error, allowUnsupported)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    if (std::fwrite(image.bytes.data(), 1, image.bytes.size(), stdout) != image.bytes.size() ||
        std::fflush(stdout) != 0) {
        std::fprintf(stderr, "Could not write the CLIÉ ROM image.\n");
        return 1;
    }
    return 0;
}
