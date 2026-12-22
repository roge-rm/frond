#ifndef FROND_RX5915_BOARD_H
#define FROND_RX5915_BOARD_H

// The HP iPAQ rx5915 around the S3C2442 machine: the mDOC H1 flash on nGCS0 and the loader's stand-in
// (rx5915_boot.h). The flash belongs to the owner, which keeps it in the session; the chip's registers, the
// next boot's type and the language go in the machine's saved state. Runs on the machine's thread.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "mdoc_h1.h"
#include "rx5915_boot.h"
#include "rx5915_doc_image.h"
#include "s3c2442_machine.h"

class StateContainerWriter;

class Rx5915Board final : private S3c2410BoardBus {
   public:
    static S3c2442Options options();
    // An ID for a new machine, from the host's random numbers. The flash image keeps it.
    static Rx5915Doc::UniqueId newUniqueId();

    // Takes over the machine's nGCS0, reset loader and saved sections. Both must outlive the board.
    Rx5915Board(S3c2442Machine& machine, NAND* nand, Rx5915Loader loader);
    ~Rx5915Board() override;
    Rx5915Board(const Rx5915Board&) = delete;
    Rx5915Board& operator=(const Rx5915Board&) = delete;

    // Power on. False, with why, when the flash or the kernel can't be used.
    bool start(Rx5915Boot boot, std::string& why);
    // The reset button: SDRAM is kept and nothing is formatted.
    void reset();
    // A clean boot with SDRAM cleared, in which trueffs.dll formats the root store.
    void hardReset();

    // loadState checks the board's part before it changes anything. The flash must be the one saved with it.
    bool saveState(std::vector<uint8_t>& out, std::string& why) { return machine.saveState(out, why); }
    bool loadState(const uint8_t* data, size_t size, std::string& why);

    // The 16 bytes in the flash's one-time page.
    bool uniqueId(Rx5915Doc::UniqueId& id) const;

    // Lines about accesses the board or the chip doesn't model, stderr unless set.
    std::function<void(const std::string&)> log;
    // Each access to the chip's window: offset, size, write, the value. For traces.
    std::function<void(uint32_t, unsigned, bool, uint32_t)> docTrace;
    uint64_t docAccesses() const { return accesses; }

   private:
    bool flashAccess(uint32_t address, unsigned size, bool write, void* data) override;
    uint8_t* flashReadPage(uint32_t) override { return nullptr; }
    bool flashCacheable() const override { return false; }
    const char* flashRefusal() const override { return "access outside the mDOC's window or of a size it doesn't take"; }
    const char* ioRefusal() const override { return "rx5915 board access"; }
    S3cAccess ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) override;
    void boot();
    void say(const std::string& line) const;

    S3c2442Machine& machine;
    NAND* nand;
    MdocH1 doc;
    Rx5915Loader loader;
    // What the loader passes at the next reset or power on.
    Rx5915Boot nextBoot{Rx5915Boot::warm};
    std::string bootError;
    uint64_t accesses{0};
};

#endif
