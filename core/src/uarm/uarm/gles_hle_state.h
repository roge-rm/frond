#ifndef FROND_GLES_HLE_STATE_H
#define FROND_GLES_HLE_STATE_H

// The GLES HLE in sessions (chunk x51vGlesHle, saved and loaded with the 2700G): the contexts on the host with
// their GL state, the threads' current contexts, the surfaces, and the texture levels and surface colour read
// back from the host GPU at save. A frame in progress keeps its colour; its depth and stencil start cleared.
#include "savestate/ChunkTypeUarm.h"

template <typename ChunkType> class Savestate;
template <typename ChunkType> class SavestateProbe;
template <typename ChunkType> class SavestateLoader;

namespace gleshle {

template <typename T> void Save(T &savestate);
// A session without the chunk has no contexts on the host.
void Load(SavestateLoader<ChunkType> &loader);

}  // namespace gleshle

#endif
