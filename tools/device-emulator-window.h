#ifndef FROND_DEVICE_EMULATOR_WINDOW_H
#define FROND_DEVICE_EMULATOR_WINDOW_H

namespace deviceEmulator {

class Board;
struct ImageProfile;

int RunWindow(Board& board, const ImageProfile& profile);

}  // namespace deviceEmulator

#endif
