#ifndef FROND_LIBERTAS_SDIO_H
#define FROND_LIBERTAS_SDIO_H

#include <memory>

#include "SdioCard.h"
#include "savestate/savestateAll.h"

class NetworkSimulation;

class LibertasSdio {
   public:
    explicit LibertasSdio(NetworkSimulation& network);
    ~LibertasSdio();

    SdioCard& Card() { return card; }
    void Poll(uint64_t now);
    void DropHost();

    template <typename S>
    void Save(S& state);
    void Load(SavestateLoader<ChunkType>& loader);

   private:
    class Functions;
    std::unique_ptr<Functions> functions;
    SdioCard card;
};

#endif
