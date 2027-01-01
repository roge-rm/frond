//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _VIRTUAL_SD_H_
#define _VIRTUAL_SD_H_

#include <cstddef>
#include <cstdint>
#include <vector>

class CardBacking;
struct VSD;
typedef struct VSD VSD;

enum SdReplyType {
    SdReplyNone,
    SdReply48bits,         // R1/R5/R6/R7 (CRC), R3/R4 (no CRC)
    SdReply48bitsAndBusy,  // R1b
    SdReply136bits,        // R2
};

enum SdDataReplyType {
    SdDataOk,
    SdDataErrWrongBlockSize,
    SdDataErrWrongCurrentState,
    SdDataErrBackingStore,
};

typedef bool (*SdSectorR)(uint32_t secNum, void *buf);
typedef bool (*SdSectorW)(uint32_t secNum, const void *buf);

struct VSD *vsdInit(SdSectorR, SdSectorW, uint32_t nSec, bool supportsLegacyMmc = false);
VSD* vsdInit(CardBacking& backing, bool supportsLegacyMmc = false);
void vsdReset(struct VSD *vsd, uint32_t nSec);
void vsdSetInitializationPolls(VSD* vsd, uint8_t polls);
void vsdEnableSwitchStatus(VSD* vsd);
void vsdSetWriteProtect(struct VSD *vsd, bool on);
void vsdSetNoLock(struct VSD *vsd, bool on);  // A card without the password lock commands.
void vsdSetLegacyMmc(VSD* vsd, bool enabled);
bool vsdLegacyMmc(const VSD* vsd);
// A rejected write reports WP_VIOLATION in R1 and has no data phase.
inline bool vsdWriteRejected(uint8_t command, const uint8_t* reply) {
    return (command == 24 || command == 25) && (reply[1] & 4);
}
// Card supply switched off: the card forgets its bus state and starts idle when powered again.
void vsdPowerOff(struct VSD *vsd);

enum SdReplyType vsdCommand(struct VSD *vsd, uint8_t command, uint32_t param,
                            void *replyOut /* should be big enough for any reply */);
bool vsdIsCardBusy(struct VSD *vsd);
bool vsdStopTransfer(VSD* vsd);
enum SdDataReplyType vsdDataXferBlockToCard(struct VSD *vsd, const void *data, uint32_t blockSz);
enum SdDataReplyType vsdDataXferBlockFromCard(struct VSD *vsd, void *data, uint32_t blockSz);

// The card's state for a machine state (machine_state_archive.h), in a layout of its own. Load leaves the
// card as it was and returns false for another card size or a state the card can't be in.
void vsdMachineSave(struct VSD *vsd, std::vector<uint8_t> &out);
bool vsdMachineLoad(struct VSD *vsd, const uint8_t *data, size_t size);

// The first 15 bytes of the CSD and CID for the SPI front end.
void vsdSDSCGeometry(uint32_t sectors, uint8_t* reply);
void vsdSDIdentity(uint8_t* reply);

// util
uint8_t vsdCRC7(uint8_t *data, uint32_t sz);

template <typename T>
void vsdSave(struct VSD *vsd, T &savestate);

template <typename T>
void vsdLoad(struct VSD *vsd, T &loader);

#endif
