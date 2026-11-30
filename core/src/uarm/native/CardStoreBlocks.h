#ifndef FROND_CARD_STORE_BLOCKS_H
#define FROND_CARD_STORE_BLOCKS_H

#include "sdcard.h"
#include "storage/CardFile.h"

namespace frondNative {

// FAT edits go into the card's overlay. The next machine save journals them with guest writes.
class CardStoreBlocks final : public frondStorage::Blocks {
public:
    explicit CardStoreBlocks(SdCardStore& store) : store(store) {}

    int64_t length() const override { return int64_t(store.sectorCount()) * SD_SECTOR_SIZE; }
    void read(int64_t offset, char* data, int64_t n) override {
        if (offset < 0 || n < 0 || !store.readBytes(offset, n, data))
            throw frondStorage::Error("Couldn't read the card.");
    }
    void write(int64_t offset, const char* data, int64_t n) override {
        if (offset < 0 || n < 0 || !store.writeBytes(offset, n, data))
            throw frondStorage::Error("Couldn't write the card.");
    }
    void sync() override {}
    void commit(const frondStorage::Sectors& sectors) override {
        for (const auto& sector : sectors)
            write(sector.first, reinterpret_cast<const char*>(sector.second.data()), sector.second.size());
    }

private:
    SdCardStore& store;
};

}  // namespace frondNative

#endif
