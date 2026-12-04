#include <fstream>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <cstdlib>

#include "sync/Sha256.h"
#include "treo650_import.h"

namespace {

namespace fs = std::filesystem;

void Require(bool passed, const std::string& message) {
    if (!passed) throw std::runtime_error(message);
}

std::string Hash(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "Output missing");
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                                     std::istreambuf_iterator<char>()};
    return frondSync::Sha256Hex(bytes.data(), bytes.size());
}

struct TemporaryDirectory {
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "frond-native-import-XXXXXX").string();
        const auto* dir = mkdtemp(pattern.data());
        Require(dir != nullptr, "Could not create scratch folder");
        path = dir;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

std::vector<char> Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "Could not read " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}

int main(int argc, char** argv) {
    using treo650Firmware::ImportUpdater;
    try {
        // --extract UPDATER IPL FLASH [any]: write the pair for another test.
        if (argc >= 5 && std::string(argv[1]) == "--extract") {
            const auto error = ImportUpdater(argv[2], argv[3], argv[4], argc == 6 && std::string(argv[5]) == "any");
            Require(error.empty(), error);
            return 0;
        }
        Require(argc == 1 || argc == 5, "Pass GSM ZIP and EXE, then Sprint ZIP and EXE");
        const TemporaryDirectory scratch;
        const auto ipl = (scratch.path / "boot.rom").string();
        const auto flash = (scratch.path / "flash.bin").string();
        const auto junk = (scratch.path / "unrelated.exe").string();
        std::ofstream(junk) << "MZ unrelated updater";
        Require(!ImportUpdater(junk, ipl, flash).empty(), "Accepted an unrelated EXE");
        Require(!fs::exists(ipl) && !fs::exists(flash), "Created output for an unrelated EXE");
        // "Allow unsupported ROMs" still needs an appended cabinet.
        Require(!ImportUpdater(junk, ipl, flash, true).empty(), "Accepted an unrelated EXE as an unsupported updater");
        Require(!fs::exists(ipl) && !fs::exists(flash), "Created output for an unrelated EXE");

        for (int i = 1; i < argc; ++i) {
            const bool gsm = i <= 2;
            const auto error = ImportUpdater(argv[i], ipl, flash);
            Require(error.empty(), error);
            Require(Hash(ipl) == (gsm
                ? "ea2b84a35f4d7b8702cf41fb0d49b82d35e9f29b2d3aa3ef079545cd29fcd4cf"
                : "f4fd1424a43fc6cbd631835f4f31ddab913fb7250eb9827abee30fb5218285f5"),
                "Boot file differs from the reference importer");
            const auto flashHash = gsm
                ? "cbd73b98b7f80969080de75102170b1b4e3fc6ded4d5d9eecdaaeb4c14fcbf77"
                : "6848b16d44973a6ac197988130561ad2586d280142915e21267b3c94da547190";
            Require(Hash(flash) == flashHash, "Flash image differs from the reference importer");
            fs::remove(ipl);
            if (i == 1) {
                Require(!ImportUpdater(argv[i], ipl, flash).empty(), "Overwrote an existing flash image");
                Require(!fs::exists(ipl) && Hash(flash) == flashHash,
                        "Failed import changed existing output or left a new boot file");
            }
            fs::remove(flash);
            // A changed byte in the EXE's DOS stub makes an updater Frond doesn't know: refused, then taken as an
            // unsupported one, which finds the cabinet itself and gives the same pieces.
            if (i == 2 || i == 4) {
                auto bytes = Read(argv[i]);
                Require(bytes.size() > 0x60 && bytes[0] == 'M' && bytes[1] == 'Z', "Expected an EXE");
                bytes[0x50] ^= 0x20;
                const auto changed = (scratch.path / "changed.exe").string();
                std::ofstream(changed, std::ios::binary).write(bytes.data(), std::streamsize(bytes.size()));
                Require(!ImportUpdater(changed, ipl, flash).empty(), "Accepted an unknown updater");
                Require(!fs::exists(ipl) && !fs::exists(flash), "Created output for an unknown updater");
                const auto error = ImportUpdater(changed, ipl, flash, true);
                Require(error.empty(), error);
                Require(Hash(flash) == flashHash, "Unsupported updater flash image differs");
                fs::remove(ipl);
                fs::remove(flash);
                fs::remove(changed);
            }
        }
        std::cout << (argc == 5 ? "Both stock updater ZIPs and EXEs match the reference.\n"
                                : "Unrelated updater rejected without output.\n");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
