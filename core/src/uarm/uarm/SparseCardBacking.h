#ifndef FROND_SPARSE_CARD_BACKING_H
#define FROND_SPARSE_CARD_BACKING_H

#include <algorithm>
#include <memory>
#include <vector>

#include "CardBacking.h"

// A RAM backing that only keeps the 64 KiB blocks holding something other than zeros, for a new
// machine's large flash until the first save moves it onto its file. A snapshot shares its blocks
// with the working copy, which copies a shared block before it writes.
class SparseCardBacking final : public CardBacking {
   public:
    static constexpr size_t blockBytes = 64u << 10;

    explicit SparseCardBacking(uint64_t size)
        : size(size), working(size_t((size + blockBytes - 1) / blockBytes)), root(working),
          identity(std::make_shared<char>()) {}

    uint64_t Size() const override { return size; }
    size_t StoredBlocks() const {
        return size_t(std::count_if(working.begin(), working.end(), [](const Block& b) { return b != nullptr; }));
    }

    std::shared_ptr<const CardSnapshot> Snapshot() override {
        return std::make_shared<Pin>(identity, size, nextId++, std::make_shared<Blocks>(working));
    }
    bool Commit() override {
        root = working;
        return true;
    }
    bool Rollback() override {
        working = root;
        return true;
    }
    bool Restore(const CardSnapshot& snapshot) override {
        const auto* pin = dynamic_cast<const Pin*>(&snapshot);
        if (!pin || pin->identity != identity) return false;
        working = *pin->blocks;
        return true;
    }
    bool Compact() override { return Commit(); }
    bool ForEachOverlay(const OverlayFn& fn) const override {
        for (size_t i = 0; i < working.size(); ++i) {
            if (!working[i]) continue;
            const uint64_t offset = uint64_t(i) * blockBytes;
            if (!fn(offset, std::min<uint64_t>(blockBytes, size - offset), working[i]->data())) return false;
        }
        return true;
    }
    uint32_t LiveGenerations() const override { return 1; }

   protected:
    bool ReadBytes(size_t offset, size_t length, void* dest) const override {
        return readFrom(working, offset, length, dest);
    }

    bool WriteBytes(size_t offset, size_t length, const void* src) override {
        const auto* bytes = static_cast<const uint8_t*>(src);
        while (length) {
            const size_t skip = offset % blockBytes;
            const size_t count = std::min(length, blockBytes - skip);
            Block& block = working[offset / blockBytes];
            const bool zeros = allZero(bytes, count);
            if (block || !zeros) {
                if (!block) block = std::make_shared<std::vector<uint8_t>>(blockBytes);
                else if (block.use_count() > 1) block = std::make_shared<std::vector<uint8_t>>(*block);
                std::memcpy(block->data() + skip, bytes, count);
                if (zeros && allZero(block->data(), blockBytes)) block.reset();
            }
            offset += count;
            bytes += count;
            length -= count;
        }
        return true;
    }

   private:
    using Block = std::shared_ptr<std::vector<uint8_t>>;
    using Blocks = std::vector<Block>;

    class Pin final : public CardSnapshot {
       public:
        Pin(std::shared_ptr<const void> identity, uint64_t size, uint64_t id, std::shared_ptr<const Blocks> blocks)
            : identity(std::move(identity)), blocks(std::move(blocks)), size(size), id(id) {}
        uint64_t Size() const override { return size; }
        uint64_t GenerationId() const override { return id; }
        const std::shared_ptr<const void> identity;
        const std::shared_ptr<const Blocks> blocks;

       protected:
        bool ReadBytes(size_t offset, size_t length, void* dest) const override {
            return readFrom(*blocks, offset, length, dest);
        }

       private:
        const uint64_t size, id;
    };

    static bool allZero(const uint8_t* bytes, size_t count) {
        return !count || (!bytes[0] && std::memcmp(bytes, bytes + 1, count - 1) == 0);
    }

    static bool readFrom(const Blocks& blocks, size_t offset, size_t length, void* dest) {
        auto* out = static_cast<uint8_t*>(dest);
        while (length) {
            const size_t skip = offset % blockBytes;
            const size_t count = std::min(length, blockBytes - skip);
            if (const auto& block = blocks[offset / blockBytes]) std::memcpy(out, block->data() + skip, count);
            else std::memset(out, 0, count);
            offset += count;
            out += count;
            length -= count;
        }
        return true;
    }

    const uint64_t size;
    Blocks working, root;
    std::shared_ptr<const void> identity;
    uint64_t nextId{1};
};

#endif
