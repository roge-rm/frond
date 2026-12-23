#include "helen_machine.h"

#include <algorithm>

#include "helen_doc_image.h"
#include "memory_buffer.h"

HelenMachine::HelenMachine(const Omap1510Board& board) : cmt(board.cpuHz), soc(board) {
    soc.setTrace(observe, this);
    soc.setPhone(&cmt);
}

HelenMachine::~HelenMachine() {
    if (nand) nandDestroy(nand);
}

bool HelenMachine::insertDisk(std::vector<uint8_t> image) {
    if (image.size() != HelenDoc::imageSize) return false;
    constexpr NandSpecs specs{DiskOnChip::rowSize,
                              HelenDoc::floorCount * DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair,
                              7, 0, 0, {}};
    const MemoryBuffer page{diskPage.size(), sizeof(diskPageDirty), diskPage.data(), &diskPageDirty, true};
    nand = nandInit(nullptr, &page, {[](void*, uint32_t) {}, nullptr}, image.size(), &specs, nullptr, nullptr);
    if (!nand || !nandReplaceData(nand, std::move(image))) return false;
    disk = std::make_unique<DiskOnChip>(nand, HelenDoc::floorCount);
    soc.setDiskOnChip(disk.get());
    return true;
}

std::vector<uint8_t> HelenMachine::diskImage() const {
    if (!nand) return {};
    const auto data = nandGetData(nand);
    const auto* bytes = static_cast<const uint8_t*>(data.data);
    return {bytes, bytes + data.size};
}

std::unique_ptr<HelenMachine> HelenMachine::create(Model model, const std::vector<uint8_t>& core, Engine engine,
                                                   std::vector<uint8_t> disk) {
    const Omap1510Board* board = nullptr;
    switch (model) {
        case Model::nokia9300: board = &helenBoard; break;
    }
    constexpr uint32_t offset = coreAddress - 0x10000000, end = loaderRecord - 0x10000000;
    if (!board || core.empty() || core.size() > end - offset) return nullptr;
    std::unique_ptr<HelenMachine> machine(new HelenMachine(*board));
    std::copy(core.begin(), core.end(), machine->soc.sdram() + offset);
    if (!disk.empty() && !machine->insertDisk(std::move(disk))) return nullptr;
    if (engine == Engine::fast && !machine->soc.enableFast()) return nullptr;
    return machine;
}

void HelenMachine::setTrace(Omap1510::Trace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void HelenMachine::observe(void* context, const Omap1510::Access& access) {
    auto& self = *static_cast<HelenMachine*>(context);
    if (!access.mapped && !self.lastFault.size) self.lastFault = access;
    if (self.trace) self.trace(self.traceContext, access);
}

bool HelenMachine::step(uint64_t until) {
    if (!soc.passWait(until)) soc.step();
    return !soc.stopped();
}

bool HelenMachine::run(uint64_t until) {
    soc.runUntil(until);
    return !soc.stopped();
}
