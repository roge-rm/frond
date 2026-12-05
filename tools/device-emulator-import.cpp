#include "device_emulator_firmware.h"

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif

namespace {
bool WriteNew(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
#ifdef _WIN32
    const int fd = _wopen(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0600);
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
    if (fd < 0) return false;
    auto* file = fdopen(fd, "wb");
    const bool wrote = file && std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    const int closed = file ? std::fclose(file) : close(fd);
    if (wrote && closed == 0) return true;
    std::error_code error;
    std::filesystem::remove(path, error);
    return false;
}
}

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) {
        std::cerr << "Usage: frond-device-emulator-import INPUT [PROFILE OUTPUT]\n"
                     "List detected profiles or write one selected ROM to a new file.\n";
        return 2;
    }

    std::string error;
    std::vector<const deviceEmulator::ImageProfile*> profiles;
    std::vector<uint8_t> image;
    const bool ok = deviceEmulator::Import(argv[1], [&](const auto& profile, const uint8_t* data, size_t size) {
        profiles.push_back(&profile);
        if (argc == 4 && std::string_view(argv[2]) == profile.id) image.assign(data, data + size);
        return true;
    }, error);
    if (!ok) {
        std::cerr << error << '\n';
        return 1;
    }
    if (argc == 4) {
        if (image.empty()) {
            std::cerr << "The input does not contain the selected profile.\n";
            return 1;
        }
        if (!WriteNew(std::filesystem::u8path(argv[3]), image)) {
            std::cerr << "Could not write the ROM to a new output file.\n";
            return 1;
        }
        return 0;
    }
    for (const auto* profile : profiles)
        std::cout << profile->id << '\t' << profile->width << 'x' << profile->height << '\t' << profile->dpi << " DPI\t"
                  << profile->ramMib << " MiB\t" << profile->sha256 << '\n';
}
