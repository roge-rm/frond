#ifndef FROND_SYNCE_RAPI_H
#define FROND_SYNCE_RAPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FrondRapi FrondRapi;

typedef struct {
    void* context;
    // Reads exactly size bytes within the timeout. Closes on failure.
    bool (*read)(void*, void* data, size_t size, int timeoutMs);
    bool (*write)(void*, const void* data, size_t size);
    void (*close)(void*);
} FrondRapiStream;

FrondRapi* FrondRapiOpen(FrondRapiStream stream);
// A RAPI 1 client, for handhelds before Windows Mobile 5. The caller knows which version the handheld speaks.
// Provision, SyncStart, SyncResume and SyncPause return false on it without sending anything. FrondRapiError
// is the handheld's error, or an HRESULT when it couldn't run the command, and 0 after a call that worked.
FrondRapi* FrondRapiOpenLegacy(FrondRapiStream stream);
bool FrondRapiIsLegacy(const FrondRapi* client);
void FrondRapiClose(FrondRapi* client);
bool FrondRapiReady(FrondRapi* client);
bool FrondRapiConnected(const FrondRapi* client);
uint32_t FrondRapiError(FrondRapi* client);
bool FrondRapiProvision(FrondRapi* client, const uint16_t* config, uint16_t* reply, size_t capacity);
// result is the device's return value: an HRESULT for CeSyncStart, a BOOL for CeStartReplication.
bool FrondRapiSyncStart(FrondRapi* client, const uint16_t* params, uint32_t* result);
bool FrondRapiStartReplication(FrondRapi* client, uint32_t* result);
bool FrondRapiSyncResume(FrondRapi* client, uint32_t* result);
bool FrondRapiSyncPause(FrondRapi* client, uint32_t* result);
// Registry calls return the device's Win32 error, 0 on success. key is an open key or a root
// such as 0x80000002 (HKEY_LOCAL_MACHINE). size is the buffer size in, the value's size out.
uint32_t FrondRapiRegOpenKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result);
uint32_t FrondRapiRegQueryValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t* type, void* data,
                                uint32_t* size);
uint32_t FrondRapiRegCloseKey(FrondRapi* client, uint32_t key);
// Opens a key, or makes it when it isn't there, and sets a value. Only RAPI 1: the others get error 50.
uint32_t FrondRapiRegCreateKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result);
uint32_t FrondRapiRegSetValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t type, const void* data,
                              uint32_t size);
uint32_t FrondRapiOpenFile(FrondRapi* client, const uint16_t* path);
bool FrondRapiRead(FrondRapi* client, uint32_t handle, void* data, uint32_t capacity, uint32_t* count);
bool FrondRapiMakeDirectory(FrondRapi* client, const uint16_t* path);
bool FrondRapiMove(FrondRapi* client, const uint16_t* source, const uint16_t* destination);
// Fills path with one of the device's own folders, such as 5 (CSIDL_PERSONAL) for its documents.
// capacity counts characters, the ending zero included. False when it refuses or has none.
bool FrondRapiSpecialFolder(FrondRapi* client, uint32_t folder, uint16_t* path, size_t capacity);
typedef bool (*FrondRapiEntry)(void* context, const uint16_t* name, size_t length, uint32_t attributes, uint64_t size);
bool FrondRapiList(FrondRapi* client, const uint16_t* pattern, FrondRapiEntry entry, void* context);
uint32_t FrondRapiReplace(FrondRapi* client, const uint16_t* path);
uint32_t FrondRapiCreate(FrondRapi* client, const uint16_t* path);
uint32_t FrondRapiCreateHidden(FrondRapi* client, const uint16_t* path);
bool FrondRapiWrite(FrondRapi* client, uint32_t handle, const void* data, uint32_t size);
bool FrondRapiCloseFile(FrondRapi* client, uint32_t handle);
bool FrondRapiRemove(FrondRapi* client, const uint16_t* path);
bool FrondRapiRun(FrondRapi* client, const uint16_t* path, const uint16_t* args);

// From here on a call that could change the handheld isn't sent and fails with error 5.
void FrondRapiSetReadOnly(FrondRapi* client);
// Whether a request, from its command on, is one of those that still go.
bool FrondRapiOnlyReads(bool legacy, const uint8_t* request, size_t size);
typedef struct {
    uint32_t major, minor, build;
} FrondRapiVersion;
bool FrondRapiGetVersion(FrondRapi* client, FrondRapiVersion* version);
// FrondRapiList with each file's last write time. Times are FILETIMEs, 100 ns since 1601 in UTC, 0 for none.
typedef bool (*FrondRapiTimedEntry)(void* context, const uint16_t* name, size_t length, uint32_t attributes,
                                    uint64_t size, uint64_t written);
bool FrondRapiListTimes(FrondRapi* client, const uint16_t* pattern, FrondRapiTimedEntry entry, void* context);
typedef struct {
    uint64_t created, accessed, written;
} FrondRapiTimes;
bool FrondRapiGetFileTimes(FrondRapi* client, uint32_t handle, FrondRapiTimes* times);
// Opens a file that's there for FrondRapiGetFileTimes and FrondRapiSetWriteTime.
uint32_t FrondRapiOpenForTimes(FrondRapi* client, const uint16_t* path);
bool FrondRapiSetWriteTime(FrondRapi* client, uint32_t handle, uint64_t written);
// The internal storage, in bytes.
bool FrondRapiGetStore(FrondRapi* client, uint32_t* total, uint32_t* available);
// The storage a folder is on, such as a card. RAPI 1 can't tell: error 50.
bool FrondRapiGetDiskSpace(FrondRapi* client, const uint16_t* folder, uint64_t* total, uint64_t* available);
bool FrondRapiGetAttributes(FrondRapi* client, const uint16_t* path, uint32_t* attributes);
bool FrondRapiSetAttributes(FrondRapi* client, const uint16_t* path, uint32_t attributes);
bool FrondRapiRemoveDirectory(FrondRapi* client, const uint16_t* path);
// One write, which may take less than size when the storage is full.
bool FrondRapiWritePart(FrondRapi* client, uint32_t handle, const void* data, uint32_t size, uint32_t* written);

#ifdef __cplusplus
}
#endif

#endif
