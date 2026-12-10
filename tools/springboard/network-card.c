#include <PalmOS.h>
#include <NetMgr.h>

#define CSB (*(volatile UInt16 *)0xfffff112ul)
#define SLOT_BASE 0x28000000ul
#define NETWORK_REGISTERS 0x200ul
#define CARD_INSTALL sysAppLaunchCmdCustomBase
#define CARD_REMOVE (sysAppLaunchCmdCustomBase + 1)

#ifdef VISOR_PHONE
#define CARD_ID 0x4650
#define APP_CREATOR 'FvPh'
#define TITLE "Frond VisorPhone"
#else
#define CARD_ID 0x4657
#define APP_CREATOR 'FsWi'
#define TITLE "Frond SpringPort Wireless"
#endif

static volatile UInt16* registers(void) {
    UInt16 select = CSB;
    if (!(select & 1)) return 0;
    return (volatile UInt16*)(SLOT_BASE + (0x20000ul << ((select >> 1) & 7)) + NETWORK_REGISTERS);
}

#ifndef CARD_SETUP
static void text(const Char* label, Coord x, Coord y) {
    WinDrawChars(label, StrLen(label), x, y);
}

static void button(const Char* label, Coord x, Coord y, Coord width) {
    RectangleType r;
    RctSetRectangle(&r, x, y, width, 18);
    WinDrawRectangleFrame(simpleFrame, &r);
    text(label, x + 4, y + 3);
}

static void draw(volatile UInt16* card, const Char* status) {
    UInt16 flags = card && card[0] == CARD_ID ? card[1] : 0;
    WinEraseWindow();
    text(TITLE, 4, 4);
    if (!card || card[0] != CARD_ID) {
        text("Insert the Springboard card.", 4, 26);
        return;
    }
    text(flags & 2 ? "Data connected" : flags & 1 ? "Data selected" : "Data disconnected", 4, 26);
#ifndef VISOR_PHONE
    button(flags & 1 ? "Leave network" : "Join Frond", 4, 42, 84);
#else
    button(flags & 1 ? "Disconnect" : "Connect", 4, 42, 84);
    text(flags & 4 ? "Call active" : "Call idle", 4, 71);
    button("Call test line", 4, 88, 83);
    button("Hang up", 97, 88, 55);
#endif
    if (*status) text(status, 4, 123);
}

static void dataConnection(volatile UInt16* card, Char* status) {
    UInt16 ref, count = 0, ifError = 0;
    Err error;
    if (SysLibFind("Net.lib", &ref)) {
        StrCopy(status, "Network library unavailable");
        return;
    }
    if (card[1] & 1) {
        NetLibClose(ref, true);
        FtrUnregister(APP_CREATOR, 0);
        card[1] = 0;
        *status = 0;
        return;
    }
    if (!NetLibOpenCount(ref, &count) && count) {
        StrCopy(status, "Disconnect the current service");
        return;
    }
    card[1] = 1;
    error = NetLibOpen(ref, &ifError);
    if (error || ifError) {
        card[1] = 0;
        if (error == netErrNoInterfaces || ifError == netErrNoInterfaces)
            StrCopy(status, "Set up Network in Prefs");
        else StrPrintF(status, "Network error %x", ifError ? ifError : error);
    } else {
        FtrSet(APP_CREATOR, 0, 1);
        *status = 0;
    }
}

#ifdef VISOR_PHONE
static void send(volatile UInt16* card, const Char* command) {
    while (*command) card[2] = *command++;
}

static void voiceCall(volatile UInt16* card, Boolean dial) {
    if (!dial) {
        send(card, "ATH\r");
        return;
    }
    card[3] = 1;
    send(card, "AT+CFUN=1\r");
    SysTaskDelay(SysTicksPerSecond());
    send(card, "ATD+12025550102;\r");
}
#endif
#endif

UInt32 PilotMain(UInt16 command, MemPtr parameters, UInt16 flags) {
    volatile UInt16* card;
#ifdef CARD_SETUP
    if (command == CARD_INSTALL) {
        MemHandle app;
        card = registers();
        if (card && card[0] == CARD_ID) card[1] = 0;
        if (DmFindDatabase(0, TITLE)) return 0;
        app = DmGetResource('FApp', 1000);
        if (app) {
            Err error = DmCreateDatabaseFromImage(MemHandleLock(app));
            MemHandleUnlock(app);
            DmReleaseResource(app);
            return error;
        }
    } else if (command == CARD_REMOVE) {
        LocalID id = DmFindDatabase(0, TITLE);
        UInt32 creator = 0, connected;
        UInt16 ref;
        if (!FtrGet(APP_CREATOR, 0, &connected) && connected) {
            if (!SysLibFind("Net.lib", &ref)) NetLibClose(ref, true);
            FtrUnregister(APP_CREATOR, 0);
        }
        if (id && !DmDatabaseInfo(0, id, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, &creator) && creator == APP_CREATOR)
            DmDeleteDatabase(0, id);
    }
#else
    EventType event;
    Char status[48] = "";
    UInt16 previous = 0xfffe;
    if (command != sysAppLaunchCmdNormalLaunch) return 0;
    do {
        UInt16 state;
        card = registers();
        state = card && card[0] == CARD_ID ? card[1] & 7 : 0xffff;
        if (state != previous) draw(card, status);
        previous = state;
#ifdef VISOR_PHONE
        if (state != 0xffff)
            while (card[1] & 8) (void)card[2];
#endif
        EvtGetEvent(&event, SysTicksPerSecond() / 5);
        if (event.eType == penUpEvent && state != 0xffff) {
            if (event.screenY >= 42 && event.screenY < 60 && event.screenX < 88)
                dataConnection(card, status);
#ifdef VISOR_PHONE
            if (event.screenY >= 88 && event.screenY < 106)
                voiceCall(card, event.screenX < 90);
#endif
            draw(card, status);
        }
        SysHandleEvent(&event);
    } while (event.eType != appStopEvent);
#endif
    return 0;
}
