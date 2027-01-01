#ifndef _DEVICE_TYPE5_H_
#define _DEVICE_TYPE5_H_

enum DeviceType5 {
    deviceTypeE2 = 0,
    deviceTypeFrankenE2 = 1,
    deviceTypePV = 2,
    deviceTypeTX = 3,
    deviceTypeZire72 = 4,
    deviceTypeTG50 = 5,
    deviceTypeIIIx = 6,
    deviceTypeDana = 7,
    deviceTypeDanaWireless = 8,
    deviceTypeZodiac2 = 9,
    deviceTypeIIIe = 10,
    deviceTypeIIIxe = 11,
    deviceTypeV = 12,
    deviceTypeVx = 13,
    deviceTypeM100 = 14,
    deviceTypeM105 = 15,
    deviceTypeM125 = 16,
    deviceTypeM500 = 17,
    deviceTypeC500 = 18,
    deviceTypeIIIc = 19,
    deviceTypeM505 = 20,
    deviceTypeM515 = 21,
    deviceTypeM130 = 22,
    deviceTypeM520 = 23,
    deviceTypeT415 = 24,
    deviceTypeRx1950 = 25,
    deviceTypeZodiac1 = 26,
    deviceTypePalmIII = 27,
    deviceTypeSpitz = 28,
    deviceTypePsionRevo = 29,
    deviceTypePsionRevoPlus = 30,
    deviceTypePsionRevo618c = 31,
    deviceTypePilotProfessional = 32,
    deviceTypePilotPersonal = 33,
    deviceTypePilot1000 = 34,
    deviceTypePilot5000 = 35,
    deviceTypePilot2MbUpgrade = 36,
    deviceTypePilotOriginal2MbUpgrade = 37,
    deviceTypeZire31 = 38,
    deviceTypePalmZ22 = 39,
    deviceTypeAkita = 40,
    deviceTypeBorzoi = 41,
    deviceTypeTerrier = 42,
    deviceTypePsion5mx = 43,
    deviceTypePsionMc218 = 44,
    deviceTypePsion5mxPro = 45,
    deviceTypeHp360lx = 46,
    deviceTypePsionSeries5 = 47,
    deviceTypeOregonOsaris = 48,
    deviceTypeGeofoxOne = 49,
    deviceTypeTreo650 = 50,
    deviceTypePsion3a = 51,
    deviceTypeAcornPocketBook2 = 52,
    deviceTypePsion3c = 53,
    deviceTypePsionSiena = 54,
    deviceTypePsion3mx = 55,
    deviceTypePsionWorkabout = 56,
    deviceTypePsionWorkaboutMx = 57,
    deviceTypePsion3 = 58,
    deviceTypeAcornPocketBook = 59,
    deviceTypeMicrosoftDeviceEmulator = 60,
    deviceTypeH4350 = 61,
    deviceTypeIpaq210 = 62,
    deviceTypeClieUX50 = 63,
    deviceTypePsionNetPad = 64,
    deviceTypePsionSeries7 = 65,
    deviceTypePsionNetBook = 66,
    deviceTypeClieUX40 = 67,
    deviceTypeClieTH55 = 68,
    deviceTypeClieVZ90 = 69,
    deviceTypeTungstenT2 = 71,
    deviceTypeTungstenT = 72,
    deviceTypeVisor = 73,
    deviceTypeVisorDeluxe = 74,
    deviceTypeVisorSolo = 75,
    deviceTypeVisorPlatinum = 76,
    deviceTypeVisorEdge = 77,
    deviceTypeVisorPrism = 78,
    deviceTypeVisorNeo = 79,
    deviceTypeVisorPro = 80,
    deviceTypeTreo90 = 81,
    deviceTypeTreo180 = 82,
    deviceTypeTreo180g = 83,
    deviceTypeTreo270 = 84,
    deviceTypeTreo300 = 85,
    deviceTypeClieS300 = 86,
    deviceTypeClieS320 = 87,
    deviceTypeClieS360 = 88,
    deviceTypeClieN600C = 89,
    deviceTypeClieN610C = 90,
    deviceTypeClieT600C = 91,
    deviceTypeClieT615C = 92,
    deviceTypeClieT625C = 93,
    deviceTypeClieSJ22 = 94,
    deviceTypeClieSL10 = 95,
    deviceTypePalmVII = 96,
    deviceTypePalmVIIEZ = 97,
    deviceTypePalmVIIx = 98,
    deviceTypePalmI705 = 99,
    deviceTypeAcerS11 = 100,
    deviceTypeTrgPro = 101,
    deviceTypeHandEra330 = 102,
    deviceTypeLegendP168 = 103,
    deviceTypeClieNR70V = 104,
    deviceTypeClieNR70 = 105,
    deviceTypeClieT650C = 106,
    deviceTypeClieT675C = 107,
    deviceTypeClieSJ33 = 108,
    deviceTypeClieN700C = 109,
    deviceTypeClieN710C = 110,
    deviceTypeClieN770C = 111,
    deviceTypePalmTungstenW = 112,
    deviceTypeAximX51v = 113,
    deviceTypeNokiaN800 = 114,
    deviceTypeNokiaN810 = 115,
    deviceTypeNokia770 = 116,
    deviceTypeNokiaN900 = 117,
    deviceTypeMagicLinkPic1000 = 118,
    deviceTypeMagicLinkPic2000 = 119,
    deviceTypeMotorolaEnvoy = 120,
    deviceTypeHix300 = 121,
    deviceTypeSonyEricssonP900 = 122,
    deviceTypeSonyEricssonP800 = 123,
    deviceTypeSonyEricssonP910 = 124,
    deviceTypeHpJornada720 = 129,
    deviceTypeHpJornada728 = 130,
    deviceTypeHpJornada820 = 131,
    deviceTypeNewtonNotepad = 132,
    deviceTypeNewtonOmp = 133,
    deviceTypeSharpPi7000 = 134,
    deviceTypeSiemensNotePhone = 135,
    deviceTypeNewtonMp110 = 136,
    deviceTypeNewtonMp120 = 137,
    deviceTypeMotorolaMarco = 138,
    deviceTypeNewtonLindy = 139,
    deviceTypeNewtonMp130 = 140,
    deviceTypeNewtonJ1 = 141,
    deviceTypeEmate300 = 142,
    deviceTypeNewtonMp2000 = 143,
    deviceTypeNewtonMp2100 = 144,
    deviceTypeRx5915 = 145,
    // 150 to 170 are kept for the group D boards.
    deviceTypePalmTungstenE = 150,
    deviceTypePalmZire21 = 151,
    deviceTypePalmZire71 = 152,
    deviceTypePalmTreo600 = 153,
    deviceTypePalmTungstenC = 154,
    deviceTypePalmTungstenT3 = 155,
    deviceTypeClieNX60 = 156,
    deviceTypeClieNX70V = 157,
    deviceTypeClieNX73V = 158,
    deviceTypeClieNX80V = 159,
    deviceTypeClieNZ90 = 160,
    deviceTypePalmTungstenT5 = 161,
    deviceTypePalmLifeDrive = 162,
    deviceTypePalmTreo680 = 163,
    deviceTypePalmTreo700p = 164,
    deviceTypePalmTreo755p = 165,
    deviceTypePalmCentro = 166,
    deviceTypeClieTJ25 = 167,
    deviceTypeClieTJ27 = 168,
    deviceTypeClieTJ35 = 169,
    deviceTypeClieTJ37 = 170,
    deviceTypeNokia9000 = 175,
    deviceTypeNokia9000i = 176,
    deviceTypeNokia9110 = 177,
    deviceTypeNokia9110i = 178,
    deviceTypeZaurusC700 = 179,
    deviceTypeZaurusC750 = 180,
    deviceTypeZaurusC760 = 181,
    deviceTypeZaurusC860 = 182,
    deviceTypeZaurusCollie = 183,
    deviceTypeTosa = 184,
    deviceTypeA300 = 185,
    deviceTypeZaurusB500 = 186,
    deviceTypeNokia9300 = 171,
    deviceTypeNokia9500 = 173,
    deviceTypeNokia9300i = 174,
    deviceTypeCasioBe300 = 187,
    deviceTypeNokia9210 = 188,
    deviceTypeNokia9210i = 189,
    deviceTypeNokiaE90 = 192,
    deviceTypeInvalid = -1
};

inline constexpr bool deviceTypeIsLinda5(int deviceType) {
    return deviceType == deviceTypeNokia9210 || deviceType == deviceTypeNokia9210i;
}

inline constexpr bool deviceTypeIsNewton5(int deviceType) {
    return deviceType >= deviceTypeNewtonNotepad && deviceType <= deviceTypeNewtonMp2100;
}

// Nokia Communicators with Series 80 2.0, all on the same OMAP1510 board.
inline constexpr bool deviceTypeIsNokiaS80v25(int deviceType) {
    return deviceType == deviceTypeNokia9300 || deviceType == deviceTypeNokia9500 || deviceType == deviceTypeNokia9300i;
}

// The Communicators Frond runs that fold shut over an inner screen and keyboard, with a phone outside.
inline constexpr bool deviceTypeIsNokiaCommunicator5(int deviceType) {
    return deviceTypeIsLinda5(deviceType) || deviceTypeIsNokiaS80v25(deviceType) || deviceType == deviceTypeNokiaE90;
}

inline constexpr bool deviceTypeIsN8x05(int deviceType) {
    return deviceType == deviceTypeNokiaN800 || deviceType == deviceTypeNokiaN810;
}

inline constexpr bool deviceTypeIsMaemo5(int deviceType) {
    return deviceType == deviceTypeNokia770 || deviceTypeIsN8x05(deviceType) || deviceType == deviceTypeNokiaN900;
}

// The CDMA Treos with NOR and raw NAND in place of the 650's DiskOnChip.
inline constexpr bool deviceTypeIsTreo700p5(int deviceType) {
    return deviceType == deviceTypePalmTreo700p || deviceType == deviceTypePalmTreo755p;
}

// The ones without an ASIC6 that start from a DiskOnChip G4. The Centro runs the 680's loaders.
inline constexpr bool deviceTypeIsTreo6805(int deviceType) {
    return deviceType == deviceTypePalmTreo680 || deviceType == deviceTypePalmCentro;
}

// Every Treo on the 650's PXA270 board, with its codec and keypad.
inline constexpr bool deviceTypeIsPxaTreo5(int deviceType) {
    return deviceType == deviceTypeTreo650 || deviceTypeIsTreo6805(deviceType) ||
           deviceTypeIsTreo700p5(deviceType);
}

inline constexpr bool deviceTypeIsGroupAOther5(int deviceType) {
    return deviceType == deviceTypeAcerS11 || deviceType == deviceTypeTrgPro;
}

inline constexpr bool deviceTypeIsPalmVII5(int deviceType) {
    return deviceType >= deviceTypePalmVII && deviceType <= deviceTypePalmVIIx;
}

inline constexpr bool deviceTypeHasMobitex5(int deviceType) {
    return deviceTypeIsPalmVII5(deviceType) || deviceType == deviceTypePalmI705;
}

inline constexpr bool deviceTypeIsClieGroupA5(int deviceType) {
    return deviceType >= deviceTypeClieS300 && deviceType <= deviceTypeClieSL10;
}

inline constexpr bool deviceTypeIsClieRedwood5(int deviceType) {
    return deviceType == deviceTypeClieNR70 || deviceType == deviceTypeClieNR70V;
}

inline constexpr bool deviceTypeIsClieSz5(int deviceType) {
    return deviceType >= deviceTypeClieNR70V && deviceType <= deviceTypeClieSJ33;
}

inline constexpr bool deviceTypeIsClieN7xx5(int deviceType) {
    return deviceType >= deviceTypeClieN700C && deviceType <= deviceTypeClieN770C;
}

inline constexpr bool deviceTypeUsesUpstream68kRom5(int deviceType) {
    return deviceTypeIsClieGroupA5(deviceType) || deviceTypeHasMobitex5(deviceType) ||
           deviceTypeIsGroupAOther5(deviceType) || deviceType == deviceTypeHandEra330 ||
           deviceType == deviceTypeLegendP168 || deviceTypeIsClieSz5(deviceType) ||
           deviceTypeIsClieN7xx5(deviceType) || deviceType == deviceTypePalmTungstenW;
}

inline constexpr bool deviceTypeIsClieVenice5(int deviceType) {
    return deviceType == deviceTypeT415 || deviceType == deviceTypeClieSL10;
}

inline constexpr bool deviceTypeIsVzVisor5(int deviceType) {
    return deviceType >= deviceTypeVisorPlatinum && deviceType <= deviceTypeVisorPro;
}

// The 68k Treo phones: the 180, 180g, 270 and 300, with a flip lid and a radio.
inline constexpr bool deviceTypeIsTreoPhone5(int deviceType) {
    return deviceType == deviceTypeTreo180 || deviceType == deviceTypeTreo180g || deviceType == deviceTypeTreo270 ||
           deviceType == deviceTypeTreo300;
}
inline constexpr bool deviceTypeIsLego5(int deviceType) {
    return deviceType == deviceTypeVisor || deviceType == deviceTypeVisorDeluxe || deviceType == deviceTypeVisorSolo;
}

// Visors have no motor of their own; a vibrating Springboard card (InnoPak2V) drives the vibrate output.
inline constexpr bool deviceTypeHasSpringboard5(int deviceType) {
    return deviceTypeIsLego5(deviceType) || deviceTypeIsVzVisor5(deviceType);
}

// The NX70V and NX60 share a board and one ROM. Only the NX70V has a camera.
inline constexpr bool deviceTypeIsClieNx70Rom5(int deviceType) {
    return deviceType == deviceTypeClieNX60 || deviceType == deviceTypeClieNX70V;
}

// The CLIÉ TJs with a sound codec and a headphone jack.
inline constexpr bool deviceTypeIsClieTjCodec5(int deviceType) {
    return deviceType == deviceTypeClieTJ35 || deviceType == deviceTypeClieTJ37;
}

// The NX73V and NX80V, the NX board with a PXA263.
inline constexpr bool deviceTypeIsClieNx73Board5(int deviceType) {
    return deviceType == deviceTypeClieNX73V || deviceType == deviceTypeClieNX80V;
}

// The swivel screen NX models and the NZ90.
inline constexpr bool deviceTypeIsClieNx5(int deviceType) {
    return deviceTypeIsClieNx70Rom5(deviceType) || deviceTypeIsClieNx73Board5(deviceType) || deviceType == deviceTypeClieNZ90;
}

// The NX models with a camera. The NZ90's takes its orders over USB, the others' over I2C.
inline constexpr bool deviceTypeIsClieNxCamera5(int deviceType) {
    return deviceType == deviceTypeClieNX70V || deviceTypeIsClieNx73Board5(deviceType) || deviceType == deviceTypeClieNZ90;
}

// The TG50's PXA250 board, which the NX models extend.
inline constexpr bool deviceTypeIsClieTg5(int deviceType) {
    return deviceType == deviceTypeTG50 || deviceTypeIsClieNx5(deviceType);
}

inline constexpr bool deviceTypeIsClieUx5(int deviceType) {
    return deviceType == deviceTypeClieUX40 || deviceType == deviceTypeClieUX50;
}

constexpr bool deviceTypeIsTungstenSlider5(int deviceType) {
    return deviceType == deviceTypeTungstenT || deviceType == deviceTypeTungstenT2;
}

// PXA Palms that run from NOR and keep their store in RAM.
constexpr bool deviceTypeIsPxaTungsten5(DeviceType5 type) {
    return type == deviceTypePalmTungstenC || type == deviceTypePalmTungstenT3;
}

// The Palms with an OMAP1510 or OMAP31x, which share SocTungstenT.
constexpr bool deviceTypeIsPalmOmap15xx5(int deviceType) {
    return deviceTypeIsTungstenSlider5(deviceType) ||
           (deviceType >= deviceTypePalmTungstenE && deviceType <= deviceTypePalmTreo600);
}

// The ones that slide open: the Tungsten T, T2 and T3 over the writing area, the Zire 71 over its camera.
constexpr bool deviceTypeHasSlider5(int deviceType) {
    return deviceTypeIsTungstenSlider5(deviceType) || deviceType == deviceTypePalmTungstenT3 ||
           deviceType == deviceTypePalmZire71;
}

inline constexpr bool deviceTypeIsCorgi5(int deviceType) {
    return deviceType >= deviceTypeZaurusC700 && deviceType <= deviceTypeZaurusC860;
}

inline constexpr bool deviceTypeIsSpitz5(int deviceType) {
    return deviceType == deviceTypeSpitz || deviceType == deviceTypeAkita ||
           deviceType == deviceTypeBorzoi || deviceType == deviceTypeTerrier;
}

inline constexpr bool deviceTypeIsPoodle5(int deviceType) {
    return deviceType == deviceTypeZaurusB500;
}

inline constexpr bool deviceTypeIsZaurusClamshell5(int deviceType) {
    return deviceTypeIsSpitz5(deviceType) || deviceTypeIsCorgi5(deviceType);
}

inline constexpr bool deviceTypeIsZaurus5(int deviceType) {
    return deviceTypeIsZaurusClamshell5(deviceType) || deviceTypeIsPoodle5(deviceType);
}

inline constexpr bool deviceTypeIsZaurusNand5(int deviceType) {
    return deviceTypeIsZaurus5(deviceType) || deviceType == deviceTypeTosa;
}

inline constexpr bool deviceTypeHasZaurusMicrodrive5(int deviceType) {
    return deviceTypeIsSpitz5(deviceType) && deviceType != deviceTypeAkita;
}

// A built-in Microdrive kept as an image in the machine's folder.
inline constexpr bool deviceTypeHasMicrodrive5(int deviceType) {
    return deviceTypeHasZaurusMicrodrive5(deviceType) || deviceType == deviceTypePalmLifeDrive;
}

constexpr bool deviceTypeIsPsion5mxFamily5(int deviceType) {
    return deviceType == deviceTypePsion5mx || deviceType == deviceTypePsionMc218 || deviceType == deviceTypePsion5mxPro;
}

constexpr bool deviceTypeSiboHasBacklight5(int deviceType) {
    return deviceType == deviceTypePsion3c || deviceType == deviceTypePsion3mx;
}

constexpr bool deviceTypeIsWorkabout5(int type) {
    return type == deviceTypePsionWorkabout || type == deviceTypePsionWorkaboutMx;
}

// The Palm TX, Tungsten T5 and LifeDrive share the PXA270 board's codec, keypad and Bluetooth module, and most pins.
constexpr bool deviceTypeIsPalmTxBoard5(int type) {
    return type == deviceTypeTX || type == deviceTypePalmTungstenT5 || type == deviceTypePalmLifeDrive;
}

constexpr bool deviceTypeIsAsic9Mx5(int type) {
    return type == deviceTypePsion3mx || type == deviceTypePsionWorkaboutMx;
}

constexpr bool deviceTypeIsAsic1Sibo5(int type) {
    return type == deviceTypePsion3 || type == deviceTypeAcornPocketBook;
}

constexpr bool deviceTypeIsSibo5(int deviceType) {
    return deviceType == deviceTypePsion3a || deviceType == deviceTypeAcornPocketBook2 ||
           deviceTypeIsAsic1Sibo5(deviceType) || deviceTypeSiboHasBacklight5(deviceType) ||
           deviceType == deviceTypePsionSiena || deviceTypeIsWorkabout5(deviceType);
}

constexpr bool deviceTypeIsPsionThera5(int deviceType) {
    return deviceType == deviceTypePsionSeries7 || deviceType == deviceTypePsionNetBook;
}

constexpr bool deviceTypeIsPsionStrongArm5(int deviceType) {
    return deviceTypeIsPsionThera5(deviceType) || deviceType == deviceTypePsionNetPad;
}

constexpr bool deviceTypeIsJornada5(int type) {
    return type == deviceTypeHpJornada720 || type == deviceTypeHpJornada728 || type == deviceTypeHpJornada820;
}

// The NX70V, NX60 and NZ90 have a CF slot too, but nothing in their ROMs drives a card.
constexpr bool deviceTypeHasCompactFlash5(int deviceType) {
    if (deviceType == deviceTypeCasioBe300) return true;
    return deviceTypeIsZaurusNand5(deviceType) || deviceType == deviceTypeA300 || deviceType == deviceTypeZaurusCollie ||
           deviceTypeIsPsion5mxFamily5(deviceType) ||
           deviceType == deviceTypeHp360lx || deviceType == deviceTypePsionSeries5 ||
           deviceType == deviceTypeOregonOsaris || deviceType == deviceTypeGeofoxOne ||
           deviceType == deviceTypeIpaq210 || deviceType == deviceTypeClieVZ90 ||
           deviceType == deviceTypeAximX51v || deviceTypeIsClieNx73Board5(deviceType) || deviceTypeIsJornada5(deviceType) ||
           deviceTypeIsPsionThera5(deviceType);
}

// A Type II PC Card socket beside the CF slot (modem, Ethernet or a CF adapter).
constexpr bool deviceTypeHasPcCard5(int deviceType) { return deviceType == deviceTypeHp360lx || deviceTypeIsPsionThera5(deviceType); }

#endif  // _DEVICE_TYPE5_H_
