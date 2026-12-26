#ifndef _ROTATION_H_
#define _ROTATION_H_

enum class Rotation { portrait_0, landscape_90, portrait_180, landscape_270 };

// The rotation a fitted window draws and maps input with. A device whose frame is its panel turned a
// quarter clockwise into a landscape view (the Zodiac) shows the panel upright in a portrait window:
// the chosen rotation goes portraitTurns quarters further counter-clockwise there, one for the Zodiac.
inline Rotation windowRotation(Rotation chosen, int portraitTurns, bool fitted, int windowWidth, int windowHeight) {
    const bool portrait = fitted && windowWidth > 0 && windowHeight > windowWidth;
    return portrait ? Rotation((int(chosen) + portraitTurns) % 4) : chosen;
}

// The quarter turns, on top of the chosen rotation, that show a quarter-turned frame (the Zodiac's)
// upright for the guest OS's orientation in SysGetOrientation's numbers: none for landscape, portraitTurns
// for portrait (one on the Zodiac), two for reverse landscape, the other quarter for reverse portrait. -1 when unknown.
inline int guestQuarterTurns(unsigned orientation, int portraitTurns = 1) {
    switch (orientation) {
        case 1: return portraitTurns;
        case 2: return 0;
        case 3: return (portraitTurns + 2) % 4;
        case 4: return 2;
        default: return -1;
    }
}

inline const char* guestOrientationName(unsigned orientation) {
    switch (orientation) {
        case 1: return "portrait";
        case 2: return "landscape";
        case 3: return "reverse-portrait";
        case 4: return "reverse-landscape";
        default: return "";
    }
}

#endif  // _ROTATION_H_
