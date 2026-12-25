#ifndef FROND_LIFEDRIVE_IMPORT_H
#define FROND_LIFEDRIVE_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lifeDriveFirmware {

constexpr size_t norBytes = 1u << 20;
constexpr uint64_t driveSectors = 7997375, driveBytes = driveSectors * 512;

// The Microdrive of a new machine. Everything between the pieces is zero.
struct DrivePiece {
    uint64_t offset;
    std::vector<uint8_t> bytes;
};

// The stock LifeDrive 2.0 updater, as an EXE or as the ZIP it came in.
bool IsStockUpdater(const uint8_t* bytes, size_t size);
bool UpdaterSize(size_t size);
// Says whether an updater holds a LifeDrive ROM (halID aTuX). It unpacks the whole updater.
bool IsUpdater(const uint8_t* bytes, size_t size);
// Makes the boot flash and the drive of a new machine. Returns an error message on failure.
std::string MakeMachine(const uint8_t* bytes, size_t size, std::vector<uint8_t>& nor, std::vector<DrivePiece>& drive);

// A boot flash made from an updater, from the machine's saved session too.
bool IsNor(const uint8_t* bytes, size_t size);
// The first sector of a drive with the LifeDrive's three partitions.
bool IsPartitionTable(const uint8_t* sector, size_t size);

}

#endif
