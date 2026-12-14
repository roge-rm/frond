#pragma once
#include "MemoryStickBackend.h"
#include "../../uarm/uarm/MemoryStickCard.h"
#include "../../uarm/uarm/MemoryStickImage.h"
#include "storage/MsLayout.h"

#include <cstring>

// The T415's Memory Stick on the TG50's stick model: pages and extra bytes in a v2 .frondms, the
// guest's own driver owns the block map, so a stick moves between the two machines unchanged.
class FrondMsBackend : public MemoryStickBackend {
    MemoryStickCard card;
    CardImage* image{};

    static const frondMsGeometry::Geometry* GeometryOf(uint64_t storedBytes) {
        const auto* layout = frondMsLayout::byStoredBytes(storedBytes);
        return layout ? frondMsGeometry::byShape(layout->blocks, layout->pagesPerBlock) : nullptr;
    }
    static MemoryStickMedia::Store StoreOn(CardImage* img) {
        MemoryStickMedia::Store store;
        store.read = [img](uint64_t off, uint64_t n, void* dest) {
            return img->ReadByteRange(static_cast<uint8_t*>(dest), size_t(off), size_t(n));
        };
        store.write = [img](uint64_t off, uint64_t n, const void* src) {
            return img->WriteByteRange(static_cast<const uint8_t*>(src), size_t(off), size_t(n));
        };
        // A linked card never rewinds with the machine, so there is nothing to pin.
        store.snapshot = [] { return std::shared_ptr<const CardSnapshot>(); };
        store.restore = [](const std::shared_ptr<const CardSnapshot>&) { return false; };
        return store;
    }

   public:
    // True when the image is a classic stick whose pages open and whose boot blocks the Sony
    // driver accepts.
    static bool Valid(CardImage& img) {
        const auto* geometry = GeometryOf(uint64_t(img.BlocksTotal()) * 512);
        if (!geometry) return false;
        MemoryStickMedia probe;
        if (probe.AttachStore(*geometry, StoreOn(&img), true) != MemoryStickMedia::Result::ok) return false;
        std::vector<uint8_t> boot(size_t(2) * geometry->pagesPerBlock * MemoryStickMedia::recordBytes);
        for (uint32_t b = 0; b < 2; ++b)
            for (uint32_t p = 0; p < geometry->pagesPerBlock; ++p) {
                MemoryStickMedia::Page page;
                if (probe.Read(b, p, page) != MemoryStickMedia::Result::ok) return false;
                std::memcpy(boot.data() + (size_t(b) * geometry->pagesPerBlock + p) * MemoryStickMedia::recordBytes,
                            page.data(), page.size());
            }
        return frondMs::validBootBlocks(boot.data(), *geometry);
    }

    bool SupportsImage(size_t blocksTotal) const override { return GeometryOf(uint64_t(blocksTotal) * 512); }
    bool Mount(CardImage& img) override {
        if (!Attach(img)) return false;
        ResetCard();
        return true;
    }
    bool Remount(CardImage& img) override {
        if (!Attach(img)) return false;
        if (!MemoryStickCard::Valid(card.state, card.media.Shape())) ResetCard();
        return true;
    }
    void Unmount() override {
        card.media.Detach();
        image = nullptr;
        ResetCard();
    }
    bool Present() const override { return card.media.Present(); }
    void Reset() override { ResetCard(); }
    bool TpcRead(uint8_t tpc, uint8_t* out, size_t size) override {
        if (!card.TpcRead(tpc, out, size)) return false;
        // The TG50 driver wants a disabled-block size of 2 in the boot block, the T415 driver
        // counts the table's entries against it and the table is empty, so it sees 0.
        if (tpc == 2 && size == 512 && card.Block() < 2 && card.state.reg[21] == 0) SonyBootPage(out);
        return true;
    }
    // A boot page the guest writes back with the 0 TpcRead showed keeps the size the file stores.
    void KeepDisabledSize(uint8_t* page) {
        if (card.Block() >= 2 || card.state.reg[21] != 0 || page[0x178] != 1 || page[0x174] || page[0x175] ||
            page[0x176] || page[0x177] != 0)
            return;
        MemoryStickMedia::Page stored;
        if (card.media.Read(card.Block(), 0, stored) == MemoryStickMedia::Result::ok && stored[0x177] == 2 &&
            stored[0x178] == 1)
            page[0x177] = 2;
    }
    bool TpcWrite(uint8_t tpc, const uint8_t* in, size_t size) override {
        uint8_t copy[512];
        if (tpc == 0xd && size == 512) {
            std::memcpy(copy, in, 512);
            KeepDisabledSize(copy);
            in = copy;
        } else if (tpc == 0xe && size == 1 && *in == 0x55 && (card.state.bufferFlags & 2u))
            KeepDisabledSize(card.state.page.data());
        // A command's page writes reach the card file in one commit.
        if (!image) return card.TpcWrite(tpc, in, size);
        image->BeginBatch(false);
        const bool ok = card.TpcWrite(tpc, in, size);
        return image->EndBatch() && ok;
    }
    void FinishRead(uint8_t tpc) override { card.FinishRead(tpc); }
    uint8_t Interrupt() const override { return card.Interrupt(); }
    void SetInterrupt(uint8_t value) override { card.Interrupt(value); }

    uint32_t Blocks() const override { return Present() ? card.media.Blocks() : 0; }
    uint32_t PagesPerBlock() const override { return Present() ? card.media.PagesPerBlock() : 0; }
    bool WriteProtected() const override { return card.media.WriteProtected(); }

    bool ReadPage(uint32_t block, uint32_t page, uint8_t* data, uint8_t* extra) const override {
        MemoryStickMedia::Page record;
        if (card.media.Read(block, page, record) != MemoryStickMedia::Result::ok) return false;
        if (data) {
            std::memcpy(data, record.data(), MemoryStickMedia::dataBytes);
            if (block < 2 && page == 0) SonyBootPage(data);
        }
        if (extra) std::memcpy(extra, record.data() + MemoryStickMedia::dataBytes, MemoryStickMedia::extraBytes);
        return true;
    }

    bool EraseBlock(uint32_t block) override {
        if (!image) return false;
        image->BeginBatch();
        const bool erased = card.media.Erase(block) == MemoryStickMedia::Result::ok;
        return FinishBatch(erased);
    }

    bool MoveBlock(uint16_t block, uint16_t previous, uint16_t logical,
                   uint16_t firstPage, uint16_t lastPage, const uint8_t* data) override {
        const auto pageCount = PagesPerBlock();
        if (block < 2 || block >= Blocks() || previous == 0 || previous == 1 ||
            (previous != 0xffff && previous >= Blocks()) || firstPage > lastPage || lastPage >= pageCount ||
            WriteProtected())
            return false;

        // The command supplies only the changed range. Keep the other pages in the old block.
        std::vector<MemoryStickMedia::Page> pages(pageCount);
        for (uint32_t page = 0; page < pageCount; ++page) {
            auto& record = pages[page];
            record.fill(0xff);
            if (page >= firstPage && page <= lastPage)
                std::memcpy(record.data(), data + (page - firstPage) * MemoryStickMedia::dataBytes,
                            MemoryStickMedia::dataBytes);
            else if (previous != 0xffff && !ReadPage(previous, page, record.data(), nullptr))
                return false;
            auto* extra = record.data() + MemoryStickMedia::dataBytes;
            extra[0] = 0xf8;
            extra[2] = uint8_t(logical >> 8);
            extra[3] = uint8_t(logical);
        }

        image->BeginBatch();
        bool ok = card.media.Erase(block) == MemoryStickMedia::Result::ok;
        for (uint32_t page = 0; ok && page < pageCount; ++page)
            ok = card.media.Program(block, page, pages[page], true, true) == MemoryStickMedia::Result::ok;
        if (ok && previous != 0xffff && previous != block)
            ok = card.media.Erase(previous) == MemoryStickMedia::Result::ok;
        return FinishBatch(ok);
    }

    void SaveState(uint8_t* out) const override {
        const auto& s = card.state;
        std::memcpy(out, s.reg.data(), 32);
        std::memcpy(out + 32, s.page.data(), 512);
        const uint32_t words[6] = {s.readStart, s.readSize, s.writeStart, s.writeSize, s.operation, s.bufferFlags};
        for (unsigned i = 0; i < 6; ++i) frondMs::put32(out + 544 + 4 * i, words[i]);
    }
    bool LoadState(const uint8_t* in) override {
        MemoryStickCard::State s;
        std::memcpy(s.reg.data(), in, 32);
        std::memcpy(s.page.data(), in + 32, 512);
        uint32_t* fields[6] = {&s.readStart, &s.readSize, &s.writeStart, &s.writeSize, &s.operation, &s.bufferFlags};
        for (unsigned i = 0; i < 6; ++i) *fields[i] = frondMs::get32(in + 544 + 4 * i);
        const auto& shape = card.media.Present() ? card.media.Shape() : frondMsGeometry::largest;
        if (!MemoryStickCard::Valid(s, shape)) return false;
        card.state = s;
        return true;
    }

   private:
    static void SonyBootPage(uint8_t* data) {
        if (data[0x178] == 1 && !data[0x174] && !data[0x175] && !data[0x176] && data[0x177] == 2)
            data[0x177] = 0;
    }

    bool FinishBatch(bool ok) {
        if (image->EndBatch(ok)) return true;
        Remount(*image);
        return false;
    }

    // The Sony driver reads all 31 register bytes without setting a read window first.
    void ResetCard() {
        card.Reset();
        card.state.readSize = 31;
    }
    bool Attach(CardImage& img) {
        const auto* geometry = GeometryOf(uint64_t(img.BlocksTotal()) * 512);
        if (!geometry) return false;
        image = &img;
        return card.media.AttachStore(*geometry, StoreOn(&img), img.IsReadOnly()) == MemoryStickMedia::Result::ok;
    }
};
