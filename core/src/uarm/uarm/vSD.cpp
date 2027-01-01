//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "vSD.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "../cputil.h"
#include "CardBacking.h"
#include "machine_state_archive.h"
#include "memory_buffer.h"
#include "sd_log_limit.h"
#include "savestate/savestateAll.h"

constexpr uint32_t sdStateVersion = 2;
constexpr uint32_t mmcStateVersion = 3;

// this is not and will never be a full SD card emulator, deal with it!

enum RejectReason {
    InvalidInCurrentState,
    UnacceptableParam,
    UnknownCommand,
};

enum State : uint8_t {  // matches and must match SD spec (v2 spec page 67 has the table)
    StateIdle,
    StateReady,
    StateIdent,
    StateStby,
    StateTran,
    StateData,
    StateRcv,
    StatePrg,
    StateDis,
};

struct VSD {
    SdSectorR secR;
    SdSectorW secW;
    CardBacking* backing;
    uint32_t nSec;
    enum State state;
    uint8_t busyCount;

    uint16_t rca;

    bool hcCard;
    bool supportsLegacyMmc;
    bool legacyMmc;
    bool switchStatus;
    bool noLock;          // The card has no password lock (command class 7).
    bool writeProtected;  // The host card descriptor owns this switch.
    bool acmdShift;
    bool reportAcmdNext;
    bool illegalPending;  // ILLEGAL_COMMAND goes out in the next response (spec 4.10.1)
    bool illegalReport;   // this command's status carries it; not saved
    bool eraseHaveStart, eraseHaveEnd;
    uint32_t eraseStart, eraseEnd;

    uint8_t initWaitLeft, initializationPolls;
    uint32_t prevAcmd41Param;

    uint8_t curBuf[64];
    bool wideBus;
    uint32_t curSec;
    uint16_t curBufLen;
    bool bufIsData;
    bool bufContinuous;

    bool haveExpectedNumBlocks;
    uint32_t numBlocksExpected;

    SdLogLimit rejectLog;  // not saved

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        uint8_t state8 = static_cast<uint8_t>(state);

        chunkHelper.Do32(nSec)
            .Do(typename T::Pack8() << state8 << busyCount << initWaitLeft)
            .Do(typename T::Pack16() << rca << curBufLen)
            .Do(typename T::BoolPack() << hcCard << acmdShift << reportAcmdNext << bufIsData
                                       << bufContinuous << haveExpectedNumBlocks)
            .Do32(nSec)
            .Do32(prevAcmd41Param)
            .Do32(curSec)
            .Do32(numBlocksExpected)
            .DoBuffer(curBuf, 8);
        if (version >= 1) chunkHelper.Do(typename T::BoolPack() << wideBus).DoBuffer(curBuf + 8, 56);
        else { wideBus = false; memset(curBuf + 8, 0, 56); }
        if (version >= 2)
            chunkHelper.Do(typename T::BoolPack() << illegalPending << eraseHaveStart << eraseHaveEnd)
                .Do32(eraseStart)
                .Do32(eraseEnd);
        else {
            illegalPending = eraseHaveStart = eraseHaveEnd = false;
            eraseStart = eraseEnd = 0;
        }

        if (version >= mmcStateVersion) chunkHelper.DoBool(legacyMmc);
        else legacyMmc = false;

        state = static_cast<State>(state8);
    }
};

static bool readSector(VSD* card, uint32_t sector, void* data) {
    return card->backing ? card->backing->Read(uint64_t(sector) * 512, 512, data) : card->secR(sector, data);
}

// An MMC card past 1 GiB has 1024-byte blocks. The driver picks 512 or 1024 with CMD16, and the
// length stays in curBufLen until the next one.
static bool wideBlocks(const VSD* card) { return card->legacyMmc && card->nSec > 2097152; }
static uint16_t dataLength(const VSD* card) {
    return wideBlocks(card) && card->bufIsData && card->curBufLen == 1024 ? 1024 : 512;
}
static bool writeSector(VSD* card, uint32_t sector, const void* data) {
    return card->backing ? card->backing->Write(uint64_t(sector) * 512, 512, data) : card->secW(sector, data);
}

bool vsdIsCardBusy(struct VSD *vsd) {
    if (!vsd->busyCount) return false;
    vsd->busyCount--;
    return true;
}

bool vsdStopTransfer(VSD* vsd) {
    if (vsd->state != StateData && vsd->state != StateRcv) return false;
    vsd->state = StateTran;
    return true;
}

static void vsdCardReset(struct VSD *vsd) {
    vsd->acmdShift = false;
    vsd->wideBus = false;
    vsd->rca = 0;
    vsd->reportAcmdNext = false;
    vsd->illegalPending = false;
    vsd->eraseHaveStart = vsd->eraseHaveEnd = false;
    vsd->state = StateIdle;
    vsd->prevAcmd41Param = 0;
    vsd->initWaitLeft = vsd->initializationPolls;
    if (vsd->legacyMmc) {
        vsd->haveExpectedNumBlocks = false;
        vsd->numBlocksExpected = 0;
    }
}

static uint32_t vsdCalcR1resp(struct VSD *vsd, uint32_t r1bicBits, uint32_t r1orrBits) {
    uint32_t r1 = 0x0100;  // ready for data...

    r1 |= ((uint32_t)vsd->state) << 9;
    if (vsd->acmdShift || vsd->reportAcmdNext) r1 |= 1 << 5;
    vsd->reportAcmdNext = false;
    if (vsd->illegalReport) r1 |= 1UL << 22;

    /// XXX: "ready for data" bit 8?

    r1 &= ~r1bicBits;
    r1 |= r1orrBits;

    return r1;
}

static enum SdReplyType vsdPrepareR6resp(struct VSD *vsd, uint8_t cmd, uint8_t *reply) {
    uint32_t r1 = vsdCalcR1resp(vsd, 0, 0);

    reply[0] = cmd;
    reply[1] = vsd->rca >> 8;
    reply[2] = vsd->rca;
    reply[3] = (((r1 >> 22) & 3) << 6) | (((r1 >> 19) & 1) << 5) | ((r1 >> 8) & 0x1f);
    reply[4] = r1;

    return SdReply48bits;
}

static enum SdReplyType vsdPrepareR1resp(struct VSD *vsd, uint8_t cmd, uint8_t *reply,
                                         uint32_t r1bicBits, uint32_t r1orrBits) {
    uint32_t r1 = vsdCalcR1resp(vsd, r1bicBits, r1orrBits);

    reply[0] = cmd;
    reply[1] = r1 >> 24;
    reply[2] = r1 >> 16;
    reply[3] = r1 >> 8;
    reply[4] = r1;

    return SdReply48bits;
}

static enum SdReplyType vsdRejectCmd(struct VSD *vsd, uint8_t cmd, uint32_t param, uint8_t *reply,
                                     enum RejectReason why, bool wasAcmd) {
    uint32_t r1orr = 1UL << 19;  // generic error

    bool log = sdLogAllow(&vsd->rejectLog, "vSD", "rejected commands");

    if (log) fprintf(stderr, "Rejecting %sCMD%u(0x%08lx)\n", wasAcmd ? "A" : "", cmd, (unsigned long)param);

    switch (why) {
        case InvalidInCurrentState:
            // An illegal command gets no response and leaves the state alone (SD physical
            // layer 2.00, 4.6.1). The host sees a response timeout.
            if (log) fprintf(stderr, " -> invalid in current state %u\n", vsd->state);
            vsd->illegalPending = true;
            return SdReplyNone;

        case UnacceptableParam:
            if (log) fprintf(stderr, " -> parameter is unacceptable\n");
            r1orr = 1UL << 31;
            break;

        case UnknownCommand:
            if (log) fprintf(stderr, " -> unknown command\n");
            vsd->illegalPending = true;
            return SdReplyNone;

        default:
            if (log) fprintf(stderr, " -> some other reason\n");
            break;
    }

    return vsdPrepareR1resp(vsd, cmd, reply, 0, r1orr);
}

void vsdSDSCGeometry(uint32_t nSec, uint8_t* reply) {
    uint32_t cSizeMult, cSize, blLen, nShift = 0, sectorSize = 31;  // why not?;

    // we need to sort out how to represent the card size. first fit in C_SIZE and get minimum
    // needed shift amount, round up as needed
    while (nSec > 0x1000 || nShift < 2) {
        if (nSec & 1)  // round up
            nSec++;

        nSec >>= 1;
        nShift++;
    }
    cSize = nSec - 1;
    // then allocate the shift bits as needed
    nShift -= 2;  // part of formula
    cSizeMult = nShift > 7 ? 7 : nShift;
    nShift -= cSizeMult;
    if (nShift > 1) {
        fprintf(stderr, "card too big to be a CSD v1 card\n");
        cSize = 0;
    }
    nShift += 9;  // 512B is the base unit
    blLen = nShift;

    // now we can produce a CSD reg
    reply[0] = 0x00;
    reply[1] = 0x0e;                  // TAAC
    reply[2] = 0x00;                  // NSAC
    reply[3] = 0x5A;                  // TRAN_SPEED
    reply[4] = 0x5B;                  // CCC[4..11]
    reply[5] = blLen | 0x50;          // CCC[0..3], READ_BL_LEN
    reply[6] = (cSize >> 10) | 0x80;  // READ_BL_PARTIAL(1), WRITE_BLK_MISALIGN, READ_BLK_MISALIGN,
                                      // DSR_IMP, RESERVED, C_SIZE[10..11]
    reply[7] = cSize >> 2;            // C_SIZE[2..9]
    reply[8] = (cSize << 6) | 0x2D;   // C_SIZE[0..1], VDD_R_CURR_MIN (35mA), VDD_R_CURR_MAX(45mA)
    reply[9] =
        (cSizeMult >> 1) | 0xD8;  // VDD_W_CURR_MIN (60mA), VDD_W_CURR_MAX(80mA), C_SIZE_MULT[1..2]
    reply[10] =
        (sectorSize >> 1) + (cSizeMult << 7);  // C_SIZE_MULT[0], ERASE_BLK_EN, SECTOR_SIZE[1..7]
    reply[11] = sectorSize << 7;               // SECTOR_SIZE[0], WP_GRP_SIZE
    reply[12] = (blLen >> 2) | 8;  // WP_GRP_ENABLE, RESERVED, R2W_FACTOR(2), WRITE_BL_LEN[2..3]
    reply[13] = blLen << 6;        // WRITE_BL_LEN[0..1], WRITE_BL_PARTIAL, RESERVED
    reply[14] = 0x00;  // FILE_FORMAT_GRP, COPY, PERM_WRITE_PROTECT, TMP_WRITE_PROTECT, FILE_FORMAT,
                       // RESERVED
}

static void vsdGetCsdV2(struct VSD *vsd, uint8_t *reply) {
    uint32_t cSize = (vsd->nSec + 1023) / 1024 - 1;  // convert to unit of 512K, sub 1 as per spec
    uint32_t writeBlLen = 9 /* hardwired in SDHC */, sectorSize = 31;  // why not?

    reply[0] = 0x40;  // CSD v2
    reply[1] = 0x0e;  // TAAC
    reply[2] = 0x00;  // NSAC
    reply[3] = 0x5A;  // TRAN_SPEED
    reply[4] = 0x5B;  // CCC[4..11]
    reply[5] = 0x59;  // CCC[0..3], READ_BL_LEN
    reply[6] =
        0x00;  // READ_BL_PARTIAL, WRITE_BLK_MISALIGN, READ_BLK_MISALIGN, DSR_IMP, RESERVED[2..5]
    reply[7] = cSize >> 16;             // RESERVED[0..1], C_SIZE[16..21]
    reply[8] = cSize >> 8;              // C_SIZE[8..15]
    reply[9] = cSize;                   // C_SIZE[0..7]
    reply[10] = sectorSize >> 1;        // RESERVED, ERASE_BLK_EN, SECTOR_SIZE[1..7]
    reply[11] = sectorSize << 7;        // SECTOR_SIZE[0], WP_GRP_SIZE
    reply[12] = (writeBlLen >> 2) | 8;  // WP_GRP_ENABLE, RESERVED, R2W_FACTOR(2),
                                        // WRITE_BL_LEN[2..3]
    reply[13] = writeBlLen << 6;        // WRITE_BL_LEN[0..1], WRITE_BL_PARTIAL, RESERVED
    reply[14] = 0x00;  // FILE_FORMAT_GRP, COPY, PERM_WRITE_PROTECT, TMP_WRITE_PROTECT, FILE_FORMAT,
                       // RESERVED
}

static void vsdGetCsd(struct VSD *vsd, uint8_t *reply) {
    if (vsd->hcCard)
        vsdGetCsdV2(vsd, reply);
    else
        vsdSDSCGeometry(vsd->nSec, reply);
    if (vsd->legacyMmc) {
        reply[0] = 0x4c;  // MMC CSD structure 1, system specification 3.x
        reply[3] = 0x2a;  // 20 MHz
        reply[10] &= 0x80;  // Single-block erase groups
        reply[11] = 0;
    }
    if (vsd->noLock) reply[4] &= ~0x08;
    if (vsd->writeProtected) reply[14] |= 0x10;  // TMP_WRITE_PROTECT
}

void vsdSDIdentity(uint8_t* reply) {
    reply[0] = 'D';  // MID
    reply[1] = 'G';  // OID
    reply[2] = 'r';
    reply[3] = ' ';  // PNM
    reply[4] = 'v';
    reply[5] = 'S';
    reply[6] = 'D';
    reply[7] = ' ';
    reply[8] = 32;     // PRV
    reply[9] = 0x00;  // PSN
    reply[10] = 0x00;
    reply[11] = 0x4A;
    reply[12] = 0xEC;
    reply[13] = 3;   // MDT.month = march
    reply[14] = 20;  // MDT.year = 2020
}

enum SdReplyType vsdCommand(struct VSD *vsd, uint8_t cmd, uint32_t param,
                            void *replyOut /* should be big enough for any reply */) {
    bool replNeedsCrc = true, wasAcmd = vsd->acmdShift;
    uint8_t *reply = (uint8_t *)replyOut;
    enum SdReplyType replTyp;

    // A valid command clears ILLEGAL_COMMAND whatever its response type (spec 4.10.1, B);
    // it is reported in that command's status if it has one.
    vsd->illegalReport = vsd->illegalPending;
    vsd->illegalPending = false;
    vsd->acmdShift = false;
    reply[0] = cmd;

    switch (cmd) {
        case 0:
            vsdCardReset(vsd);
            replTyp = SdReplyNone;
            break;

        case 1:  // MMC SEND_OP_COND
            if (!vsd->legacyMmc) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnknownCommand, wasAcmd);
                break;
            }
            if (vsd->state != StateIdle && vsd->state != StateReady) return SdReplyNone;
            reply[0] = 0x3f;
            reply[1] = 0;
            reply[2] = 0xff;
            reply[3] = 0x80;
            reply[4] = 0;
            reply[5] = 0xff;
            if (param & 0x00ff8000) {
                if (vsd->initWaitLeft) --vsd->initWaitLeft;
                else vsd->state = StateReady;
            }
            if (vsd->state == StateReady) reply[1] |= 0x80;
            return SdReply48bits;

        case 2:
            if (vsd->state != StateReady) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD2 */);
                break;
            }
            vsd->state = StateIdent;
            goto send_cid;

        case 10:
            if (vsd->state != StateStby) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD10 */);
                break;
            }

        send_cid:
            reply[0] = cmd;
            vsdSDIdentity(reply + 1);
            if (vsd->legacyMmc) {
                reply[0] = 0x3f;
                reply[14] = 0;     // MMC PSN is a full 32 bits
                reply[15] = 0x38;  // March 2005, years since 1997
            }
            replTyp = SdReply136bits;
            break;

        case 3:
            if (vsd->state != StateIdent && vsd->state != StateStby) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD3 */);
                break;
            }
            if (vsd->legacyMmc) {
                const uint16_t address = param >> 16;
                if (!address) return SdReplyNone;
                vsd->rca = address;
                vsd->state = StateStby;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            } else {
                vsd->state = StateStby;
                vsd->rca = 3;
                replTyp = vsdPrepareR6resp(vsd, cmd, reply);
            }
            break;

        case 6:
            if (wasAcmd) {
                if (vsd->state != StateTran)
                    replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
                else if ((param & 3) != 0 && (param & 3) != 2)
                    replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
                else {
                    vsd->wideBus = (param & 3) == 2;
                    replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
                }
            } else if (vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (vsd->switchStatus && !vsd->legacyMmc) {
                memset(vsd->curBuf, 0, sizeof(vsd->curBuf));
                vsd->curBuf[1] = 100;  // Maximum current, in mA.
                for (unsigned group = 0; group < 6; ++group) {
                    vsd->curBuf[13 - group * 2] = 1;  // Only function zero is supported.
                    const unsigned requested = (param >> (4 * group)) & 15;
                    if (requested && requested != 15)
                        vsd->curBuf[16 - group / 2] |= 15u << (4 * (group & 1));
                }
                vsd->curBufLen = 64;
                vsd->bufIsData = false;
                vsd->state = StateData;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            } else {
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 1u << 22);
            }
            break;

        case 7:
            if (vsd->state == StateStby && vsd->rca == (param >> 16)) {  // were we addressed
                vsd->state = StateTran;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
                if (replTyp == SdReply48bits) replTyp = SdReply48bitsAndBusy;
            } else if ((vsd->state == StateStby || vsd->state == StateTran ||
                        vsd->state == StateData || vsd->state == StatePrg) &&
                       vsd->rca != (param >> 16)) {  // we were not addressed
                // Deselect: the card goes to stand-by and does not answer (RCA 0 or another card's).
                vsd->state = StateStby;
                replTyp = SdReplyNone;
            } else
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD7 */);
            break;

        case 8:
            if (vsd->legacyMmc) return SdReplyNone;  // No EXT_CSD before MMC v4
            if (vsd->state != StateIdle) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD8 */);
                break;
            }
            if ((param & 0xffffff00ul) != 0x100) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam,
                                       false /* there is no ACMD8 */);
                break;
            }
            reply[0] = cmd;
            reply[1] = 0;
            reply[2] = 0;
            reply[3] = 1;
            reply[4] = param & 0xff;
            replTyp = SdReply48bits;
            break;

        case 9:
            if (vsd->state != StateStby) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD9 */);
                break;
            }
            reply[0] = cmd;
            vsdGetCsd(vsd, reply + 1);
            replTyp = SdReply136bits;
            break;

        case 12:
            if (!vsdStopTransfer(vsd))
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, false);
            else
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            break;

        case 13:
            if (wasAcmd) {
                if (vsd->state != StateTran)
                    replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
                else {
                    memset(vsd->curBuf, 0, sizeof(vsd->curBuf));
                    vsd->curBuf[0] = vsd->wideBus ? 0x80 : 0;
                    // Unclassified speed; 16 KiB allocation units, no protected area.
                    vsd->curBuf[10] = 0x10;
                    vsd->curBufLen = 64; vsd->bufIsData = false; vsd->state = StateData;
                    replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
                }
            } else if (vsd->state != StateStby && vsd->state != StateTran &&
                     vsd->state != StateData && vsd->state != StateRcv && vsd->state != StatePrg &&
                     vsd->state != StateDis)
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            else
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            break;

        case 16:
            if (wasAcmd) {
                // ACMD16 exists but we do not know what it does
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (wideBlocks(vsd) && (param == 512 || param == 1024)) {
                vsd->bufIsData = true;
                vsd->curBufLen = param;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            } else if (param != 512) {
                fprintf(stderr, "WE ONLY SUPPORT 512-byte xfers for vSD\n");
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
            } else {
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 17:
            vsd->haveExpectedNumBlocks = false;
            // fallthrough
        case 18:
            if (wasAcmd) {
                // ACMD17/AMCD18 exist but we do not know what it does
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (!vsd->hcCard &&
                       (param % 512)) {  // param must be a multiple of 512b for non-HC card

                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
            } else {
                if (!vsd->hcCard) param /= 512;

                vsd->curSec = param;
                vsd->state = StateData;
                vsd->bufIsData = true;
                vsd->bufContinuous = (cmd == 18);
                vsd->curBufLen = dataLength(vsd);
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 23:  // set block count

            if (vsd->state != StateTran) {  // CMD23 and ACMD23 both require TRAN state

                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (wasAcmd) {  // ACMD23

                // we do not do any erasing as this is permitted. but we accept the command
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            } else {  // CMD23

                vsd->haveExpectedNumBlocks = !!param;
                vsd->numBlocksExpected = param;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 24:
            vsd->haveExpectedNumBlocks = false;
            // fallthrough
        case 25:
            if (wasAcmd) {
                // ACMD24/AMCD25 exist but we do not know what it does
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (!vsd->hcCard &&
                       (param % 512)) {  // param must be a multiple of 512b for non-HC card

                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
            } else if (vsd->writeProtected) {
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 1u << 26);  // WP_VIOLATION
            } else {
                if (!vsd->hcCard) param /= 512;

                vsd->curSec = param;
                vsd->state = StateRcv;
                vsd->bufIsData = true;
                vsd->bufContinuous = (cmd == 25);
                vsd->curBufLen = dataLength(vsd);
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 28:  // write protect: no protection is modelled, so these only answer
        case 29:
        case 30:
            if (wasAcmd || vsd->state != StateTran)
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            else
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            break;

        case 32:  // SD erase start and end
        case 33:
        case 35:  // MMC erase group start and end
        case 36:
            if ((cmd >= 35) != vsd->legacyMmc) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnknownCommand, wasAcmd);
                break;
            }
            if (wasAcmd || vsd->state != StateTran)
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            else if (!vsd->hcCard && (param % 512))
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
            else {
                uint32_t sec = vsd->hcCard ? param : param / 512;
                if (cmd == 32 || cmd == 35) {
                    vsd->eraseStart = sec;
                    vsd->eraseHaveStart = true;
                } else {
                    vsd->eraseEnd = sec;
                    vsd->eraseHaveEnd = true;
                }
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 38:  // erase: sectors read back as zero (SCR DATA_STAT_AFTER_ERASE is 0); never busy
            if (wasAcmd || vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            } else if (!vsd->eraseHaveStart || !vsd->eraseHaveEnd || vsd->eraseStart > vsd->eraseEnd) {
                vsd->eraseHaveStart = vsd->eraseHaveEnd = false;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 1UL << 28);  // ERASE_SEQ_ERROR
            } else if (vsd->writeProtected) {
                vsd->eraseHaveStart = vsd->eraseHaveEnd = false;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 1u << 26);  // WP_VIOLATION
            } else {
                uint8_t zero[512];
                uint32_t sec, last = vsd->eraseEnd;
                bool ok = true;

                memset(zero, 0, sizeof(zero));
                if (last >= vsd->nSec) last = vsd->nSec - 1;
                for (sec = vsd->eraseStart; ok && sec <= last && sec < vsd->nSec; sec++)
                    ok = writeSector(vsd, sec, zero);
                vsd->eraseHaveStart = vsd->eraseHaveEnd = false;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, ok ? 0 : 1UL << 19);
            }
            break;

        case 41:
            if (!wasAcmd) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnknownCommand, wasAcmd);
                break;
            }
            if (vsd->state != StateIdle) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
                break;
            }
            reply[0] = 0x3f;
            reply[1] = 0x00;  // ocr reg: 0
            reply[2] = 0xff;  // ocr reg: 2.8 - 3.6V
            reply[3] = 0x80;  // ocr reg: 2.7 - 2.8V
            reply[4] = 0x00;  // ocr reg: 0
            reply[5] = 0xff;
            replNeedsCrc = false;

            replTyp = SdReply48bits;
            vsd->reportAcmdNext = true;
            if (!(param & 0x00FFFFFFul)) {  // inquiry command

                if (vsd->prevAcmd41Param) {  // inqury not first ??

                    replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
                    break;
                } else {  // repy to inquiry

                    // data already properly in reply[]
                }
            } else {
                if (!vsd->prevAcmd41Param)
                    vsd->prevAcmd41Param = param;
                else if (vsd->prevAcmd41Param != param) {  // param shall be constant
                    replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnacceptableParam, wasAcmd);
                    break;
                }

                if (vsd->initWaitLeft)
                    vsd->initWaitLeft--;
                else if (!(param & 0x40000000ul) && vsd->hcCard)
                    fprintf(stderr, "HC card refusing to init without host-signalled support\n");
                else {
                    if (vsd->hcCard) reply[1] |= 0x40;

                    reply[1] |= 0x80;  // inited
                    vsd->state = StateReady;
                }
            }
            break;

        case 42:  // ACMD42: enable/disable the DAT3 card-detect pull-up.
            if (!wasAcmd) {  // CMD42 lock/unlock needs a data phase that is not modelled
                replTyp = SdReplyNone;
                break;
            }
            if (vsd->state != StateTran)
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
            else
                // DAT3 is not electrically modelled; this has no effect on the separate GPIO detector.
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            break;

        case 51:
            if (!wasAcmd) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnknownCommand, wasAcmd);
                break;
            } else if (vsd->state != StateTran) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState, wasAcmd);
                break;
            } else {
                // SCR reg

                vsd->curBuf[0] = vsd->hcCard ? 0x02 : 0x01;  // SCR_STRUCTURE, SD_SPEC
                vsd->curBuf[1] = 0x05;  // DATA_STAT_AFTER_ERASE, SD_SECURITY, SD_BUS_WIDTHS
                vsd->curBuf[2] = 0x00;  // SD_SPEC3, EX_ SECURITY, SD_SPEC4, SD_SPECX[2..3]
                vsd->curBuf[3] = 0x03;  // SD_SPECX[0..1], RESERVED, CMD_SUPPORT (CMD23, CMD20)
                vsd->curBuf[4] = 0;     // rserved for manufacturer
                vsd->curBuf[5] = 0;     // rserved for manufacturer
                vsd->curBuf[6] = 0;     // rserved for manufacturer
                vsd->curBuf[7] = 0;     // rserved for manufacturer

                vsd->bufIsData = false;
                vsd->curBufLen = 8;

                vsd->state = StateData;
                replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            }
            break;

        case 56:  // general command needs a data phase that is not modelled: ignored, not illegal
            replTyp = SdReplyNone;
            break;

        case 55:
            if (vsd->legacyMmc) return SdReplyNone;
            if (vsd->state == StateReady || vsd->state == StateIdent) {
                replTyp = vsdRejectCmd(vsd, cmd, param, reply, InvalidInCurrentState,
                                       false /* there is no ACMD55 */);
                break;
            }

            if ((param >> 16) != vsd->rca) {  // addressed to another card: no response
                vsd->illegalPending = vsd->illegalReport;  // not for this card
                replTyp = SdReplyNone;
                break;
            }
            vsd->acmdShift = true;
            replTyp = vsdPrepareR1resp(vsd, cmd, reply, 0, 0);
            break;

        default:  // send R1 response indicating invalid command
            replTyp = vsdRejectCmd(vsd, cmd, param, reply, UnknownCommand, wasAcmd);
            break;
    }

    if (replNeedsCrc) switch (replTyp) {
            case SdReply48bits:
            case SdReply48bitsAndBusy:
                reply[5] = vsdCRC7(reply, 5);
                break;

            case SdReply136bits:
                reply[16] = vsdCRC7(reply, 16);
                break;

            case SdReplyNone:
                // nothing
                break;
        }
    return replTyp;
}

enum SdDataReplyType vsdDataXferBlockToCard(struct VSD *vsd, const void *data, uint32_t blockSz) {
    if (vsd->state != StateRcv) {
        fprintf(stderr, "transfer to card impossible not in rcv stage\n");
        return SdDataErrWrongCurrentState;
    }

    if (blockSz != vsd->curBufLen) {
        fprintf(stderr, "transfer to card impossible with wrong block size\n");
        return SdDataErrWrongBlockSize;
    }

    // fprintf(stderr, "host to card xfer: %u bytes for sec %u\n", blockSz, vsd->curSec);

    if (vsd->bufIsData) {
        bool written = !vsd->writeProtected;
        for (uint32_t at = 0; written && at < blockSz; at += 512)
            written = writeSector(vsd, vsd->curSec + at / 512, static_cast<const uint8_t*>(data) + at);
        if (!written) {
            fprintf(stderr, "failed to write SD backing store sec %lu\n",
                    (unsigned long)vsd->curSec);
            // A failed single block ends the command; a multiple block one waits for CMD12.
            if (!vsd->bufContinuous) vsd->state = StateTran;
            return SdDataErrBackingStore;
        }
        if (vsd->haveExpectedNumBlocks && !--vsd->numBlocksExpected)
            vsd->bufContinuous = false;  // end it here

        if (vsd->bufContinuous)
            vsd->curSec += blockSz / 512;
        else
            vsd->state = StateTran;
    } else {
        // data to be handled here
        fprintf(stderr, "unexpected data write\n");
        return SdDataErrWrongCurrentState;
    }

    return SdDataOk;
}

enum SdDataReplyType vsdDataXferBlockFromCard(struct VSD *vsd, void *data, uint32_t blockSz) {
    if (vsd->state != StateData) {
        fprintf(stderr, "transfer from card impossible not in data stage\n");
        return SdDataErrWrongCurrentState;
    }

    if (blockSz != vsd->curBufLen) {
        fprintf(stderr, "transfer from card impossible with wrong block size\n");
        return SdDataErrWrongBlockSize;
    }

    if (vsd->bufIsData) {
        bool read = true;
        for (uint32_t at = 0; read && at < blockSz; at += 512)
            read = readSector(vsd, vsd->curSec + at / 512, static_cast<uint8_t*>(data) + at);
        if (!read) {
            fprintf(stderr, "failed to read SD backing store sec %lu\n",
                    (unsigned long)vsd->curSec);
            // A failed single block ends the command; a multiple block one waits for CMD12.
            if (!vsd->bufContinuous) vsd->state = StateTran;
            return SdDataErrBackingStore;
        }

        if (vsd->haveExpectedNumBlocks && !--vsd->numBlocksExpected)
            vsd->bufContinuous = false;  // end it here

        if (vsd->bufContinuous)
            vsd->curSec += blockSz / 512;
        else
            vsd->state = StateTran;
    } else {
        memcpy(data, vsd->curBuf, blockSz);
        vsd->state = StateTran;
    }

    // fprintf(stderr, "card to host xfer: %u bytes\n", blockSz);

    return SdDataOk;
}

struct VSD *vsdInit(SdSectorR sR, SdSectorW sW, uint32_t nSec, bool supportsLegacyMmc) {
    struct VSD *vsd = (struct VSD *)malloc(sizeof(struct VSD));

    if (vsd) {
        memset(vsd, 0, sizeof(struct VSD));

        vsd->secR = sR;
        vsd->secW = sW;
        vsd->supportsLegacyMmc = supportsLegacyMmc;
        vsd->initializationPolls = 20;

        vsdReset(vsd, nSec);
    }

    return vsd;
}

VSD* vsdInit(CardBacking& backing, bool supportsLegacyMmc) {
    const uint64_t bytes = backing.Size();
    if (!bytes || bytes % 512 || bytes / 512 > UINT32_MAX) return nullptr;
    auto* card = vsdInit(nullptr, nullptr, bytes / 512, supportsLegacyMmc);
    if (card) card->backing = &backing;
    return card;
}

void vsdReset(struct VSD *vsd, uint32_t nSec) {
    vsd->nSec = nSec;
    vsd->hcCard = !vsd->legacyMmc && nSec > 4194304;
    sdLogReset(&vsd->rejectLog);

    vsdCardReset(vsd);
}

void vsdEnableSwitchStatus(VSD* vsd) { vsd->switchStatus = true; }

void vsdSetWriteProtect(struct VSD *vsd, bool on) { vsd->writeProtected = on; }

void vsdSetNoLock(struct VSD *vsd, bool on) { vsd->noLock = on; }

void vsdSetInitializationPolls(VSD* vsd, uint8_t polls) {
    vsd->initializationPolls = polls;
}

void vsdSetLegacyMmc(VSD* vsd, bool enabled) {
    if (!vsd->supportsLegacyMmc || vsd->legacyMmc == enabled) return;
    vsd->legacyMmc = enabled;
    vsdReset(vsd, vsd->nSec);
}

bool vsdLegacyMmc(const VSD* vsd) { return vsd->legacyMmc; }

void vsdPowerOff(struct VSD *vsd) { vsdCardReset(vsd); }

template <class A>
static void vsdMachineFields(VSD &v, A &a) {
    uint8_t state8 = static_cast<uint8_t>(v.state);
    a.Do32(v.nSec).Do8(state8).Do8(v.busyCount).Do8(v.initWaitLeft).Do16(v.rca).Do16(v.curBufLen);
    a.DoBool(v.hcCard).DoBool(v.acmdShift).DoBool(v.reportAcmdNext).DoBool(v.bufIsData).DoBool(v.bufContinuous);
    a.DoBool(v.haveExpectedNumBlocks).DoBool(v.wideBus).DoBool(v.illegalPending);
    a.DoBool(v.eraseHaveStart).DoBool(v.eraseHaveEnd);
    a.Do32(v.prevAcmd41Param).Do32(v.curSec).Do32(v.numBlocksExpected).Do32(v.eraseStart).Do32(v.eraseEnd);
    a.DoBuffer(v.curBuf, sizeof(v.curBuf));
    v.state = static_cast<State>(state8);
}

void vsdMachineSave(struct VSD *vsd, std::vector<uint8_t> &out) {
    out.clear();
    StateWriter writer(out);
    vsdMachineFields(*vsd, writer);
}

bool vsdMachineLoad(struct VSD *vsd, const uint8_t *data, size_t size) {
    VSD v = *vsd;
    StateReader reader(data, size);
    vsdMachineFields(v, reader);
    // The same checks as vsdLoad: restored lengths feed the backing callbacks or a copy from curBuf.
    if (!reader.complete() || v.nSec != vsd->nSec || v.hcCard != vsd->hcCard || v.state > StateDis ||
        (v.bufIsData ? v.curBufLen != dataLength(&v) : v.curBufLen > sizeof(v.curBuf)) ||
        ((v.state == StateData || v.state == StateRcv) && !v.curBufLen) ||
        (v.state == StateRcv && !v.bufIsData))
        return false;
    v.illegalReport = false;
    *vsd = v;
    return true;
}

uint8_t vsdCRC7(uint8_t *data, uint32_t sz) {
    uint8_t crc = 0;
    static const uint8_t crc7tab[] = {
        0x00, 0x12, 0x24, 0x36, 0x48, 0x5a, 0x6c, 0x7e, 0x90, 0x82, 0xb4, 0xa6, 0xd8, 0xca, 0xfc,
        0xee, 0x32, 0x20, 0x16, 0x04, 0x7a, 0x68, 0x5e, 0x4c, 0xa2, 0xb0, 0x86, 0x94, 0xea, 0xf8,
        0xce, 0xdc, 0x64, 0x76, 0x40, 0x52, 0x2c, 0x3e, 0x08, 0x1a, 0xf4, 0xe6, 0xd0, 0xc2, 0xbc,
        0xae, 0x98, 0x8a, 0x56, 0x44, 0x72, 0x60, 0x1e, 0x0c, 0x3a, 0x28, 0xc6, 0xd4, 0xe2, 0xf0,
        0x8e, 0x9c, 0xaa, 0xb8, 0xc8, 0xda, 0xec, 0xfe, 0x80, 0x92, 0xa4, 0xb6, 0x58, 0x4a, 0x7c,
        0x6e, 0x10, 0x02, 0x34, 0x26, 0xfa, 0xe8, 0xde, 0xcc, 0xb2, 0xa0, 0x96, 0x84, 0x6a, 0x78,
        0x4e, 0x5c, 0x22, 0x30, 0x06, 0x14, 0xac, 0xbe, 0x88, 0x9a, 0xe4, 0xf6, 0xc0, 0xd2, 0x3c,
        0x2e, 0x18, 0x0a, 0x74, 0x66, 0x50, 0x42, 0x9e, 0x8c, 0xba, 0xa8, 0xd6, 0xc4, 0xf2, 0xe0,
        0x0e, 0x1c, 0x2a, 0x38, 0x46, 0x54, 0x62, 0x70, 0x82, 0x90, 0xa6, 0xb4, 0xca, 0xd8, 0xee,
        0xfc, 0x12, 0x00, 0x36, 0x24, 0x5a, 0x48, 0x7e, 0x6c, 0xb0, 0xa2, 0x94, 0x86, 0xf8, 0xea,
        0xdc, 0xce, 0x20, 0x32, 0x04, 0x16, 0x68, 0x7a, 0x4c, 0x5e, 0xe6, 0xf4, 0xc2, 0xd0, 0xae,
        0xbc, 0x8a, 0x98, 0x76, 0x64, 0x52, 0x40, 0x3e, 0x2c, 0x1a, 0x08, 0xd4, 0xc6, 0xf0, 0xe2,
        0x9c, 0x8e, 0xb8, 0xaa, 0x44, 0x56, 0x60, 0x72, 0x0c, 0x1e, 0x28, 0x3a, 0x4a, 0x58, 0x6e,
        0x7c, 0x02, 0x10, 0x26, 0x34, 0xda, 0xc8, 0xfe, 0xec, 0x92, 0x80, 0xb6, 0xa4, 0x78, 0x6a,
        0x5c, 0x4e, 0x30, 0x22, 0x14, 0x06, 0xe8, 0xfa, 0xcc, 0xde, 0xa0, 0xb2, 0x84, 0x96, 0x2e,
        0x3c, 0x0a, 0x18, 0x66, 0x74, 0x42, 0x50, 0xbe, 0xac, 0x9a, 0x88, 0xf6, 0xe4, 0xd2, 0xc0,
        0x1c, 0x0e, 0x38, 0x2a, 0x54, 0x46, 0x70, 0x62, 0x8c, 0x9e, 0xa8, 0xba, 0xc4, 0xd6, 0xe0,
        0xf2};

    while (sz--) crc = crc7tab[crc ^ *data++];

    return crc + 1;
}

template <typename T>
void vsdSave(struct VSD *vsd, T &savestate) {
    const uint32_t version = vsd->supportsLegacyMmc ? mmcStateVersion : sdStateVersion;
    auto chunk = savestate.GetChunk(ChunkType::vsd, version);
    // A card that went in since the layout was probed has no chunk yet; the save probes again and retries.
    if (!chunk) return;

    SaveChunkHelper helper(*chunk);
    vsd->DoSaveLoad(helper, version);
}

template <typename T>
void vsdLoad(struct VSD *vsd, T &loader) {
    uint32_t version;
    const uint32_t maxVersion = vsd->supportsLegacyMmc ? mmcStateVersion : sdStateVersion;
    auto chunk = loader.GetChunkOrFail(ChunkType::vsd, maxVersion, "vsd", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    vsd->DoSaveLoad(helper, version);
    // Restored lengths feed backing callbacks or a copy from the fixed status
    // buffer. Reject corrupt state before it can be used by the controller.
    if (chunk->HasError() || vsd->state > StateDis ||
        (vsd->legacyMmc && (vsd->hcCard || vsd->nSec > 4194304)) ||
        (vsd->bufIsData ? vsd->curBufLen != dataLength(vsd) : vsd->curBufLen > sizeof(vsd->curBuf)) ||
        ((vsd->state == StateData || vsd->state == StateRcv) && !vsd->curBufLen) ||
        (vsd->state == StateRcv && !vsd->bufIsData)) loader.NotifyError();
}

template void vsdSave<Savestate<ChunkType>>(VSD *vsd, Savestate<ChunkType> &savestate);
template void vsdSave<SavestateProbe<ChunkType>>(VSD *vsd, SavestateProbe<ChunkType> &savestate);
template void vsdLoad<SavestateLoader<ChunkType>>(VSD *vsd, SavestateLoader<ChunkType> &loader);
