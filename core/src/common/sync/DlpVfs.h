#ifndef FROND_SYNC_DLP_VFS_H
#define FROND_SYNC_DLP_VFS_H

// The DLP calls for memory cards (VFS and Expansion Manager, DLP 1.2 on Palm OS 4 and up), and those the
// device API needs besides DlpClient's. Layouts are from the Palm OS SDK's DLCommon.h. Every count and length from the
// handheld is checked: a reply that doesn't add up is dlpGarbled, never a device code.

#include <cstdint>
#include <string>
#include <vector>

#include "Dlp.h"

namespace frondSync {

// The answer arrived but made no sense, so nobody knows what the handheld did. Below zero like a lost link.
constexpr int dlpGarbled = -2;

enum VfsFunction : uint8_t {
    dlpExpSlotEnumerate = 0x3c,
    dlpExpCardPresent,
    dlpExpCardInfo,
    dlpVfsFileCreate = 0x43,
    dlpVfsFileOpen,
    dlpVfsFileClose,
    dlpVfsFileWrite,
    dlpVfsFileRead,
    dlpVfsFileDelete,
    dlpVfsFileRename,
    dlpVfsFileGetAttributes = 0x4c,
    dlpVfsFileSetAttributes,
    dlpVfsFileGetDate,
    dlpVfsFileSetDate,
    dlpVfsDirCreate,
    dlpVfsDirEntryEnumerate,
    dlpVfsVolumeEnumerate = 0x55,
    dlpVfsVolumeInfo,
    dlpVfsVolumeGetLabel,
    dlpVfsVolumeSize = 0x59,
    dlpVfsFileSize = 0x5c,
};

// Palm OS's own codes from these calls, 0x2a00 up.
enum VfsError : uint16_t {
    vfsErrBadFile = 0x2a03,
    vfsErrFileStillOpen,
    vfsErrFilePermissionDenied,
    vfsErrFileAlreadyExists,
    vfsErrFileEof,
    vfsErrFileNotFound,
    vfsErrBadVolume,
    vfsErrVolumeStillMounted,
    vfsErrNoFileSystem,
    vfsErrBadData,
    vfsErrDirNotEmpty,
    vfsErrBadName,
    vfsErrVolumeFull,
    vfsErrUnimplemented,
    vfsErrNotADirectory,
    vfsErrIsADirectory,
    vfsErrDirectoryNotFound,
    vfsErrNameShortened,
};

enum : uint32_t {
    vfsAttrReadOnly = 1, vfsAttrHidden = 2, vfsAttrSystem = 4, vfsAttrLabel = 8, vfsAttrFolder = 0x10, vfsAttrArchive = 0x20,
};
enum : uint16_t { vfsModeRead = 2, vfsModeReadWrite = 7 };  // both exclusive when 1 is set
enum : uint16_t { vfsDateCreated = 1, vfsDateModified = 2 };
constexpr uint32_t vfsIteratorStart = 0, vfsIteratorStop = 0xffffffff;

struct VfsEntry {
    uint32_t attributes{0};
    std::string name;  // the handheld's encoding
};

struct VfsVolumeInfo {
    uint32_t attributes{0};  // 2 read-only, 4 hidden
    uint32_t fsType{0}, fsCreator{0}, mountClass{0}, mediaType{0};
    uint16_t slotLibrary{0}, slot{0};
};

struct DbChange {
    uint32_t created{0}, modified{0}, backedUp{0};  // 0 leaves it
    std::string name{};                             // empty leaves it
};

// Each answers 0, the handheld's code, or below zero for a lost link or dlpGarbled.
class DlpVfs {
   public:
    // timeoutMs is for the second message of a file read or write.
    DlpVfs(DlpClient& dlp, PacketLink& link, int timeoutMs) : dlp(dlp), link(link), timeoutMs(timeoutMs) {}

    int SetDbInfo(uint8_t handle, const DbChange& change);
    // Like DlpClient::ReadCardInfo, but takes the T|X's answer, which has a wrong card number.
    int Memory(uint8_t card, DlpCardInfo& out);

    int CardStrings(uint16_t slot, std::vector<std::string>& out);
    int Slots(std::vector<uint16_t>& out);
    int Volumes(std::vector<uint16_t>& out);
    int Info(uint16_t volume, VfsVolumeInfo& out);
    int Label(uint16_t volume, std::string& out);
    int Size(uint16_t volume, uint32_t& used, uint32_t& total);

    int Create(uint16_t volume, const std::string& path);
    int Open(uint16_t volume, uint16_t mode, const std::string& path, uint32_t& file);
    int Close(uint32_t file);
    int Delete(uint16_t volume, const std::string& path);
    // name is the new name alone: a file can't be moved to another folder.
    int Rename(uint16_t volume, const std::string& path, const std::string& name);
    int MakeFolder(uint16_t volume, const std::string& path);
    int Attributes(uint32_t file, uint32_t& out);
    int SetAttributes(uint32_t file, uint32_t attributes);
    int Date(uint32_t file, uint16_t which, uint32_t& palm);
    int SetDate(uint32_t file, uint16_t which, uint32_t palm);
    int FileSize(uint32_t file, uint32_t& out);
    // Up to size bytes from the file's position, fewer at its end.
    int Read(uint32_t file, uint32_t size, Bytes& out);
    int Write(uint32_t file, const uint8_t* data, size_t size);
    // One reply's worth of a folder. iterator goes in and comes back, vfsIteratorStop after the last entry.
    int List(uint32_t folder, uint32_t& iterator, uint32_t bufferBytes, std::vector<VfsEntry>& out);

   private:
    int Ask(uint8_t function, const Bytes& request, Bytes& answer, size_t least);
    int Do(uint8_t function, const Bytes& request);
    int Refs(uint8_t function, std::vector<uint16_t>& out);
    int Number(uint8_t function, uint32_t file, uint32_t& out);
    DlpClient& dlp;
    PacketLink& link;
    const int timeoutMs;
};

}  // namespace frondSync

#endif
