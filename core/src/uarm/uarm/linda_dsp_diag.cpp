#include "linda_dsp_diag.h"

namespace {
constexpr unsigned firstBufferAddress = 0xf6;
constexpr unsigned secondBufferAddress = 0xf8;
constexpr unsigned remainingHigh = 0xfa;
constexpr unsigned remainingLow = 0xfc;
constexpr unsigned firstFlag = 0xfe;
constexpr unsigned secondFlag = 0x100;
constexpr unsigned blockSize = 0x102;
constexpr unsigned codecResult = 0;
constexpr unsigned diagnosticResult = 2;
constexpr unsigned initialEcho = 4;
constexpr unsigned scratchInput = 6;
constexpr unsigned startupMailbox = 0xe4;
constexpr unsigned parameterMailbox = 0xe0;
constexpr unsigned ringWrite = 0xa4;
constexpr unsigned ringRead = 0xa6;
constexpr unsigned ringCapacity = 0xa4 / 2;
constexpr uint64_t mailboxClocks = 32;
// The loader clears two RAM ranges and copies its vectors and inner loader.
constexpr uint64_t loaderStartupClocks = 0x7a0 + 0x3000 + 0x68 + 0x1d0;
constexpr uint64_t resetDelayClocks = 23;
constexpr uint64_t controlReadClocks = (5 + 12) * 4;
// The fitted COBBA revision encoding is unknown. Use a nominal nonzero ID.
constexpr uint16_t nominalCodecId = 1;
constexpr uint16_t codecReadyBits = 0x0c;
constexpr unsigned diagnosticProgram = 0xe00;
constexpr unsigned trailingWord = 0xdc;

uint16_t readWord(const uint8_t* ram, unsigned offset) {
    return uint16_t(ram[offset] | uint16_t(ram[offset + 1]) << 8);
}

void writeWord(uint8_t* ram, unsigned offset, uint16_t value) {
    ram[offset] = uint8_t(value);
    ram[offset + 1] = uint8_t(value >> 8);
}

uint32_t accumulate(uint32_t sum, uint16_t word) {
    uint32_t input = ~uint32_t(word) << 16;
    for (unsigned bit = 0; bit < 16; ++bit) {
        const bool feedback = sum >> 31;
        sum = (sum << 1) | (input >> 31);
        if (feedback) sum ^= 0x20497e95;
        input <<= 1;
    }
    return sum;
}
}  // namespace

void LindaDspDiagnostic::setRunning(bool enabled, uint8_t* sharedRam, uint64_t clocks) {
    if (running == enabled) return;
    running = enabled;
    ram = sharedRam;
    remainingWords = 0;
    codecPhase = CodecPhase::idle;
    loaderStart = 0;
    mailboxService = 0;
    ringService = 0;
    mailboxIrq = false;
    ringFiq = false;
    loaderReady = false;
    if (!running || !ram) return;
    if (readWord(ram, startupMailbox) == 2 &&
        readWord(ram, firstBufferAddress) == 0xfd00 && readWord(ram, secondBufferAddress) == 0xff80) {
        loaderStart = clocks + loaderStartupClocks;
        return;
    }
    if (readWord(ram, diagnosticResult) != 0xffff) return;

    const uint16_t first = readWord(ram, firstBufferAddress);
    const uint16_t second = readWord(ram, secondBufferAddress);
    const uint16_t words = readWord(ram, blockSize);
    if (first != 0x100 || second != 0x300 || !words || words > 0x200) return;
    const uint32_t total = uint32_t(readWord(ram, remainingHigh)) << 16 | readWord(ram, remainingLow);
    if (!total || total > 0xfe00 || total % words != 0) return;

    // The uploaded DSP program stores and reads back program word 0xff87.
    writeWord(ram, scratchInput, 1);
    programScratch = readWord(ram, scratchInput);
    writeWord(ram, initialEcho, programScratch);
    ready = false;
    remainingWords = total;
    wordsPerBlock = words;
    secondBuffer = false;
    sum = 0x5a197b2d;
}

bool LindaDspDiagnostic::takeMailboxIrq() {
    const bool pending = mailboxIrq;
    mailboxIrq = false;
    return pending;
}

void LindaDspDiagnostic::signalMailbox(uint64_t clocks) {
    if (!loaderReady || mailboxService || readWord(ram, parameterMailbox) != 1) return;
    mailboxService = clocks + mailboxClocks;
}

void LindaDspDiagnostic::signalRing(uint64_t clocks) {
    if (!loaderReady || ringService || readWord(ram, ringWrite) == readWord(ram, ringRead)) return;
    ringService = clocks + mailboxClocks;
}

bool LindaDspDiagnostic::takeRingFiq() {
    const bool pending = ringFiq;
    ringFiq = false;
    return pending;
}

void LindaDspDiagnostic::advance(uint64_t clocks) {
    if (loaderStart && clocks >= loaderStart) {
        loaderStart = 0;
        writeWord(ram, startupMailbox, 0);
        mailboxIrq = true;
        loaderReady = true;
    }
    if (mailboxService && clocks >= mailboxService) {
        mailboxService = 0;
        if (readWord(ram, parameterMailbox) == 1) writeWord(ram, parameterMailbox, 0);
    }
    if (ringService && clocks >= ringService) {
        ringService = 0;
        const uint16_t written = readWord(ram, ringWrite);
        const uint16_t read = readWord(ram, ringRead);
        if (written < ringCapacity && read < ringCapacity && written != read) {
            // The host transport consumes the outbound words and releases the ring capacity.
            writeWord(ram, ringRead, written);
            ringFiq = true;
        }
    }
    if (!receiving()) {
        advanceCodec(clocks);
        return;
    }
    const unsigned flag = secondBuffer ? secondFlag : firstFlag;
    if (readWord(ram, flag) != 0) return;

    // The DSP uses word addresses and the ARM sees the same RAM in bytes.
    const uint16_t buffer = readWord(ram, secondBuffer ? secondBufferAddress : firstBufferAddress);
    const unsigned offset = 2u * buffer;
    if (offset + 2u * wordsPerBlock > 0x1000) return;
    for (unsigned i = 0; i < wordsPerBlock; ++i)
        sum = accumulate(sum, readWord(ram, offset + 2 * i));

    remainingWords -= wordsPerBlock;
    writeWord(ram, remainingHigh, uint16_t(remainingWords >> 16));
    writeWord(ram, remainingLow, uint16_t(remainingWords));
    writeWord(ram, flag, 1);
    secondBuffer = !secondBuffer;
    if (remainingWords == 0) {
        sum = accumulate(sum, readWord(ram, diagnosticProgram + trailingWord));
        ready = true;
        codecPhase = CodecPhase::reset;
        codecDeadline = clocks + resetDelayClocks;
    }
}

void LindaDspDiagnostic::startCodecRead(CodecPhase phase, uint64_t clocks) {
    codecPhase = phase;
    // A read has an address phase and a 12-bit reply on the control bus.
    codecDeadline = clocks + controlReadClocks;
}

void LindaDspDiagnostic::advanceCodec(uint64_t clocks) {
    if (codecPhase == CodecPhase::idle || clocks < codecDeadline) return;

    switch (codecPhase) {
        case CodecPhase::idle:
            break;
        case CodecPhase::reset:
            // The DSP deasserts COBBA reset and selects register 0xf.
            startCodecRead(CodecPhase::initialId, clocks);
            break;
        case CodecPhase::initialId:
            startCodecRead(CodecPhase::ready, clocks);
            break;
        case CodecPhase::ready:
            // The reset codec reports ready in bits 2 and 3 of register 0xd.
            if (codecReadyBits == 0x0c) startCodecRead(CodecPhase::finalId, clocks);
            break;
        case CodecPhase::finalId:
            writeWord(ram, codecResult, nominalCodecId);
            writeWord(ram, diagnosticResult, programScratch);
            codecPhase = CodecPhase::idle;
            break;
    }
}
