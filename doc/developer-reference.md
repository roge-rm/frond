# Developer reference

Everything here is for running the core and the tools without the desktop or Android app.

The core is `out/frond` (built by `make out/frond`). The desktop app runs it as a child and talks to it over the control socket.

The 68k Palms (the Palm IIIx and the rest of the 68k group in the [Devices](using-frond.md#devices) table) have their own runner, `out/frond-68k` (`make out/frond-68k`, installed as `/usr/lib/frond/frond-68k-core`). It takes the same desktop arguments and speaks the same control socket, but has its own options and console, see [68k Palms (frond-68k)](#68k-palms-frond-68k). Everything outside that section is about `out/frond`.

## Building

The README has the Debian 13 packages and `make -j4` for the desktop app. `make deb` builds a Debian package in `out/` instead, which also needs `dpkg-dev`, `binutils` and the Nokia 770 codec packages below, as it always builds the codecs. Neither the packages nor the APK have firmware or apps in them.

For full Nokia 770 audio in a native build, install `libavcodec-dev`, `libavutil-dev` and
`libfaad-dev`, then run `make -j4 FROND_MAEMO_CODECS=1`. The build uses those system
decoders and builds a pinned static iLBC encoder. It can reuse the Android source archive
cache or download the encoder archive on the first build. `make deb` sets the flag itself.
Add `FROND_MAEMO_DECODERS=1` to build the decoders too, with the FFmpeg and FAAD2 versions and options the Android
app has. The AppImages do that, so they don't need those three packages.

The packages build the core without asserts (`CORE_NDEBUG=1`, set in `packaging/core-build.mk`), and packaging stops if a core still has them. `make package-cores` builds just the two cores that way. An ordinary build keeps its asserts.

The Android app is in `android/` and builds with Gradle (`./gradlew assembleDebug`). On top of the desktop packages it needs `meson` and a JDK, 17 or newer (`sudo apt install meson openjdk-21-jdk`), and the Android SDK with its location in `ANDROID_HOME` or `android/local.properties`. Install NDK 28.2.13676358 and CMake 4.1.2 into the SDK first (`sdkmanager "ndk;28.2.13676358" "cmake;4.1.2"`). The first build downloads the native dependencies, including the Nokia 770 audio codecs, so it needs internet access.

The core is in `core/` (based on CloudpilotEmu) and Dynarmic is in `vendor/dynarmic`.

## Command line

`frond [options] nor_or_session`. The positional argument is a firmware NOR image, a supported firmware archive or a saved session. `frond --help` prints the same list.

| Option | Meaning |
| --- | --- |
| `-h`, `--help` | Show the help and exit. |
| `-v`, `--version` | Print the version and exit. |
| `-n`, `--nand FILE` | NAND image, for devices that have one. |
| `--device NAME` | Device for raw firmware, such as `palm-tx`, `palm-e2`, `palm-zire-72`, `sony-clie-tg50`, `sharp-zaurus-sl-c3000`, `psion-revo`, `psion-revo-plus` or `psion-revo-618c`. The E2 is also found from its NOR header. |
| `--engine exact\|fast` | CPU engine: `exact` is the interpreter, `fast` is the JIT where it's built in. Default `exact`, or `fast` on the Zaurus and the Psions. `FROND_JIT` overrides it. |
| `--psion-model revo-plus\|mako` | For the Psion Revo Plus, the model: the UK Revo Plus or the Diamond Mako (US locale). A saved machine takes it at its next reset. |
| `--ram-kib SIZE` | RAM for a new SIBO machine in KiB: 256, 512, 1024 or 2048. |
| `--3link-rom FILE` | Put a 128 KiB accessory ROM in the SIBO 3-Link for this run. |
| `--3fax-rom FILE` | Attach a Psion 3Fax firmware image to the SIBO port. |
| `--acorn-spell FILE` | Put the original Pocket Book's Acorn Spell image in SSD slot A. |
| `--workabout-serial dock\|a\|b\|laser` | The Workabout's serial device: `dock` (guest C), `a` (guest A), `b` (the second expansion UART, guest D on the MX) or `laser` (the original Workabout's built-in scanner, with dock serial). Default `dock` on the Workabout and `a` on the MX. |
| `--workabout-nicd` | Fit a rechargeable NiCd pack in the Workabout. |
| `--rom-language` | HP iPAQ rx5915: `original` or `english`. A new machine starts in it, a saved one takes it at the next hard reset. English is refused for a ROM it doesn't fit. |
| `--gps-position` | HP iPAQ rx5915: `LATITUDE,LONGITUDE` in degrees for its GPS receiver, or `off` for no satellites. Kept with the machine. |
| `--siena-language` | Siena locale read at boot: `uk` (default), `us`, `swedish` or `spanish`. |
| `--geofox-keyboard uk\|us` | The Geofox One's keyboard, taken at the next reset. |
| `--battery SETTING` | Start with `max` (default), `level N` or `host N`, with N from 0 to 100. Quote settings with spaces. Add `charging` or `battery` for the charging state. |
| `--headphones-in` | Start with headphones plugged in on the T\|X, Tungsten E2/E3, Zire 72, CLIÉ Handheld Engine models or Zaurus. |
| `--slider open\|closed` | Set the Tungsten T or T2 slider at startup. Defaults to the saved position or open on a cold boot. |
| `--fold open\|closed` | Start a machine that folds shut open or closed. Defaults to the saved position or open on a cold boot. |
| `--run-for SECONDS` | Exit after this many wall-clock seconds and print execution diagnostics. Not with `--script` or `--desktop-socket`. |
| `--framebuffer-output FILE` | Save the unrotated LCD as a PNG at the end of `--run-for`. Needs `--run-for`. |
| `--input-replay FILE` | Replay timed pen and key events and snapshots, see [Input replay](#input-replay). |
| `-s`, `--sd FILE` | SD card file. |
| `--mmc` | Present the Zaurus's `--sd` image as a legacy MMC at cold boot. |
| `--microdrive FILE` | The SL-C3000, SL-C3100 or SL-C3200 raw 512-byte-sector internal disk. |
| `--microdrive-writable` | Keep the Zaurus's writes to the internal disk. Use a working copy. |
| `--spitz-prom FILE` | Use an 8 MiB CS0 dump for SL-C3000 PROM boot or sibling font resources. Direct boot reads the kernel from NAND. |
| `--a300-backpack` | Attach an empty CF backpack to an SL-A300 on cold boot. A supplied `--cf` image also attaches the backpack. |
| `--zaurus-factory-reset` | Initialise the guest home partition and factory disk folders on a cold boot of the SL-C1000, SL-C3100 or SL-C3200. Use working copies. |
| `--zaurus-update-mode` | Start a Zaurus with OK held, into Sharp's Maintenance Menu. |
| `--boot-nand FILE` | Cold boot from a Palm Z22 NAND dump. |
| `--cf FILE` | A raw 512-byte-sector card image for the external CompactFlash slot on the iPAQ 210, Zaurus, Series 5mx family, Series 7 and netBook. A Series 5mx Pro boot card needs `SYS$ROM.BIN` in its FAT root. A netBook boot card uses `OS.IMG`. |
| `--pc-card FILE` | A raw ATA image for the separate PC Card slot on the Series 7 or netBook. |
| `--psion-os FILE` | With a Series 5mx Pro v1.09 bootloader and a work folder, create a 32 MiB FAT16 boot card from the German or patched English 319 OS image. Supply one boot source. With netBook v11 boot flash, use the UK 450 `OS.IMG` or `nb_450uk.zip` and optionally add `--cf` to start with a copy of a raw card. |
| `--netpad-panel reflective\|transflective` | The panel for a new netPad. |
| `--netpad-orientation landscape\|portrait` | The case orientation for a new netPad. Set the screen orientation in EPOC. |
| `--cf-protected` | Write-protect the external CF card. |
| `--tosa-jacket-cf FILE` | Attach the SL-6000L expansion jacket and insert a raw CF image. |
| `--tosa-jacket-cf-protected` | Write-protect the jacket CF image. |
| `--ipaq-uart btuart\|stuart` | Route an iPAQ 210 diagnostic UART to the endpoint in `--serial`. |
| `--mde-network off\|ne2000\|cs8900` | Device Emulator: the network adapter. |
| `--mde-folder FOLDER` | Device Emulator: a host folder shared as the Storage Card. |
| `--mde-com1 ENDPOINT`, `--mde-com2 ENDPOINT`, `--mde-com3 ENDPOINT` | Device Emulator: the serial ports, each `off`, `pty`, `tcp:PORT` or `unix:PATH`. |
| `--mde-infrared ENDPOINT` | Device Emulator: the infrared port, with the same choices. |
| `--mde-sync off\|dma\|serial` | Device Emulator: ActiveSync over DMA or COM1. |
| `--rapi-listen unix:PATH\|tcp:PORT` | Device Emulator: let local programs use the built-in ActiveSync connection. Off by default. |
| `--mde-storage 32\|64\|128` | Device Emulator: WM5 and WM 6.x Storage in MiB for a new machine, patched into its NOR (WM 6.x) or its SDRAM image (WM5). On WM 6.x 64 needs 128 MiB of RAM and 128 needs 192; WM5 keeps 128 MiB for programs, so 192 and 256. |
| `--mde-screen WxH`, `--mde-edition pocketpc\|smartphone` | Device Emulator: screen size and keys for a new machine on an image Frond doesn't recognise, with `--any-firmware`. Sizes: 176x220, 240x240, 240x320 (default), 240x400, 320x240, 320x320, 480x480, 480x640, 480x800, 480x854, 800x480. The session records them. |
| `--mde-bar phone\|numbered\|numbered-below` | Device Emulator: the Pocket PC button bar. `phone` (default) is the SDK skin's, the other two (Four buttons in the apps) have Buttons 1-4. Smartphone images keep their keypad. |
| `--mde-cellular off\|local\|PORT:PEER` | Device Emulator: the cellular radio on COM1, on its own (`local`) or linked to another machine through two free loopback UDP ports. Needs an image with the radio driver. |
| `--mde-audio-route N` | Device Emulator: the audio route bits, 0 to 7: 1 Car Kit, 2 Headset, 4 Speaker. |
| `--zaurus-usb-probe` | Attach a virtual USB host and log enumeration. |
| `--zaurus-usb-storage-probe` | In stock Zaurus Drive mode, read capacity and the first sector of the selected device. |
| `--zaurus-usb-storage-write-check LBA OLD NEW` | In stock Zaurus Drive mode on disposable media, compare the selected nonzero sector to OLD, replace it with NEW if it matches and read it back. Both files must contain one 512-byte sector. |
| `--zaurus-usb-network-probe` | Attach the virtual USB network cable for stock PC Link USB (TCP/IP), without a file listener. |
| `--zaurus-pc-link-files PORT` | In stock PC Link USB (TCP/IP) mode, forward `127.0.0.1:PORT` to the guest file server's TCP 139 after DHCP. The listener closes with the cable. |
| `--work-folder DIR` | Run a session from elsewhere, in this empty machine folder. Its card files are copied there. |
| `--prepare-n900 NEW_FOLDER` | Build a new Nokia N900 machine from `onenand.bin` beside its prepared OTP and eMMC files. Use an absolute path for the output folder. |
| `--card-swap` | Load a session whose card files the launcher changed while it was off. A slot with another card, the same card changed elsewhere, or none comes up ejected, and the card there now goes in once the Palm has run 500 ms awake (5 s at most), with a `card` event. |
| `--card-identity HEX` | With `--card-swap`, the identity of the first SD card or Memory Stick put in, as 64 hex digits (its 32 descriptor bytes, as in `card.json`). |
| `--card-protected` | With `--card-swap`, the first SD card or Memory Stick put in is write protected. |
| `--sd2-card-identity HEX` | With `--card-swap`, the identity of the card put in the Zodiac's second SD slot. Without it, a changed card in that slot is left for `sd2-put-in`. |
| `--sd2-card-protected` | With `--sd2-card-identity`, the second SD card put in is write protected. |
| `--ram-size MB` | RAM size, 16 or 32. |
| `--mips N` | A fixed core clock in MHz (Uncapped passes 3000). Default: the device's own clock, as the guest sets it (CCCR and CLKCFG on the PXA devices). |
| `--emulated-time` | Every guest second gets the full clock, however slow the host, and input replay times are guest time. A slow host runs slower in wall time instead of giving the guest fewer cycles. For tests. |
| `--no-host-wait` | With `--emulated-time`, run guest time as fast as the host can, also while the guest sleeps. The guest's cycles stay the same. For tests. |
| `--view-turn program\|window` | What turns the picture of a device whose OS turns its screen (the Zodiac): `program` keeps it upright for the running program, `window` for the window's shape. Default `program`. |
| `--audio-period FRAMES` | Host audio period, 64 to 8192. Default 512. Low-latency audio sizes its limits from it; Android passes 1024 or more. |
| `-q`, `--no-sound` | Start with audio off. |
| `--no-rumble` | Zodiac: turn rumble off (the machine setting Rumble off), on game controllers and in the window. |
| `--no-host-gpu-3d` | Dell Axim X51v in Fast: run OpenGL ES through the guest's own driver instead of the host GPU (the Host GPU 3D setting turned off). |
| `--controller-map MAP` | Game controller buttons for the device's buttons, as `KEY:BUTTON,...` with SDL button names, or `none`. Entries the device can't use are dropped. |
| `--controller-listen` | Print each game controller button as it is pressed, for 60 seconds, then exit. Takes no session. |
| `--direct-stick` | Zodiac, Fast engine only: the ROM takes each stick sample as it is, without its filter. |
| `--music-hooks` | Zodiac: catch the games' MIDI music calls and print them on standard error. |
| `--music-soundfont FILE` | Zodiac: play the games' MIDI music through this SoundFont 2 file. Turns the music hooks on. |
| `--music-midi-out PORT` | Zodiac: send the games' MIDI music to this MIDI output port, given as its number or part of its name from `--music-midi-ports`, or `virtual` for a port of Frond's own. Turns the music hooks on. |
| `--music-midi-ports` | List the MIDI output ports and exit. |
| `--fast-audio`, `--experimental-fast-audio` | Preview one qualified TX, E2, E3 or Zire 72 stereo stream before the firmware audio queue. The E3 and E2 de-NVFS image use the HAL path with an ARM stream-start verifier and no Thumb queue hooks. |
| `--low-latency-queue` | The `--fast-audio` queue limits without the preview, on any device and firmware: low startup thresholds, and the 120 Hz slice and pending caps of 6 and 4 host periods (3072/2048 frames at the default 512) while non-silent frames were queued in the last 100 ms. The frontends pass it for Low-latency audio on ARM devices with sound when the firmware is not qualified for the preview, including modified E3 images, the TG50 and the rx1950. |
| `--gdb PORT` | Wait for GDB on 127.0.0.1:PORT before running, see [GDB and PACE monitor](#gdb-and-pace-monitor). |
| `--fault-history LIST`, `--fault-history-file FILE` | HP 360LX: write the last instructions to the terminal or FILE each time the guest takes one of these faults, see [SH-3 on the HP 360LX](#sh-3-on-the-hp-360lx). |
| `--serial off\|pty\|tcp:PORT\|unix:PATH` | Connect the serial port to a host PTY, a loopback TCP listener or a Unix socket, see [Connections](#connections) (one client at a time). The Psions also take `modem`, `printer` (raw serial) and `plp-printer` (Printer via PC). |
| `--usb off\|pty\|tcp:PORT\|unix:PATH` | Same for the USB HotSync port, through a built-in USB host. |
| `--usb drive:tcp:PORT\|drive:unix:PATH` | On the Tungsten T5 and LifeDrive, serves the disks of drive mode to an NBD client on `127.0.0.1:PORT` or the Unix socket. Turn on Drive Mode in the Palm first. Exports are named by LUN, `0` for the internal disk. An export goes away when Drive Mode is turned off or the disk is taken out, connect again after that. |
| `--irda off\|pty\|tcp:PORT\|unix:PATH\|phone\|printer\|sync` | Same for infrared SIR bytes, or `phone` for the core's mobile phone (the `irPhone` capability), `printer` for its IrDA printer or `sync` for IR HotSync to the Sync Manager (Palm OS devices). Not with the infrared keyboard. |
| `--bluetooth off\|SOCKET` | Connect the virtual radio to a local H4 controller Unix socket (such as `btvirt`). |
| `--sync-folder DIR` | Use this directory for Sync Manager profiles. |
| `--sync-machine KEY`, `--sync-profile NAME` | Use the key to remember the handheld's assigned profile, or name a profile for this run. |
| `--sync-user NAME`, `--sync-network` | Set the name given to a new Palm on its first HotSync, or route Network HotSync to the built-in Sync Manager, respectively. |
| `--desktop-socket PATH` | Connect to the desktop launcher's control socket, see [Control socket](#control-socket). Not with `--run-for` or `--script`. |
| `--pc-link-cable` | Attach the virtual PC link cable for a Sony Ericsson P-series phone or Nokia Communicator. |
| `--test-palm-wifi` | Refuse session saves, for Palm Wi-Fi Card test runs. Needs `--desktop-socket`, not with `--save-on-disconnect`. |
| `--save-on-disconnect FILE` | Save the session to this absolute path if the control socket closes without a `quit`, then exit, 1 if that save failed. Holds `FILE.core` locked for the run. Needs `--desktop-socket`. |
| `--script FILE` | Run console commands from a file at start. One per line, `#` starts a comment. |
| `--display WxH` | Display mode, if the device supports it: 160x160, 160x240, 240x240, 240x320, 320x320, 320x480, 480x480 or 480x720. |
| `--window-scale N` | Window scale in screen pixels per guest pixel (1, 1.25, 1.5, 1.75, 2, 2.5, 3, 3.5 or 4). By default Frond picks the largest scale up to 2 that fits. The desktop doubles its scale for 160-pixel screens. |
| `--small-window` | Same as `--window-scale 1`. |
| `--window-hidden` | Start with the window unmapped, for the desktop app to embed. The `window-show` command maps it. |
| `--window-fit MODE` | Fit the device to a resizable window: `fit`, `whole` or `fill`. |
| `--window-background RRGGBB` | Colour around a fitted device. Default 000000. |
| `--smooth-lcd` | Smooth pixels instead of sharp nearest-neighbour. |
| `--hide-keyboard` | Hide the TG50 keyboard. |
| `--hide-buttons` | Start without the device's button bar art and keys. |
| `--gamepad on\|off` | TG50: the CLIÉ game controller plugged in or out at start, over the session's state. Without it the session's state stays. |
| `--jog-controls hidden\|screen\|keyboard` | TG50 jog controls: hidden, left of the LCD, or left of the keyboard. Default `screen`. |
| `--hide-jog-controls` | Same as `--jog-controls hidden`. |
| `--jog-controls-landscape hidden\|beside\|under\|over` | TG50 jog controls in landscape with the game controller: hidden, left of the left grip, or turned on their side under or over the screen. Default `beside`. |

For a headless run set `SDL_VIDEODRIVER=dummy` and `SDL_AUDIODRIVER=dummy`.

`frond --card` makes, imports, exports, settles or checks a card file without starting a machine:

```sh
frond --card make sd|ms|mspro SIZE OUTPUT
frond --card import IMAGE sd|ms|mspro OUTPUT
frond --card export CARD IMAGE
frond --card settle CARD
frond --card discard CARD
frond --card verify CARD
```

SIZE is in MiB for an SD card or a Memory Stick Pro and in MB for a classic stick, within what some device takes. Import takes a raw SD or Pro image, a `.frondms`, or a raw classic stick image (its logical blocks in order, which get fresh boot blocks). The output is a settled card file (`.frondsd`, `.frondmsp` or `.frondms`) or, for export, a raw image; a classic stick exports its logical blocks, or a version 2 `.frondms` when IMAGE ends in `.frondms`. It's written beside OUTPUT and renamed into place, so a failed or cancelled run leaves nothing and an existing file stays. Settle finishes a change cut off beside a card file (below), discard first drops a standalone journal that doesn't fit the card, with its pending list, then settles, and verify checks every byte of one against its CRCs without changing it. Settle and verify also take a machine's `nand.frondnand`. Standard output has `progress DONE/TOTAL` in bytes at each whole percent, then `ok KIND BYTES` (`ok image BYTES` for export, `ok settled GENERATION` for settle and discard, `ok verified GENERATION` for verify) or `error CODE MESSAGE`. The exit status is 0, 1 on failure or 2 on bad use. SIGTERM or SIGINT cancels. Codes: `usage`, `size`, `read`, `image`, `same`, `unsettled` (a machine's save journal beside the card, or a change that doesn't fit it), `busy` (the card is open in Files), `space` (the folder needs the output plus 16 MiB free), `write`, `cancelled`.

The card files, journals, settle rules and session media are in [Storage formats](#storage-formats).

`frond --zaurus-cf` builds a sparse Zaurus internal CF from a Sharp HDD1 archive (`.tar`, `.tar.gz` or `.tgz`) and its factory seed, with no host tools. The desktop's **Create a CF image** runs it:

```sh
frond --zaurus-cf --hdd1 ARCHIVE [--size-gb 4-32] [--font-rom CS0] [--require-fonts] [--progress] --output IMAGE
```

Pass `--device sharp-zaurus-sl-c3100` or `--device sharp-zaurus-sl-c3200` to build the later layout from an HDD1 archive or TRIsoft SYSPART ZIP. Omitting `--size-gb` uses the model's stock capacity, 4 GB or 6 GB. For SL-C3000, `--font-rom` fills the empty LC Fonts from an 8 MiB CS0 dump. Without it they get the look-alike fonts from `tools/make-zaurus-lcfonts.py`. `--require-fonts` refuses an archive that still has no LC Font files. With `--progress`, standard output has `progress PERCENT` lines. Errors go to standard error and the exit status is 1. An existing output is refused, and a failed run leaves nothing.

`frond --zaurus-maintenance --nand FILE` checks whether a Zaurus NAND, raw or a Sharp DBK backup, has Sharp's update mode. It prints `update mode: yes` or `update mode: no` and exits 0 or 1. With `--dbk BACKUP --output FILE` it copies the update mode from a DBK of the same model into a new NAND image; it won't replace an existing file.

The desktop launcher `frond-desktop [session]` takes `--core PATH` (the emulator to run, found beside it or in `/usr/lib/frond` by default), `--core-68k PATH` (the same for 68k devices like the Palm IIIx or m515, default `frond-68k` beside the ARM core), `-h` and `-v`.

## Storage formats

Every medium a machine keeps outside its `.frond` is a container file in the machine's folder, written and settled by one library (`src/common/storage/`) that the core, `frond --card`, the desktop app and Android (through `libfrondcard.so`) all use.

| Medium | File | Magic | Side region |
|---|---|---|---|
| SD card | `sd.frondsd` | `FRONDSD\0` | none |
| Memory Stick Pro | `ms.frondmsp` | `FRONDSD\0` | none |
| Classic Memory Stick | `ms.frondms` | `FRONDMS\0` | boot blocks, extra bytes, location map, spare slots |
| Internal NAND (T\|X, E2) | `nand.frondnand` | `FRONDNA\0` | spare bytes of every page |

### Container

A 64-byte header, little endian, then the stored bytes, then for version 2 a CRC table.

| Bytes | Version 1 | Version 2 |
|---|---|---|
| 0-7 | magic | magic |
| 8-11 | version 1 | version 2 |
| 12-15 | sector size, 512 | sector size, 512 |
| 16-23 | payload bytes | payload bytes |
| 24-27 | CRC32 of the payload | header CRC: the header with this field zeroed, then the table |
| 28-35 | zero | content generation |
| 36-43 | zero | table offset, 64 + stored bytes |
| 44-47 | zero | chunk size, 1 MiB |
| 48-55 | zero | side region bytes |
| 56-63 | zero | zero |

The payload is the medium's logical sectors. With a side region the stored bytes are the payload, zeros to the next 1 MiB boundary, then the side region; without one they're just the payload. The table has one CRC32 per 1 MiB chunk of the stored bytes, the last one short, so the padding and side region are checked too. Only SD and Pro files can be version 1, and the classic stick and NAND magics need version 2 with a side region. Payloads are at most 2 GiB. A load checks the header CRC and every chunk, and refuses the file if one is wrong. The generation goes up by one at every save and every Files visit that changes something.

### Journals

A change is never written straight over a container. `CARD.journal-N` takes the file to generation N:

- Header, 64 bytes: `FRONDJNL`, version u32 (2), flags u32 (bit 0 standalone), stored bytes u64, from generation u64, to generation u64, record count u64, table count u64, 8 zero bytes.
- Records: stored-bytes offset u64, length u32, the bytes.
- The whole new chunk table.
- Trailer, 16 bytes: `FRONDEND`, CRC32 of everything before it, zero u32.

A journal is written as a temp and renamed, so one under its own name is complete. A session journal comes from a machine's save and is replayed only by a load of the `.frond` at N; version 1 journals from older saves are read as session journals. A standalone journal comes from Files and is replayed whenever the card is settled. A save that writes the whole medium (its first save, or a conversion) writes `CARD.journal-N.full` instead, a whole copy at N, which a load of that `.frond` renames into place.

Files writes each change in three steps, holding an open file description lock on the card (which Android's `FileChannel` lock also sees):

1. Before data goes into a chunk, its number goes into `CARD.journal-N.pending` (`FRONDJP1`, stored bytes u64, generation u64, then a u32 per chunk), fsynced. Data only goes into clusters the FAT calls free.
2. The data is fsynced, then the FAT and folder sectors and the new table go into a standalone journal, written as `.frondsd.tmp-edit-CARD-XXXXXX` and renamed.
3. The journal is applied in place with the header, then the journal and pending list go.

Earlier Android versions left `CARD.files-intent` and `CARD.files-commit` instead; those are still settled.

### Settle

Settle finishes whatever a crash left beside a container, and runs before every load, move, export, Files visit and `frond --card` command. In order:

1. Old Android `.files-commit` and `.files-intent`.
2. Standalone journals, replayed at their from or to generation.
3. Pending lists with no journal: the listed chunks' CRCs and the header are rewritten at N (only free space changed, so the change isn't there). Leftover standalone temps go.
4. With a `.frond` to load, its save: a session journal or `.full` copy to the generation the `.frond` names. Other journals go once the card is at that generation.

Steps 1-3 take the card's lock, so a card open in Files is left alone (`busy`). Each step is safe to repeat after a crash in it. Settle refuses rather than guesses, and leaves the files as they are:

| Found | Code | Message |
|---|---|---|
| A standalone journal of another size or generation | `mismatch` | The card has an unfinished change that doesn't match it. |
| A pending list of another size | `mismatch` | The same |
| A pending list or journal beside a header that doesn't parse | `image` | The card file is damaged. |
| A session journal or `.full` with no `.frond` loading it | `unsettled` | The card has an unfinished save. Open its machine once to finish it. |

Discard unfinished change (Cards and Files in both apps) and `frond --card discard` drop the mismatched journals and pending lists, then settle. A journal name whose generation doesn't fit in 64 bits isn't taken as a journal; a load at the card's generation removes it with the other stale files.

### Classic Memory Stick

A version 2 `ms.frondms` keeps every byte the Sony driver can see. The payload is the logical blocks in order, 494 in the first 512-block segment and 496 in each later one, so logical sector = block x pages per block + page. The side region holds the data of physical blocks 0 and 1 (the boot blocks), the 9 extra bytes of every physical page, a u32 location per physical block (erased, boot, a logical slot or a spare slot) and the spare slots, one block each. The block the driver uses for a logical block, by its holder rule (overwrite bit clear wins, then the higher block), always sits in that logical block's slot. Other written blocks go in the spare slots, then in unused logical slots.

| Size | Blocks | Pages per block | Files formats it as |
|---|---|---|---|
| 4 MB | 512 | 16 | FAT12 |
| 8 MB | 1024 | 16 | FAT12 |
| 16 MB | 1024 | 32 | FAT12 |
| 32 MB | 2048 | 32 | FAT12 |
| 64 MB | 4096 | 32 | FAT12 |
| 128 MB | 8192 | 32 | FAT16 |

A 128 MB stick takes 136.6 MB. A new stick (`frond --card make ms`, `ms-create`) has every logical block in its home block with zero data and no file system, so Palm OS asks to format it. On a stick of erased blocks the TG50 driver reads every page of each free block before it uses it, which takes about 50 s at 128 MB.

A version 1 `ms.frondms` (the physical pages with their extra bytes, and a change counter at bytes 32-39) still loads, and its next save writes version 2 at the counter plus one.

Files writes a stick as the driver does:

- It opens only a settled stick: each logical block claimed by at most one block, and that block in its slot. Otherwise it asks for the stick to go in the TG50 once.
- A held logical block is written in place. One nobody holds gets a free block in its segment, searched forward from its home block, with `f8 ff Lhi Llo ff ff ff ff ff` in the extra bytes of every page and zeros in the pages it doesn't write. Blocks in the disabled-block table are never used.
- A stick with no partition table or boot sector, whose held blocks are all zeros or all 0xff (made by Frond, or mounted once in a TG50 and never formatted), is blank. Files formats it the first time it opens it writable, with the driver's layout: one MBR entry, the boot sector, 1 reserved sector, 2 FATs, 512 root entries, media byte f8, a hidden read-only `MEMSTICK.IND` in the root and the rest of the root zeroed. Read only, it says the stick is blank.

### Internal NAND

The T|X, E2 and E3 keep their NAND in `nand.frondnand`: the 512 main bytes of each 528-byte unit in page order as the payload, then the 16 spare bytes of each in the side region (a 2112-byte T|X page is 2048 main and 64 spare, the same split). Saves journal it like a card, and settle and verify take it. It can't be opened in Files: databases go in and out through Internal. `--nand` and `save-nand` keep the raw page format.

The iPAQ 210 keeps its 256 MiB NAND in the same container with 2048 main bytes and 64 spare bytes per page, for 264 MiB raw. To cold boot, pass `HPImage.bin` as the firmware argument. To reopen, pass the machine folder or the `.frond` file with its NAND beside it.

### Session media

From version 7 a `.frond` holds bounded state and a media section describing each container beside it, one 100-byte descriptor per medium (92 bytes in version 7):

| Bytes | Field |
|---|---|
| 0-3 | kind: 1 SD, 2 classic stick, 3 Pro, 4 NAND |
| 4-35 | file name, zero padded |
| 36-39 | inserted, 0 or 1 |
| 40-43 | write protected, 0 or 1 |
| 44-75 | identity, the card's 32 bytes (unused for NAND) |
| 76-83 | logical bytes (NAND: main bytes) |
| 84-91 | physical bytes (NAND: raw bytes with spare) |
| 92-99 | content generation (version 8 on) |

A load settles each file to its descriptor's generation and checks its size and CRCs, and refuses the session if one doesn't match. Version 9 adds kind 4, so the NAND leaves the `.frond`. Version 8 and older sessions load their NAND from the `.frond`, and the next save writes version 9. Every device saves version 9.

### Exported sessions

The desktop's Export writes the machine folder with the NAND packed as `nand.frondnand.gz`: a gzip file (deflate, no name or time) of the whole container. The other files go as they are, settled. A T|X folder of about 160 MB exports at about 43 MB, an E2 at about 9 MB. Android exports a zip, which deflates every file, so its NAND stays `nand.frondnand` inside. Both apps import either.

Unpacking checks the gzip CRC and size, stops at the size the container header describes (a NAND at 256 MiB), then checks every container CRC, writing a temp that is renamed only when all of it is right. A load of a folder with only `nand.frondnand.gz` unpacks it the same way, removing the `.gz` once the plain file is in place.

## Console commands

The core reads these from the terminal and from `--script`. A command with no argument takes none.

| Command | Meaning |
| --- | --- |
| `help` | List the commands. |
| `quit`, `exit` | Quit. |
| `set-mips N` | Set a fixed core clock in MHz. |
| `input-replay FILE` | Load an input replay; its times start now and it replaces any pending replay. A bad file leaves the old one. |
| `hold-state` | Show the Hold switch. |
| `hold on\|off` | Set the Hold switch (TG50). |
| `audio-on`, `audio-off` | Turn audio on or off. |
| `cradle [attached\|detached]` | Show whether the guest is docked or change the manual cradle setting. A virtual USB cable also docks the guest. |
| `cradle-button [down\|up]` | Read, hold or release the cradle's HotSync button. |
| `headphones [in\|out]` | Read or change whether headphones are plugged in. |
| `sibo-ssd [insert A\|B [NAME] \| eject A\|B \| create NAME ram\|flash1\|flash2 KIB \| import NAME ram\|flash1\|flash2\|rom IMAGE]` | SIBO SSDs in the machine's `cards` folder. With no argument, show the door and both slots. `insert` without a name takes `sibo-a` or `sibo-b`. Needs a machine folder or `--work-folder`. |
| `sibo-ssd-door open\|closed` | Open or close the SIBO SSD door. |
| `mic-tone HZ\|off` | Feed a test sine wave to the microphone or remove the test source. |
| `pcm-capture PATH\|off` | Write raw 44.1 kHz stereo PCM from the board, or stop and print a summary. |
| `mount IMAGE` | Insert an SD card image. The built-in help says "Unmount SD card." |
| `cf-card`, `save-cf` | Show the CompactFlash card or pass `in` or `out` to change the slot. Pass an output image path to `save-cf`. |
| `cf-network` | Read the iPAQ 210 CF adapter or pass `off`, `ne2000` or `ethernet`. Eject CF storage first. |
| `cf-camera`, `cf-modem` | Show the BE-300 card state or pass `in` or `out`. Use `cf-network ne2000` or `cf-network off` for Ethernet. All share the storage slot. |
| `ipaq-wifi` | Read the iPAQ 210 virtual Wi-Fi state or pass `on` or `off`. |
| `ipaq-usb-host` | Read the USB dock or pass `off`, `keyboard`, `mouse`, `printer` or a raw flash drive image path. Use `key MODIFIERS USAGE` or `move BUTTONS DX DY` to send HID input, or `save PATH` to write raw printer output. |
| `usb-power` | Read iPAQ 210 USB cable power or pass `in` or `out`. |
| `sd-take-out`, `ms-take-out` | Leave the ejected card or stick settled in the machine folder's card file and empty the slot. Prints its identity and `protected` or `writable`. |
| `sd-put-in IDENTITY [protected\|writable]`, `ms-put-in ...` | Insert the card file in the machine folder as a new card with that identity. |
| `sd2-take-out`, `sd2-put-in IDENTITY [protected\|writable]` | The same for the Zodiac's second SD slot. |
| `unmount` | Eject the SD card. |
| `reset` | Soft reset. |
| `reset-no-ext` | Reset with Up held, so extensions don't load. |
| `reset-hard` | Hard reset. Erases the device. |
| `rotate` | Rotate the view 90 degrees. |
| `save-session FILE [CARD]` | Save the session, and the SD card image as well if CARD is given. |
| `save-sd IMAGE` | Save the SD card image. |
| `save-nand IMAGE` | Export the raw NAND with its spare bytes. |
| `dump-mmu` | Print the MMU mappings. |
| `os-version` | Ask the Palm for its OS version. |
| `set-auto-off SECONDS` | Set the auto-off time until the next reset, 0 for never. Not on the TG50. The built-in usage line leaves out the argument. |
| `install FILE` | Install a PRC or PDB. |
| `launch NAME` | Launch an app by its database name. |
| `db-list` | List the RAM databases. |
| `db-export FILE` | Export the RAM databases to a ZIP. |
| `db-export-rom FILE` | Export RAM and ROM databases (not the PACE cache). |
| `db-export-all FILE` | Export every database. |

`install` (here and on the control socket) runs where the app in front next asks for an event. On the T|X, Zire 72, Zire 21 and 71, Treo 600, Tungsten T, T2, E, T3, T5 and LifeDrive an app waiting for input with no timeout, like Memo Pad, is woken first through EvtWakeup, as an interrupt would, and gets a nilEvent; `launch` and the `db-` commands do the same. After it, as after a HotSync, the app with the database's creator gets `sysAppLaunchCmdSyncNotify` unless it's in front, and an app installed while the launcher shows makes the launcher reopen with it listed. Over the control socket the notify and the launcher reopen wait until 0.5 s after the last `install`, or until the next other command, quit or a lost connection, and then run once for the whole batch. Another app in front stays, and so does a launch already under way.

The commands you start wake a sleeping Palm first with a power button press, here and on the control socket: `install`, `launch`, `set-auto-off`, the `db-export` commands, `launch-app`, `delete-db`, `export`, `export-db`, `db-list wake` and the Memory Stick file commands. No press is added while one from the host is held or queued. The guest runs until it's awake and takes host calls, 5 guest seconds at most. `db-list` and `os-version` leave it asleep. A Palm still asleep refuses the command, saying so (`asleep` on the control socket).

### Magic Cap

Start a PIC-2000 or Envoy 1.0 with its ROM file or a saved session. Envoy pt4 takes `--any-firmware` at raw import. Both devices use Exact.

Use `magiccap-card` with `insert`, `package`, `export` or `eject` to manage the two SRAM slots. Use `magiccap-link` to connect the serial helper, list or install packages, make a full backup or sync the assigned profile. The PIC-2000 also supports deleting packages and restoring backups. Suspend before swapping the staging card. Disconnect Frond Link before using raw serial.

## Input API

`frondInput::HostInput(type)` in `core/src/common/HostInput.h` selects the keyboard, controller targets, analogue stick and wired remote from the profile. Android keeps key numbers and desktop keeps SDL names. `frondInput::Pointer` in `SdlInput.h` identifies touch and mouse events and their duplicates on the event thread. The existing handlers own held keys, hit testing and delivery to the guest.

## Audio API

`frondAudio::HostAudio(type)` in `core/src/common/HostAudio.h` gives the speaker, microphone and headphone choices, the jack command and the low-latency options. Android uses the same profile through `HostAudio.Profile`. Volume belongs to the guest. Send its volume keys through the usual controls or use the Zaurus remote through MachineControl.

Boards send playback to AudioQueue. For recording, attach an AudioInputSource and report AudioInputDemand on the emulator thread with the codec route (internal mic, external mic or analogue input) and sample rate. Keep demand active through a call, including silence. The host returns silence until capture starts.

`microphone-state` reports whether capture is armed. The SDL event thread opens the input on demand and closes it after 1.5 seconds idle. Samples are discarded as soon as demand ends. Backgrounding or turning the microphone off disarms it and drops queued samples.

## Location API

Use `frondLocation` in `core/src/common/Location.h` after checking the receiver on the device. `listen` needs a foreground host source and permission. `remaining` takes monotonic times in milliseconds. A stale or invalid sample has no time left. Send `unavailable` for no fix, or an empty argument on `springboard-host-fix`. Keep positions in private command arguments and the live location display.

Manual settings survive a save. A host receiver waits for a fresh fix after reload. Bluetooth GPS reads only a chosen NMEA file, one epoch per second, through `frondGpsReadEpoch` in `LocationReplay.h`. Losing a host fix never starts replay.

## Machine control API

Use `frondControl::MachineControl(type)` in `core/src/common/MachineControl.h`. Android’s `MachineControl.request` uses the same device profile by ID. These functions only prepare commands. The caller owns the link, checks live state and sends a request only when the control is available.

- `supports(action)` checks the profile. `request(action, on, value)` returns a command and argument or `Unsupported` or `Invalid`. Android’s `decide` returns the status and `request` returns null for a refused command. Confirm a destructive hard reset first. If the user chose to save, wait for the save to succeed.
- Power holds the key for 2,750 ms on the NAND Zaurus models, 250 ms on the HP 360LX and 80 ms elsewhere. The caller writes the replay to a private file and passes its path to `input-replay`. Both apps release a Zaurus remote button 400 ms after a successful press. Desktop retries a busy release after 100 ms.
- Switches send the requested position. Read the core’s reply before updating the display. Slider selects the startup argument. The board handles key wiring and live display changes.
- Use `BatteryLaunch` for `--battery`, `Battery` for the live query and `BatterySet` for changes. `externalPowerLabel` selects the switch title. Sleep and wake use the power key. Newton’s `backupBattery` checks the launch option only (0 to 100).
- `batteryState` reads charging support. `battery` formats a fixed level, maximum or the last host reading. Both apps use 0 to 100 percent in whole numbers. Desktop pages by 10, Android rounds the slider value on release. Host readings and the saved charging choice stay with the app.
- Both apps replace file name punctuation in the machine label before calling `screenshotName`. It rejects unsafe name components. Desktop quotes the destination in a snapshot replay. Android captures the surface with PixelCopy. Neither app accepts replay line breaks or directory traversal.

## Control socket

The desktop app listens on a Unix socket and the core connects to it with `--desktop-socket`. Only the emulation thread serves requests, one at a time.

When the socket closes the core exits. The desktop passes its working session with `--save-on-disconnect`, so if Frond is killed or crashes the core saves there first, on the emulation thread as a `save` request would. It doesn't save after a `quit`, one still waiting to be read included, or when a bad request broke the protocol. A failed save exits 1. Both cores ignore SIGPIPE, so a dead Frond's output pipes don't stop the save.

For the whole run the core holds an `flock` on `FILE.core` (`<name>.frond.core` beside the session), which the kernel frees when it exits. A second core on the same session is refused. Frond counts a session whose `.core` is held as in use, like one whose `.lock` is held: starting it says it is still saving, and reconcile, the stale temp and work cleanup, rename, delete and duplicate leave it alone. On xcb the embedded Palm window is in Frond's X save set, so it goes back to the root window rather than being destroyed when Frond dies.

Lines are tab separated and end in a newline.

| Direction | Line |
| --- | --- |
| Request | `ID TAB command TAB HEX` |
| Reply | `ID TAB ok\|error TAB code TAB HEX` |
| Event | `0 TAB event TAB name TAB HEX` |

`ID` is 1 to 20 digits and not 0. `HEX` is the UTF-8 argument or message as lowercase hex, empty for none. A zero byte is refused. The input queue is 32 KB. The next request is taken once the last reply is sent. Replies with several lines (`db-list`, `ms-files`) put them in the message. A path is always absolute. A command that takes no argument fails with `argument` if given one.

Three requests with ID 0 get no reply: `cancel-files` (argument is the job ID of a running file job), `job-answer` (see [Sony Ericsson PC link](#sony-ericsson-pc-link)) and `panel-visible` (`on` or `off`).

During organiser sync, a `sync-match` event asks whether two records are the same. Its JSON has a question `id`, the record `kind`, the fields on the `computer` and `device`, and an array of `allowed` choices. Keep this data out of logs. Send `job-answer` with ID 0 and the argument `match ID CHOICE`, using the question ID and one of `handheld`, `computer`, `both` or `defer`. Closing the question sends `defer`. An empty event closes it without an answer.

Commands that touch files or the guest pause audio while they run and don't catch up the lost time.

Error codes seen across commands: `argument`, `unsupported` (the device lacks it), `not-ready` (the Palm isn't at a point where it can take the call, try again), `asleep` (the Palm is asleep, see above), `busy`, `empty`, `cancelled`, `timeout`, `command` (unknown) and `failed`.

### Events

| Event | Message |
| --- | --- |
| `ready` | The core has connected. |
| `close` | The user closed the window. The launcher decides what to do. |
| `sd-progress` | `done total` in bytes, at each whole percent of an SD or Memory Stick create, import or export. |
| `card` | `inserted` for the first SD slot or Memory Stick, or `sd2-inserted` for the second SD slot, when a card that `--card-swap` left ejected goes in. |
| `rumble` | `on` or `off`, sent while the Zodiac's guest rumble motor is on, Rumble is enabled and no game controller that can rumble is open, so the window can show it. |
| `attention` | Guest LED and vibration state, sent when it changes, for example `led=green vibrate=1`. |
| `sync` | Sync Manager status when it changes, or a failure starting a pending HotSync. |
| `shortcut` | A key pressed in the Palm window that belongs to the app, as `ctrl+s`, `ctrl+shift+s`, `ctrl+1` or `f12`: F11, F12, and Ctrl (with Shift) and a letter or digit. They never reach the Palm. With the infrared keyboard attached, Ctrl keys go to the Palm and only `f11` and `f12` are sent. |
| `pointer-press` | The time in ms of a mouse button 1 to 3 press in the Palm's X11 window, so the app can focus the embedded window with it. Both cores send it, on X11 only. |
| `winmo-apps`, `winmo-apps-error` | The reply to `winmo-apps`: the programs Windows Mobile has installed as the XML its Remove Programs query returns, or the error text. |
| `serial`, `usb`, `infrared`, `bluetooth`, `microphone`, `camera` | The new state, sent when it changes, for example a peer connecting or the camera going back to the pattern. |
| `window-scale` | The scale a `fixed:SCALE` window fit was brought down to so the device fits, in window units per device pixel. `0.000000` once it no longer is. |
| `controller` | `on` or `off`, sent when the first host game controller is connected or the last one goes, so the app can hide the touch controls. |

### State and guest commands

| Command | Argument | Success reply |
| --- | --- | --- |
| `device-state` | | `device`: profile name |
| `window-id` | | `window`: `x11 ID`, the decimal X11 window id the app can embed. `unsupported` when the window isn't an X11 window (Wayland, the dummy video driver). `--window-fit fit` (or `whole` for whole steps, `fill`) makes the Palm follow the window's size; the desktop app uses `fit`. |
| `window-layout` | | `layout`: `x y width height windowWidth windowHeight`, where the fitted device sits in the window and the window's size, both in the window's own units. `unsupported` without a window. Only `frond`. |
| `window-show` | | `window`: `shown`. Maps a window that started with `--window-hidden` and could not be embedded. `unsupported` without a window. |
| `app-active` | `on` or `off` | `app-active`: tells the core whether the desktop app has the focus, for the game controller and held inputs (`off` releases them unless the Palm window has the keyboard focus). |
| `controller-map` | `KEY:BUTTON,...` or `none` | `controller-map`: applies the map as `--controller-map` does and returns it as the core keeps it. `unsupported` on devices that take no game controller. |
| `rumble` | `on` or `off` | `rumble`: turns the host rumble on or off while the machine runs, as `--no-rumble` does at start (game controllers and the window's cue on the Zodiac, the window shake on `frond-68k`). `frond-68k` always accepts it. The game controller calls stay on the SDL thread; the command only sets the flag the loop reads. |
| `power-state` | | `power`: `asleep` or `awake`, then `wakes=N`, the wakes from sleep since the core started. Not on `frond-68k`. |
| `guest-ready` | | `guest-ready`; `not-ready` until Palm OS is at an application-call boundary |
| `speed-state` | | `speed`: `N MHz, limit N MHz, N%, N underruns` (the Zodiac's figures are MIPS) |
| `guest-orientation` | | `orientation`: `portrait`, `landscape`, `reverse-portrait` or `reverse-landscape` (TX only; `unknown` if unreadable) |
| `save` | file | `saved` |
| `install` | file (PRC or PDB) | `installed`, or `needs-reset` (reset to finish). Errors: `corrupt`, `memory`, `open`, `overwrite`, `unsupported`, `not-ready`, `read` |
| `install-copy` | file (any file) | `copied`. Windows CE devices only (`unsupported` elsewhere): copies the file into the top folder of the SD card, which the guest sees taken out and put back. `install` does the same on these devices and replies `autorun` for a CAB, which it also sets to start the guest's installer; `install-copy` never starts one. Errors `no-card`, `folder`, `ejected`, `protected`, `read`, `card`, `card-out` (the card couldn't be put back). |
| `launch-app` | database name, up to 31 bytes | `launched`; errors `launch`, `not-ready` |
| `applications-list`, `applications-launch`, `applications-install`, `applications-remove` | T\|X and IIIx (remove on T\|X only). List returns tokens, flags and hex names. Launch takes a token, install takes `- PATH` or a confirmed collision token and path, remove takes `TOKEN confirmed`. | A new list invalidates previous tokens. |
| `delete-db` | database name, up to 31 bytes | `deleted`; errors `missing`, `rom`, `running` (the open application), `open`, `delete`, `not-ready` |
| `export` | ZIP file | `exported`: all RAM databases |
| `export-db` | ZIP file, newline, database name | `exported`: that database |
| `db-list` | none, or `wake` | `databases`: a line per RAM database, `type creator attributes` as hex, then the hex name; error `asleep` unless `wake` |
| `input-replay` | file | `loaded`; error `replay` with the line |
| `replay-state` | | `running`, `paused` or `finished`, message is the last event time in ms |
| `replay-continue` | | `continued`: a paused replay goes on; error `not-paused` |
| `replay-snapshots` | | `snapshots`: comma list of `ok`, `no-frame`, `lcd-off` or `failed`, one per snapshot so far |
| `reset`, `hard-reset`, `rotate`, `audio-on`, `audio-off`, `quit` | | `done` |

### Device commands

State commands take no argument. Mode commands change the setting and reply with the new state.

| Command | Argument | Reply |
| --- | --- | --- |
| `hold-state` | | `hold`: `on`, `off` or `unavailable` |
| `hold` | `on` or `off` | `hold` |
| `hotsync` | | `hotsync`: pulls the connector's HotSync line low for 500 ms (T|X GPIO10, E2 GPIO4, Zodiac D22). With both the Zodiac cradle and cable detached, returns `cradle`. Right after a sync over the Sync Manager's USB route, while the device is still on the bus, the press waits until it leaves (at most 10 s). |
| `keyboard-state` | | `keyboard`: `attached` or `detached` |
| `keyboard-attach` | `on` or `off` | `keyboard`; `infrared` error if an infrared peer owns the UART |
| `keyboard-key` | hex scan code, space, `d` or `u` | `keyboard` |
| `gamepad-state` | | `gamepad`: `detached` (`detached busy` while host serial, infrared, the infrared keyboard or the USB cable has the connector), `unavailable` (not a TG50), or `attached` with the pad's phase (`waiting`, `plugging`, `identifying`, `identified`), `hold` when its Hold slide is on, and `ids=`, `replies=`, `sent=` counts |
| `gamepad` | `on` or `off` | `gamepad`: plugs the CLIÉ game controller into the TG50's connector or takes it out, while running; `busy` if serial, infrared or the USB cable has the connector |
| `gamepad-key` | `up`, `down`, `left`, `right`, `a`, `b`, `x`, `y`, `home`, `menu` or `hold`, space, `d` or `u` | `gamepad`; `detached` with no pad. `hold d` moves the Hold slide |
| `battery-state` | | `battery`: setting and charging state, or `unavailable` on devices without battery control. |
| `battery` | Same setting as `--battery` | `battery`: apply the setting and return it. |
| `psion-keyboard-state` | No argument | `layout` returns `uk` or `german` for the Series 5mx Pro. It sends the `psion-keyboard` event at startup and when the layout changes. |
| `psion-case` | None to read, `open` or `closed` to set | `hardware`: the Psion case switch (also available on the Series 7 and netBook). F11 toggles it in the stand-alone runner. |
| `headphones-state`, `headphones` | None to read, `in` or `out` to set | `headphones`: `in`, `out` or `unavailable` for a read on devices without this control. |
| `cradle-state`, `cradle-setting` | | `cradle`: `attached`, `detached` or `unavailable`. The first reads whether the guest is docked, including by USB. The second reads the manual setting. |
| `cradle` | `attached` or `detached` | `cradle`: change the manual setting and return whether the guest is docked. |
| `cradle-button-state`, `cradle-button` | None to read, `down` or `up` to set | `cradle-button`: actual button state, or `unavailable` for a read on devices without this control. |
| `sync-state`, `sync-profile` | None to read, profile name to set (empty to use the assigned profile) | `sync`: Sync Manager status. The profile change applies to the next HotSync. |
| `sync-start` | Empty, `local` or `network` | `sync`: start HotSync on USB or serial. Over USB the press goes in once the device comes up, or after 2 s (a Zodiac's USB only comes up once HotSync runs), and right after a sync it waits like `hotsync`. `local` also disables Network HotSync. With `network`, open the guest's HotSync app and return `network` with a prompt to tap Network HotSync. |
| `activesync-start` | `usb`, `serial` or empty for the configured transport, then optionally `ask` | `sync`: start ActiveSync on Windows Mobile. With `ask`, a device with no partnership and no saved answer waits at stage `partnership-question` for `activesync-answer`; without it, it pairs. |
| `activesync-answer` | `set-up` or `guest` | `sync`: answer the partnership question. `guest` syncs nothing and isn't asked again. `none` when no question is open. |
| `winmo-apps` | | `pending`: lists the installed programs over an ActiveSync connection it opens (USB, closed again after unless it was up), and sends the `winmo-apps` or `winmo-apps-error` event. Windows Mobile only; `busy` while an ActiveSync is open, `asleep`. |
| `voice-key` | `d` or `u` | `voice-key`: `down` or `up`. Holds or releases the voice or record key, on devices that have one. |
| `sd-wifi-insert`, `sd-wifi-eject` | | `inserted`, `ejected`: put the Palm Wi-Fi Card in the SD slot or take it out. `busy` if an SD card is in the slot, `empty` with no card to eject. `unsupported` unless the device can take the card (the Zire 72, the Tungsten E2, or an E3 with its known firmware). While it is in, `sd-state` reads `inserted wifi`, or `inserted wifi ejected` with an SD card also out, and `sd-eject` ejects it. |
| `sound-state` | | `sound`: `on`, `muted` or `off` |
| `sound-mode` | `on` or `off` | `sound` |
| `microphone-state`, `microphone-epoch` | | `microphone` |
| `microphone-mode` | `on`, `off` or `on-return:N` (arm when the Palm app returns to the foreground, N from `microphone-epoch`) | `microphone` |
| `camera-state` | | `camera`: `pattern`, `picture`, `webcam` or `frames`; `pattern` and why after a failure |
| `camera-mode` | `pattern`, `picture:PATH` (PNG, JPEG, BMP), `webcam:DEVICE` (V4L2 in YUYV, Linux desktop) or `frames` | `camera`; for `frames` the desktop file path or Android feed number |
| `display` | words `fit=`(`none` `fit` `whole` `fill`), `smooth=`(`on` `off`), `keyboard=`(`on` `off`, the TG50 and the Revos), `jog=`(`hidden` `screen` `keyboard`), `jog-landscape=`(`hidden` `beside` `under` `over`) | `display`: `queued`, applied once the app is in the foreground |
| `serial-state`, `usb-state` | | `serial`, `usb`: `off`, `pty PATH waiting\|connected`, `tcp PORT waiting\|connected`, `unix PATH waiting\|connected`, or `off` with an error; frond-68k's modem gives `modem idle\|dialling\|online 33600` |
| `serial-mode`, `usb-mode`, `irda-mode` | `off`, `pty`, `tcp:PORT` or `unix:PATH`. frond-68k also offers `ppp` for `serial-mode`, `modem` on devices with a snap-on modem and `keyboard` (the Palm Portable Keyboard) on devices with `serial_keyboard`. `irda-mode` offers `phone` with the `irPhone` capability and Palm OS 3.3 or later, `printer`, and `sync` (IR HotSync) on Palm OS 3.3 or later. | the state |
| `irda-state` | | `infrared`; the phone gives `phone idle\|linked\|dialling\|online 33600` |
| `irprinter` | `status`, `save ABSOLUTE_PATH` or `clear` | `irprinter`: any error text, then `attached\|off receiving\|ready bytes=N receiving=R last=LAST idle=MS` for the infrared printer (`irda-mode printer`): N is the held output `save` writes, R the bytes of a job still coming in, LAST the last save's result and MS the milliseconds since a byte arrived or a job ended (-1 with none) |
| `irda-stats` | | `infrared`: counters `rx= tx= rx_drop= tx_drop= pending= baud= rx_on= tx_on= power= sleeping=`; frond-68k gives `rx= tx= port=`; the phone gives `frames_in= frames_out= bad= connects= resent= timeouts=` (frond-68k with `port=` first) |
| `serial-stats` | | frond-68k: `serial`: the modem's `power=on\|off dtr=on\|off`, or `off` outside modem mode |
| `modem-sync` | none, or `off`, `pty`, `tcp:PORT`, `unix:PATH` or `sync` | frond-68k shows the modem's HotSync link. `sync` routes it to Sync Manager. |
| `bluetooth-state` | | `bluetooth` |
| `bluetooth-mode` | `off` or an absolute Unix socket path | `bluetooth` |
| `network-state` | | `network`: mode name |
| `network-mode` | `disabled`, `connected`, `timeout`, `disconnected`, `internet` or `wireless` | `network`; on the Dana (`usbWifi` capability) only `wireless` and `disabled`, which pick the Wi-Fi adapter or no device on the USB port; on the Dana Wireless (`builtInWifi`) only `wireless` and `disabled`, which turn the built-in module's radio on and off (on by default) |
| `wifi-module-state` | | `wifi-module`: `off`, or `powered\|unpowered link=up\|down ip=ADDRESS mac= tx= rx= dropped=`. `off` while the radio is off, `unpowered` while the Dana hasn't raised PK0 to power the module. Console: `wifi-module [on\|off]` |
| `usb-port-state` | | `usb-port`: `off`, `printer ` and the `printer status` line, or `wifi powered\|unpowered link=up\|down ip=ADDRESS mac= tx= rx= dropped=`. Every device answers `off` except the Dana |
| `usb-port` | `off`, `printer` or `wifi` | `usb-port`: the new state. The Dana's one external USB port holds a printer, the Wi-Fi adapter (a Prism 2.5 stick, 045e:006e) or nothing. Choosing what is already there does nothing. `printer attach on` is `usb-port printer`. Other devices answer `unsupported` except for `off` |

The host camera API in `core/src/common/Camera.h` defines the camera modes and frame formats. On Android, `camera-mode frames` opens a numbered feed in the SDL process. Camera2 sends whole frames through JNI. The core takes the newest one without waiting. Closing a feed discards pending frames and refuses late callbacks. The adapter saves no pictures. A guest may have copied pixels into its own memory or camera registers.

The Zire 72 camera starts on the test pattern each run and goes back to it on a save, sleep, reset, a load and leaving the app; its source is never saved. The core crops the centre of each picture to the size the camera asks for and scales it. On desktop, with `camera-mode frames` the core makes `.camera-frames` in the machine folder (deleted when the core quits) and the frontend writes into it: 64 header bytes, little-endian, then the pixels. The header is `FrondCam`, version 1, capacity (1280 x 960 x 4 bytes), a sequence the writer makes odd before writing and even after, then format (1 RGB24, 2 RGBA, 3 I420, 4 NV21, 5 YUYV), width, height, a clockwise rotation (0, 90, 180, 270) and flags (1 mirror, 2 limited-range YUV). The core reads the newest whole frame each time the camera takes one.

### Psion Series 7, netBook and netPad

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `series7-modem`, `series7-modem-state` | `modem` or `off` to set, none to read | `series7-modem`: swaps the Series 7 or netBook PC Card slot to a dial-up modem. Eject other PC Cards first. |
| `netbook-ethernet`, `netbook-ethernet-state` | `ethernet` or `off` to set, none to read | `netbook-ethernet`: attaches or removes the Dacom Ethernet PC Card. |
| `wavelan-card`, `wavelan-card-state` | `on` or `off` to set, none to read | `wavelan-card`: `off`, `inserted` or `connected` on netBook or netPad. |
| `netpad-gsm-card`, `netpad-gsm-card-state` | `on` or `off` to set, none to read | `netpad-gsm-card`: `off`, `inserted` or `connected` on build 247, `unsupported` otherwise. Shares the WaveLAN slot. |
| `netpad-display` | | Panel type and case orientation. |
| `psion-power` | | `button`: press the netPad On/Off button for 120 ms. |
| `scan-barcode` | Text to scan | `done`: send a barcode to the scanner on a scanner-equipped netPad or Workabout. |

### HP iPAQ rx5915

| Command | Argument | Reply |
| --- | --- | --- |
| `gps-location` | None to read, `off`, `manual LAT,LON`, `host`, `fix LAT,LON` or `unavailable` | The source as the code, then the source and the manual position. `fix` and `unavailable` feed a `host` source, once a second. |
| `rom-language` | None to read, `original` or `english` | The choice. The flash changes at the next hard reset. |

Wi-Fi is a libertas chip on SPI and joins the virtual access point with `network-mode`. `FROND_WIFI_TRACE` traces it. Bluetooth is a BCM2045 on the internal USB host and uses `bluetooth-mode` and `bluetooth-state`. The two share one light, bit 4 of the button bar's lamp.

### HP iPAQ 210

| Command | Argument | Reply |
| --- | --- | --- |
| `ipaq-cf-network` | None to read, `ne2000`, `ethernet` or `off` | Adapter state. Eject the card in the CompactFlash slot before changing its type. |
| `clie-cf-network` | None to read, `wifi` or `off` | The Wi-Fi card in the CF slot of a CLIÉ NX73V or NX80V. Eject the storage card first. |
| `ipaq-usb-host` | None to read, an absolute read-only flash drive image path, `keyboard`, `mouse`, `printer` or `off` | USB dock state. |
| `ipaq-usb-print` | An absolute output path | Save the printer's raw output and return the USB dock state. |

### Sony Ericsson PC link

Start the native core with `--pc-link-cable`, or attach the cable through the control socket. On the phone, select **Control panel → Connections → Cable → PC connect** and tap **Done**. The local PC peer handles mRouter registration. Choose Modem and then PC connect if the phone needs to restart its cable listener. On the P910i, use a session that has completed radio startup and attach with `pc-link-mode cable` after selecting PC connect. Older P910i organiser saves can stall before the cable listener starts.

| Command | Argument | Reply |
| --- | --- | --- |
| `pc-link-mode` | `cable`, `cable-if-off` or `off` | `pc-link` with the state `waiting`, `connected` or `off`. `cable-if-off` returns `attached` with the state when it attaches a cable. |
| `pc-link-state` | None | Current PC link state. |
| `pc-files-list` | Hex phone path or empty | List a folder or the drives. Each line is type (`d` or `f`), byte count and hex UTF-8 name, separated by tabs. |
| `pc-files-get` | Hex phone path, newline, hex absolute host path | Save a file from the phone. |
| `pc-files-put` | Hex phone path, newline, hex absolute host path | Send a file to the phone. Returns `exists` if the final name is already in use. |
| `pc-files-put-replace` | Hex phone path, newline, hex absolute host path | Send a file to the phone and replace the destination after the new file is complete. |
| `pc-files-mkdir` | Hex phone path | Make a folder. |
| `pc-files-delete` | Hex phone path with a trailing slash for a folder | Delete a file or empty folder. |
| `phone-sync` | None | `synced`: Contacts, Calendar and Tasks with the Sync Manager profile. Attaches the cable for the sync if it's off. The message says what moved. Queued `.sis` files are installed after. |
| `install` | Host `.sis` file | `installed`: queues the file in the profile and gives it to the phone's own installer. |
| `phone-backup` | None | `done`: everything on C: and the Memory Stick, as a zip in the profile's `Phone backups` folder. Restarts the phone twice. |
| `phone-backups` | None | `backups`: this model's backups in the profile, newest first, a hex name per line. |
| `phone-restore` | A name from `phone-backups` | `done`: makes C: the same as the backup and puts its card files back. If it fails or is cancelled, the phone and card go back to how they were. |

`install`, `phone-backup` and `phone-restore` use the profile as `phone-sync` does. While one runs, `job-progress` events have text to show, and the installer's questions come as `job-question` events: `notice`, `confirm`, `choose` or `options`, then the text and each item in hex, a line each, with `1` or `0` before an option for on or off. Answer with a `job-answer` request with ID 0: the job's ID, a space and `no`, or `yes` followed by a space and the chosen item's number or a `1` or `0` for each option.

`phone-sync` needs `--sync-machine`, and uses the profile from `--sync-profile`, else the machine's assignment, else Default. It adds a Frond profile to the phone's Remote sync over ConSvr (TCP 20000) and starts it. The phone then posts SyncML 1.0 messages to `http://169.254.1.1:8080/sync`, one session for each database, and Frond answers as the server. Items are vCard 2.1 and vCalendar 1.0. A session's changes to the profile are kept together when the phone has reported on it, and dropped if it breaks off. `cancel-files` with the job ID stops it.

When reopening a connected save, pass `--pc-link-cable` to attach the cable and let the phone register again. The `pc-link` event reports changes to the link state. File commands take paths such as `C:/Documents/example.jpg`. The `file-progress` event keeps the control request open during a transfer.

### Nokia 9210 and 9210i cable

Leave the serial port free. Use `pc-files-list`, `pc-files-get`, `pc-files-put` and `pc-files-delete` with the phone paths above. The only drive is `C:`. Each command opens and releases its own cable connection. An incomplete listing returns an error. Send files under new names and delete individual files only.

### Casio BE-300 PC Connect

Use the file commands above with hex UTF-8 paths. An empty `pc-files-list` returns the single drive `C:`. Listing `C:/` opens the USB dock and shows the CE root, including `C:/Storage Card` when mounted. Another dock user gets `busy`. The dock disconnects after four idle guest seconds and reconnects on the next file operation.

The BE-300 supports list, get, put, put-replace and file deletion. Folder creation and deletion are unavailable.

| Command | Argument | Reply |
| --- | --- | --- |
| `pc-files-close` | None | Release the BE-300 dock and return `closed`. |

The C++ Device Access API also synchronises Contacts, Calendar and Tasks through Casio PC Connect. Open the byte link with `frondDevice::OpenCasio`. Use `Access::readWrite` to sync in either direction. A read-only session can preview. Preview requires an existing library and profile with current database versions. These operations are separate from the desktop file commands.

Give `SyncRequest::deviceKey` a stable value unique to the pairing. Set `root` to the sync library and `profile` to an existing profile name, or leave them empty for the current library and assigned profile. An unassigned device uses Default if that profile exists. Set rules for the kinds to receive, send or skip. Use ordinary synchronisation. Whole-profile overwrites are unsupported.

Call `PreviewSync`, show the changes and pass the plan token in `expected` to `Sync` with the same rules. A stale token returns `changed`. Reopen the connection and preview again after `uncertain`. A write may have reached the Casio even when its reply was lost.

The adapter reads the Casio time zone for appointments. Recurring records, private contacts, standalone notes and mail aren't supported. An unreadable record stops the sync so it can't be mistaken for a deletion. Use an off rule to skip its kind. A record that can't be sent is left for a later sync. Check the receipts.

### Real phones over SyncML and OBEX

`PhonePimSession` in `core/src/common/device` syncs Contacts, Calendar and Tasks with a phone on an `ObexLink` you supply, also one Frond doesn't know. Run `IdentifyObex` to see whether the service is there. `DiscoverStoresByStartingSync` lists the stores and formats, but the phone shows it as a sync, so ask the user first. Keep the `PhoneIdentity` it fills in, as some phones only say it once.

Only stores and formats the phone confirmed are used, as vCard 2.1 and vCalendar 1.0. `Left()` has the others with a reason. A session is receive only until `PhonePimSetup::allowWrites` is set. Preview and rules are unsupported.

A deletion on the phone leaves the profile's record alone until `PhonePimSetup::allowProfileDeletes` is set. `Waiting()` lists what a sync left as it was on both sides: deletions that weren't taken, records missing from the phone's full list, new records that may be on the phone already and possible matches. An item that may be another one under the same number also waits as a possible match, and nothing of it is copied either way until you choose. To settle one, put its `change.id` in the next request's `decisions` with one of its `allowed` choices. Ids that no longer fit are in `UnusedChoices()`. Choices for a store that wasn't synced are in `UntriedChoices()`, so send those again. `Waiting()` lists what the last sync left in such a store. With `mayBeThere` a missing item may still be on the phone, as its list may not have been a full one. When the next sync has to compare everything, the receipt's `compareAll` says why, and `CompareAll()` has it by store.

Give `deviceKey` the result of `PhonePairingKey` for the phone's device ID or its serial, and use the same one every time. If both are empty, make up a key for each phone the user adds. Don't use the model name.

A P800, P900 or P910i on its desk stand or cable uses an `MRouterLink` from `core/src/common/sync` in place of the `ObexLink`. Open the serial port with 8N1, RTS/CTS flow control and DTR on. The speed of a real phone isn't confirmed yet, so make it a setting. On the phone, turn on **Control panel → Connections → Cable → PC connect**. `MRouterClient::Connect` waits for the phone and `IdentifyMRouter` lists its services and stores. Both only read, but the phone writes files of its own when it connects. Then make a `PhonePimSession` with the client. Every sync adds settings with the name in `PhonePimSetup::remoteSync` to the phone's Remote sync, also a receive-only one. The phone only says its model, ID and formats during a sync, so keep `Phone()` from the first one and pass it to later sessions. Make up a `deviceKey` for each phone, as the P900's ID is too short for `PhonePairingKey`. Until then all stores are receive only. Call `Serve` while the connection is idle and `Close` at the end.

`PhoneFileSession` in `core/src/common/device` has the files of the same phones. Give it an `ObexClient` that isn't connected, on the phone's files interface, or a connected `MRouterClient`. It's read-only unless you open it with `Access::readWrite`. Opening asks the phone what it offers, so check `Usable()` and `Can()` after that. `Opened()` says why it didn't work.

| | Nokia 9300, 9300i and 9500 over USB | Sony Ericsson P800, P900 and P910i over the cable |
| --- | --- | --- |
| `Volumes`, `List`, `Stat`, `Read` | Yes, without the folders the phone hides | Yes |
| `Write` | Yes, straight to the file's name. The phone keeps the old file until the new one is whole | Yes, to a temporary name in `System\Temp` that is renamed at the end |
| `MakeFolder`, `Remove` | Yes | Yes |
| `Rename` | No | Yes |
| `Install` | No. Upload the .sis and open it on the phone | Yes, a .sis of Symbian 6 or 7 |

`Write` refuses a name that's taken unless the mode is `replace`. On a Nokia `Write` also asks for the file itself first, as the phone doesn't list hidden ones, and refuses in both modes if there is one or the phone won't say. `Remove` refuses a folder with something in it. On a volume with `removesUnlisted` the folder may hold files that the phone doesn't list, and they go too, so ask the user before that. A listing with names that can't be read is `incomplete` and has the rest. After a cut or a cancel `incomplete` means that something may be left on the phone, with its path, and `uncertain` that the last step went out and wasn't confirmed. Look at the phone before you try an uncertain call again.

`Install` needs `JobControl::prompt`, as the phone's installer puts its questions there, like whether to replace an installed app. Progress is `waitingForUser` for each. Call `Serve` on the client while the user thinks. Once the user agreed to install, `Cancel` only answers no to what's asked after that, or lets it finish. Cancel the link to end it at once, and the answer is then `uncertain`. It's that too if the phone's installer stops once it has begun to work, as it doesn't say whether it took everything back. The app that was being replaced may be gone by then.

`Cancel` works from any thread and ends other calls at the next packet. The session can go on after `ClearCancel`. If the phone doesn't answer any more it takes until the client's time limit, so cancel the link too if that's too long.

### Nokia 9300

Pass the stock `.c01` file with `--device nokia-9300` for 05.22, or `--device nokia-9300i` or `--device nokia-9500` with the model’s own 06.27 set. Supply the matching flash files with `--nokia-language FILE` and `--nokia-user FILE`. Saved machines include the firmware.

Pass the E90’s `.c00` file with `--device nokia-e90`, and its language pack and user disk with the same two options.

Send `fold` with `open` or `closed` to change views. With no argument it reports the current view. The `fold` event reports a change. Use `pc-link-mode` and `pc-link-state` for the USB cable. `nokia-pc-files` returns the PC Suite root drive listing as XML. `phone-sync` uses the assigned Sync Manager profile and exchanges PIM data over USB OBEX.

Wait for `connected` before sending file commands. Use `pc-files-list`, `pc-files-get`, `pc-files-put`, `pc-files-put-replace`, `pc-files-mkdir` and `pc-files-delete` with the same arguments as on the P-series. An empty path lists the drives. Delete only works on individual files because the phone may hide some of a folder’s contents.

### Psion PLP

The Revo and Series 5mx families, Series 5, Osaris, Geofox One, Series 7, netBook and netPad run these commands over PLP. Set Remote link to Cable at 115200 in EPOC System and Frond's Serial setting to Off. Each job takes the serial port as it runs and answers `busy` if another endpoint holds it. The guest has 15 s of guest time to answer, and the job limit starts at 600 s and grows with the bytes moved. A failed write job restores its checkpoint. Use absolute paths on C:, like `/Documents/Notes`, without `\ : * ? " < > |`, and absolute host paths. Files can be up to 16 MB.

| Command | Argument | Success reply |
| --- | --- | --- |
| `install` | host `.sis` file | `done`: files go to C:, ER5 `.sis` files only (installer 100, no Unicode, no options or conditions) |
| `launch-app` | program name or path, up to 255 bytes | `done`: tries C:, D:, then `Z:\System\Apps\N\N.app` |
| `psion-files` | folder path | `files`: first `space USED TOTAL` in bytes, then a line per entry, `d` or `f`, its size and its name as hex, tab separated |
| `psion-get` | hex host path, newline, hex Psion path | `exported`: copies the Psion file to the host |
| `psion-put` | hex host path, newline, hex Psion path | `changed`: copies a host file to the Psion, replacing one |
| `psion-mkdir`, `psion-delete` | Psion path | `changed`: delete takes a file or an empty folder |
| `psion-rename` | hex Psion path, newline, hex new name (no `/`) | `changed` |
| `psion-backup` | host folder | `done`: writes backup.txt and the C: files under the folder, through a `.frond-partial` folder moved up on success. Programs with files open are closed for it and started again. Files in use that can't be read are listed in the message |
| `psion-restore` | host folder with backup.txt | `done`: writes the backed up files back, closing and restarting programs the same way |
| `psion-sync` | | `done`: Contacts and Agenda with the Sync Manager profile, see below |
| `serialprinter` | `status`, `save ABSOLUTE_PATH` or `clear` | `serialprinter`: for `--serial printer`, the held output as `irprinter` does for the infrared printer. The job ends when DTR drops or after 5 s of guest time with no data. A job over 16 MB waits |
| `wprt-printer` | `status`, `save ABSOLUTE_PATH` or `clear` | Holds completed Printer via PC jobs for `--serial plp-printer`. Raw export stores each reply as a 32-bit little-endian byte count followed by the reply. |

`psion-sync` takes no argument. With the profile from `--sync-profile`, else the machine's assignment, else Default (the device key is `--sync-machine`, else `psion:` and the Psion's creation date), it reads `C:\System\Data\Contacts.cdb` and `C:\Documents\Agenda` with Contacts, Agenda and the other programs closed, keeps the Psion's copies in the profile, merges both ways and writes a changed file as `.frond`, deletes the original and renames it in. The profile's changes are kept only once the whole job has worked, programs restarted included. If it fails or is cancelled, the checkpoint loads and the profile goes back too. `cancel-files` with the job ID cancels it. Contacts.cdb has to exist, so a Psion that never opened Contacts says to open it once. The reply message says what moved, for example `Contacts synced: 2 to the Psion, 5 from it, 1 deleted.` and the same for Agenda, or why the Agenda was left as it is.

Contacts map title, names, company, job title, web page, notes, birthday, both addresses and the phone and e-mail fields. The display name and fields Frond doesn't know stay on the Psion. The Agenda maps timed and untimed entries, events, anniversaries, repeats Palm can express (with exceptions), alarms on timed entries, titles and notes, private as secret, and to-dos as tasks with the list as the category. Formatted titles and notes are read as plain text: they stay as they are while the text doesn't change, and are written plain when it does. A timed entry can end on a later day unless it repeats. Events over several days, repeating to-dos and the like stay on the Psion only. Calendar, Tasks and Contacts each have their own conduit action in the profile.

### HP iPAQ h4350

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `ipaq-battery-door` | None to read, `open` or `closed` to set | `battery-door` with the current switch position. It is kept in the session and survives both resets. |

### Nokia 9110 and 9110i

The control socket command `geos-lid` returns `open` or `closed`. Send `open` or `closed` as its argument to change the lid position. The `geos-lid` event reports the new position.

Use `--irda pty`, `--irda tcp:PORT` or `--irda unix:PATH` to attach a raw SIR peer. The same modes are available through `irda-mode`. Open System > Infrared activation on the Nokia and choose Activate before the peer starts discovery. `irda-stats` reports power, baud and byte counts. A reset drops the peer. Reconnect to the same socket after the reset. A session reopen takes its infrared route from the new launch.

Use `--nokia-phone-peer test` to connect the 9110 or 9110i to Frond's test phone at `+12025550102`. The test phone answers outgoing calls and replies to short SMS messages. To connect two runner instances on the same host, use `--nokia-phone-peer 49001:49002` on one and `--nokia-phone-peer 49002:49001` on the other. The lower port gets `+12025550101`, and the higher gets `+12025550102`. Two linked Nokia runners can place and answer virtual calls and exchange single SMS messages in the supported subset of the GSM default alphabet. The Telephone app handles incoming calls with the lid open. Call audio is unavailable. Supply the option again when reopening a saved machine.

Use `--nokia-csd` to enable the 9110 or 9110i circuit-switched data modem at startup. Over the control socket, use `network-mode internet` to enable it and `network-mode disabled` to drop the connection. Define a dial-up Internet access point in GEOS with a data call, a dial number and scriptless PPP. The virtual line connects to Frond's network backend at 9600 bps. An open data call drops on reset or session reopen. Use the same flag when reopening a Nokia data session. Without it, Frond keeps the fax modem local and does not route data calls to the host network.

Saved Nokia GEOS machines put fax pages in the Messaging Centre. Use `--nokia-fax-output` with an absolute folder to override where the runner saves TIFF pages. The fax modem works with network disabled and keeps calls inside Frond. Use `--nokia-fax-input` to offer the guest a local raw Group 3 page.

Use `--battery 'level 25 charging'` on the standalone runner to drive the stock Nokia battery bars and charging animation. The host setting drives the indicator over the phone link. The core uses the stock unknown-voltage value for this control.

Run `frond MACHINE_FOLDER --nokia-mmc-change IMAGE` to attach a raw MMC to a stopped machine. Use `empty` to remove a card. When a card is already attached, give `--nokia-mmc-keep NEW_FOLDER` to export it to `mmc.img` before the change. The core opens the original card and board first, then saves a cold-boot state with the change.

Run `frond SAVED_MACHINE --pccom-list-drives` with a Nokia 9110 or 9110i saved at Desk to print the stock drive list. The runner opens the cable, requests the listing and releases the cable.
Use `--pccom-list 'B:\NOKIA\DOCUMENT\*.*'` to list a directory using its DOS path. The listing shows the DOS filenames and their GEOS names. Use `--pccom-get 'B:\NOKIA\DOCUMENT\OWN_TEXT.000\NOTE.000' NEW.000` to read one file. The runner writes a new host file after a complete transfer.

Repeat `--pccom-file FILE` to load up to 128 explicitly selected files under `C:\NSERVER` on the stock cable installer. Use unique DOS 8.3 names made up of letters, digits, underscores and hyphens. The share holds a read-only copy of up to 16 MiB in memory for the life of the runner. Its files and connection state are absent from saves.

Add `--pccom-ir` to `--pccom-file FILE` on the 9000 or 9000i to offer the share over infrared. In **System → File transfer**, leave Infrared selected, connect to the PC and open `C:\NSERVER`.

Use `--pccom-contacts NEW.txt` on the 9000 and 9000i with the stock Contacts import/export app. Choose Cable and Export, then choose a destination in the virtual `C:\NSERVER` folder. Frond saves the completed Contacts text to the new host file.

Use `--pccom-backup NEW.zip` for the passive cable backup in stock Backup/Restore. The receiver stages a bounded virtual DOS tree at `C:\\NSERVER\\BACKUP`. The stock English 6.08 and 7.04 completion remark `Backup is complete.` publishes a new ZIP. The output contains the backed-up files and directory data. Capture and installation staging use separate runs. Use `--pccom-restore BACKUP.zip` to present a Frond backup as a read-only virtual DOS tree to the stock Restore command. Choose one cable operation per runner.

The development tool `nokia-geos-note.py` reads simple GEOS Notes. Run `python3 dev/tools/nokia-geos-note.py BACKUP.zip --member BACKUP/OWN_TEXT.000/NOTE.000` prints a supported Note from a cable backup. Add `--replace OLD NEW --output EDITED.zip` to write a separate backup with an equal-length replacement body. Use the stock restore workflow on that copy. This handles simple single-line ASCII Notes and preserves the rest of the Note and backup data.

### Sharp Zaurus

The positional firmware argument accepts a Sharp NAND backup. Use the matching device ID, such as `--device sharp-zaurus-sl-c3100`. For setup and media see [Using Frond](using-frond.md#sharp-zaurus-sl-c3000). These commands use the same replies on desktop and Android.

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `zaurus-hardware` | | `hardware` with lid and battery door state, and any active `charging-led` and `disk-led` flags. |
| `zaurus-lid` | `open`, `closed` or `folded` | Set the lid and return `hardware`. `folded` switches to the side controls. |
| `treo-lid` | `open`, `closed` or empty | Set or read the lid of a CLIÉ NX model or the NZ90. Returns `open` or `closed`. |
| `swivel` | `toggle`, `keyboard`, `tablet` or empty | Turn or read the screen of a CLIÉ NX model or the NZ90. Returns `keyboard` or `tablet`. |
| `zaurus-battery-door` | `locked` or `unlocked` | Set the battery-door switch and return `hardware`. |
| `maemo-camera-open` | `on` or `off` | Sets or reads the N800 pop-out camera switch or the N900 lens cover. |
| `maemo-camera-turn` | `on` or `off` | Sets or reads the N800 swivel switch. |
| `maemo-keyboard-lock` | `on` or `off` | Locks or unlocks the N810 keyboard. |
| `maemo-slide` | `on` or `off` | Sets or reads the N810 or N900 slide input. Use `display` to move the artwork with the slide. |
| `maemo-location` | `off`, `manual LAT,LON`, `host`, `fix LAT,LON` or `unavailable` | Sets the N810 serial GPS. An empty argument reads the source. |
| `maemo-fm` | `off` or `HZ WAV_PATH` | Sets or reads the N800 or N900 FM station audio input. The WAV uses 44.1 kHz, 16-bit stereo PCM. |
| `maemo-acceleration` | `X Y Z` | Sets the N900 acceleration in milli-g. |
| `maemo-light` | `BROAD IR` | Sets the N810 or N900 broadband and infrared readings (0–65535 each). |
| `maemo-temperature` | `MILLI_C` | Sets N800 or N810 temperature in thousandths of a degree Celsius (−55000 to 125000). |
| `maemo-proximity` | `near` or `far` | Sets the N900 proximity switch. |
| `maemo-usb-host` | `off`, `keyboard`, `mouse` or an absolute disk image path | Controls the device on the N8x0 USB host connector. An empty argument reads the connection. |
| `headphones-preference` | `in` or `out` | Same as `headphones`, with the attached CE-RH2 kept in place. |
| `zaurus-remote-state`, `zaurus-remote` | None to read, `in` or `out` to set | `zaurus-remote`: the CE-RH2 jack state. |
| `zaurus-remote-key` | `volume-down`, `mute`, `previous`, `volume-up`, `next`, `play` or `stop`, followed by `down` or `up` | Press or release a button on the attached CE-RH2. |
| `zaurus-sd-family` | None to read, `sd` or `mmc` to set | `card-family`. Eject the card before changing the type. |
| `zaurus-cf-network` | None to read, `ethernet`, `wifi` or `off` to set | `zaurus-cf-network`. The network card needs the external slot free. |
| `zaurus-update-state` | | `zaurus-update`: `available` or `unavailable`, whether the NAND has Sharp's update mode. |
| `zaurus-update-mode` | | Reset into Sharp's Maintenance Menu, as with OK held at power-on, and reply `done`. Fails when the NAND has no update mode. |
| `zaurus-install` | `sd` or `cf` followed by an absolute IPK path | Stage to `Documents/Install_Files` on an ejected writable card and save the machine. The guest installs the package after reinsertion. |
| `cf-state` | | `card`: `none`, `inserted` or `ejected`. |
| `cf-create` | Card size in MiB | Create and insert a FAT CompactFlash card in the Series 5mx family. |
| `cf-insert`, `cf-export` | Absolute image path | Import a raw external CF image or export an ejected CF image. |
| `cf-eject`, `cf-reinsert` | | `ejected` or `inserted`. |
| `tosa-jacket` | `on` or `off` | Attach or detach the SL-6000L jacket. The console takes the same argument. |
| `tosa-jacket-state` | | `jacket` with `on` or `off`. |
| `jacket-cf-state` | | `card` with `none`, `inserted` or `ejected`. |
| `jacket-cf-insert`, `jacket-cf-export` | Absolute image path | Import a raw jacket CF image or export the ejected image. |
| `jacket-cf-eject`, `jacket-cf-reinsert` | | `ejected` or `inserted`. |
| `jacket-cf-protection`, `jacket-cf-protect` | None to read, `on` or `off` to set | `protection` with `read-only` or `writable`. Eject the card first to change protection. |
| `cf-protection`, `cf-protect` | None to read, `on` or `off` to set | `protection`: `read-only` or `writable`. Change protection with the card ejected. |
| `cf-identity`, `cf-take-out` | | Return the external CF identity and protection. Taking out an ejected card settles the image so the launcher can move it. |
| `cf-put-in` | `IDENTITY protected\|writable [ejected]` | Load the machine folder's external CF image using its 64-digit identity and protection. The optional `ejected` keeps it out of the slot. |
| `zaurus-usb-host` | None to read, an absolute raw disk image path to insert, or `off` | Read or change the read-only Mini-A flash drive. On Zaurus clamshells the drive and cable share a connector. The SL-6000L has separate host and device connections. |
| `usb-mode` | `off`, `probe`, `storage-probe` or `pc-link` | `usb`: the new cable state. The probes do not mount the guest volume on the host. The PC Link cable connects USB TCP/IP without starting a file listener. |

The PC Link browser uses a private Unix socket on supported hosts. Set stock PC Link to USB (TCP/IP) in Qtopia. Paths are relative to the exposed volumes. The SL-6000L exposes mounted cards. A send refuses to replace an existing file.

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `zaurus-pc-link-open` | | `opened`: attach the private file link. Eject other USB devices and disconnect other cables first. |
| `zaurus-pc-link-list` | Guest directory, empty for Internal Disk | `started`: start listing the folder. |
| `zaurus-pc-link-send`, `zaurus-pc-link-receive` | JSON with `remote` and an absolute `local` path | `started`: queue a transfer. |
| `zaurus-pc-link-result` | | `busy` while a job runs, `done` when it finishes, or an error. For a list, the result contains a JSON array with each entry's `name` and `directory` flag. |
| `zaurus-pc-link-close` | | Cancel work and remove the cable. Allows time for the guest to clear a partial upload. |

### Psion SIBO

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `sibo-key` | `on`, `off`, `contrast-up`, `contrast-down` or `backlight` (where there is one). The Siena also takes `ir-send` and `ir-receive`; the Workabout takes `on`, `off`, `contrast` and `backlight` | Press the key or key combination and reply `done`. `busy` while a key press is still going. |
| `sibo-barcode` | 1 to 256 characters | Workabout: type the text on the keypad as barcode input. |
| `sibo-barcode-scan` | 1 to 256 printable ASCII characters | Send a scan through the scanner port. A `scanner` error when there's no port, a scan is still going or the guest isn't waiting for one. |
| `sibo-ssd-door` | `open` or `closed` | Set the SSD door. |
| `sibo-ssd-insert` | `A` or `B`, a space and an SSD name | Put `NAME.frondssd` from the machine's `cards` folder in the slot. |
| `sibo-ssd-eject` | `A` or `B` | Take the SSD out. |
| `sibo-ssd-create` | `ram:KIB`, `flash1:KIB` or `flash2:KIB`, a space and an SSD name | Make a blank SSD in the `cards` folder. |

The SSD commands and `sibo-ssd-state` need a machine folder. They reply `ssd`, or `ssd-factory-spell` when the Pocket Book's factory Acorn Spell pack is in slot A, with the door (`open` or `closed`), a line per slot with the SSD's name in hex (empty for none), then a line per SSD file in the `cards` folder, also in hex.

### HP 360LX and Geofox One

| Command | Argument | Reply or effect |
| --- | --- | --- |
| `hp-panel-key` | `backlight`, `contrast-down` or `contrast-up` | HP 360LX: press the key and reply `hp-panel-key` with it. |
| `hp-cf-socket` | None to read, `cf` or `pc-card` to set | HP 360LX: whether the CompactFlash card goes in the CF slot or in the PC Card slot. Eject the card first. Replies `hp-cf-socket`. |
| `hp-pc-card` | None to read, `modem`, `ethernet` or `off` to set | HP 360LX: the PC Card. Eject the card first. Replies `hp-pc-card`: `off`, `storage`, the modem's state, or `ethernet` with its packet counts, lease and address. |
| `geofox-modem-state`, `geofox-modem` | None for `geofox-modem-state`, `modem` or `off` for `geofox-modem` | Geofox One: the PC Card modem. Replies `geofox-modem`: `off` or the modem's state. |

### Magic Cap

On PIC-2000 and Envoy, `magiccap-helper` mounts the guest helper in slot 1. `magiccap-stage` wraps a package for slot 2, and `magiccap-backup-card` mounts an SRAM image there. All three take an absolute file path. `magiccap-export-card1` and `magiccap-export-card2` write a mounted copy to a new absolute file path. `magiccap-eject` takes `1 discard` or `2 discard` while the machine sleeps. Ejecting slot 1 also disconnects Frond Link.

`magiccap-package` replies `present` or `absent` for the Frond Link package in slot 1. Frond Link commands need it. `magiccap-connect` reserves Magic Bus serial for the helper. `magiccap-disconnect` releases it. `magiccap-apps` and `magiccap-card-apps` list internal and slot 2 packages. `magiccap-install` takes a one-based index from the latest card list. `magiccap-backup` takes the absolute path to a new export file and needs writable SRAM in slot 2. `magiccap-sync` uses the assigned profile. PIC-2000 alone offers `magiccap-delete` with an index from the internal list. `magiccap-restore` is refused; restore in the guest Storeroom. The diagnostic console restore request acknowledges submission before Magic Cap reports the outcome.

### Card commands

On the T|X, Tungsten T/T2 and E2/E3, Zire 72 and Zodiac, `sd-protection` reads the SD card's write-protect setting. Eject the card before changing it with `sd-read-only on` or `sd-read-only off`. For the Zodiac's second slot, use `sd2-protection` and `sd2-read-only`. The reply code is `protection` with `read-only` or `writable`.

| Command | Argument | Reply |
| --- | --- | --- |
| `sd-state` | | `card`: `none`, `inserted` or `ejected` |
| `sd-create` | size in MB | `inserted`; a `size` error lists the sizes the device takes |
| `sd-insert` | image file | `inserted` |
| `sd-eject`, `sd-reinsert` | | `ejected`, `inserted` |
| `sd-export` | file (card must be ejected) | `exported` |
| `sd-take-out`, `ms-take-out` | | `taken-out`: `IDENTITY protected\|writable`. The ejected card is settled in the machine folder's card file and the slot is empty, so the launcher can move the file |
| `sd-put-in`, `ms-put-in` | `IDENTITY` (64 hex digits), then `protected` or `writable` | `inserted`: the card file now in the machine folder goes in as a new card |
| `sd2-state`, `sd2-create`, `sd2-insert`, `sd2-eject`, `sd2-reinsert`, `sd2-export`, `sd2-take-out`, `sd2-put-in` | As the `sd-` ones | The same replies for the Zodiac's second SD slot. `sd2-put-in` takes the same `IDENTITY` and `protected` or `writable`. |
| `ms-state` | | `card`: `none`, `inserted` or `ejected` |
| `ms-type` | | `type`: `none`, `classic MB` or `pro MiB` |
| `ms-protection` | | `protection`: `read-only` or `writable` |
| `ms-read-only` | `on` or `off` | `protection` |
| `ms-create` | classic 4 to 128 MB, or Pro 256, 512, 1024 or 1886 MiB | `inserted` |
| `ms-insert` | image file | `inserted` |
| `ms-eject`, `ms-reinsert` | | `ejected`, `inserted` |
| `ms-export` | file (stick must be ejected) | `exported`: a version 2 `.frondms` for a classic stick, a raw image for Pro |
| `ms-files` | card folder path | `files`: first line `space USED TOTAL`, then `d\|f SIZE HEXNAME` per entry |
| `ms-get` | hex host file, newline, hex card path | `exported` |
| `ms-put` | hex host file, newline, hex card path | `changed` (host file up to 8 MB) |
| `ms-mkdir`, `ms-delete` | card path | `changed` |
| `ms-rename` | hex card path, newline, hex new name | `changed` |

The `ms-*` and `sd-*` commands exist on devices with that slot; the other gets `unsupported`. The file commands on a Memory Stick go through Palm OS and need `guest-ready`; the apps use Files on the card file instead. A classic stick, a Pro stick and an SD card each use their own image format.

## Input replay

`--input-replay FILE` and the `input-replay` command send events through the same queues as the SDL window. Each line is `MS COMMAND ARGS`, with MS the milliseconds since the replay started (since the main loop started for `--input-replay`), in nondecreasing order. Empty lines and `#` comments are allowed. Replay uses host time, so it isn't deterministic in guest instructions. With `--emulated-time` it uses guest time, and each event lands within one main loop slice (about 16 ms) of its time. A reset during a replay doesn't move its events.

| Command | Meaning |
| --- | --- |
| `pen-down X Y`, `pen-move X Y` | Touch at unscaled guest pixels. The range is the device surface, TX 0..319 by 0..479, E2 320 by 440 with its silkscreen. |
| `pen-up` | Lift the pen. |
| `key-down KEY`, `key-up KEY` | A key by name or by number (1 up to the highest key id). |
| `stick X Y` | The analogue stick in hundredths of its travel, -100 to 100, right and down positive. `stick 0 0` lets it go. Only the Zodiac has one. |
| `keyboard-attach`, `keyboard-detach` | Plug the infrared keyboard in or out. |
| `gamepad-attach`, `gamepad-detach` | Plug the TG50's game controller in or out. Its buttons are the keys `pad-up`, `pad-down`, `pad-left`, `pad-right`, `pad-a`, `pad-b`, `pad-x`, `pad-y`, `pad-home`, `pad-menu` and `pad-hold` (each press of `pad-hold` moves the slide). |
| `keyboard-down NAME`, `keyboard-up NAME` | Infrared keyboard key by SDL scancode name, quoted if it has a space, such as `"Left Shift"`. |
| `pause` | Hold the main loop's guest time and the replay until the `replay-continue` command, which picks up at the pause's time. Commands that run the guest themselves (`guest-ready`, `install`, `launch-app`, the database and card commands) still run it. |
| `marker ID [VALUE]` | A guest profiler marker, as if the guest had sent it. HP 360LX only. |
| `snapshot PATH` | Save the Palm screen as a PNG. The folder must exist. The path may be quoted. A failed snapshot is logged and the run goes on. |

```text
100 pen-down 100 140
200 pen-up
1500 key-down center
1600 key-up center
2000 snapshot "after-tap.png"
```

Key names:

| Name | Key | Devices |
| --- | --- | --- |
| `hard1`, `hard2`, `hard3`, `hard4` | The four application buttons by position | all |
| `home`, `calendar`, `contacts`, `web` | Aliases for `hard1`, `hard2`, `hard3`, `hard4` in that order | all |
| `up`, `down` | Navigator up and down | all |
| `left`, `right`, `center` | Navigator left, right and select | TX, E2, Zire 72 |
| `power` | Power; ignored on E2 de-NVFS | supported firmware |
| `lid` | Open or close the flip on each `key-down` | P800, P900, P910 |
| `voice` | Side voice button | Zire 72, TG50 |
| `capture` | Camera button | Zire 71 |
| `home-key` | Separate physical Home key | TG50 |
| `graffiti` | Graffiti button | TG50 |
| `back` | Back | TG50 |
| `jog-up`, `jog-down`, `jog-press` | Jog dial | TG50 |
| `hold` | Hold switch, held while down | TG50 |
| `hotsync` | The connector's HotSync line, low while down | TX, E2 |
| `function`, `bluetooth`, `trigger-left`, `trigger-right`, `stick-press` | Function and Bluetooth buttons, the triggers, the stick pressed in | Zodiac |

The TG50 keyboard keys are numbers 17 to 58, in rows from the top left.

## Connections

Connections link Frond installs on a network, see [using-frond.md](using-frond.md). The desktop runs them in a per-user hub, `frond --link-service` (same binary, no window). Windows start it when they need it and it exits 30 seconds after its last client.

### Unix endpoints

`unix:PATH` for `--serial`, `--irda` and `--usb` (and `serial-mode`, `irda-mode`, `usb-mode`, in both cores) listens on a Unix socket and takes one client, otherwise like `tcp:`. PATH is absolute and under 108 bytes, and its folder must exist, be a directory you own and have mode 0700, or the core refuses it. A stale socket file is removed, a live one is refused ("is in use") and a file that isn't a socket is left alone. The socket is removed when the endpoint closes. A core that is killed leaves it behind until the next start.

### Hub socket

The hub listens on `$XDG_RUNTIME_DIR/frond/link.sock` (folder mode 0700, `FROND_LINK_SOCKET` picks another). The cores' link sockets are `ir-PID.sock`, `serial-PID.sock` and `bt-PID.sock` in the same folder. Messages are JSON lines. A client sends `{"op": ...}` and the hub answers with `{"type": ...}` events.

| Op | Fields |
| --- | --- |
| `watch` | `on`. Sends `state` now and on every change. |
| `state` | One `state` event. |
| `rename` | `name`, this install's name. |
| `peer-rename`, `peer-address`, `forget` | `id`, then `name` or `address`. |
| `peer-radio` | `id`, `radio` (`here` or `there`). |
| `pair`, `pair-code`, `pair-cancel`, `pair-dismiss` | `id` (from Nearby) or `address`, then the `code`. |
| `ir-attach`, `serial-attach` | `machine`, `device`, `link` (`local` or a connection id), `socket` (the core's `unix:` path). One of each per client. |
| `ir-detach`, `serial-detach` | |
| `bt-attach` | `machine`, `device`, `link` (`radio` or a connection id), `socket` (the path the hub listens on for the core, which is then given to `bluetooth-mode`). |
| `bt-detach` | |

Attaches end when the client disconnects. A client that wants one to survive a hub restart sends it again.

Events: `hello` (`id`, `name`, `port`, `pid`), `state` (name, port, connections with `peerName`, `rtt`, `seen`, `up`, `keyChanged`, `forgotten`, `bluetoothRadio` and `channels`, nearby installs, and `local`, the channels between machines on this computer), `pair-request`, `pair-request-update`, `pair-request-end`, `pair-peer`, `pair-result` (`paired`, `wrongcode`, `lockedout`, `expired`, `notpairing`, `unreachable`, `version`, `failed`), and `ir`, `serial` and `bt` with `state` (`joined`, `waiting`, `busy`, `notfound`, `connecting`, `keychanged`, `forgotten`, `unknown`; `bt` also `radio`, `noradio`, `here`, `there`), `peer`, `machine` and `device` (the far machine), `far` (`asleep`, `paused`, `reset`, `running`), `busyBy` and `core` (the core's socket is up; `bt` has `listening` and `controllers` instead).

### Store

`<data>/frond/connections/` (0700, files 0600, the Android app keeps its own copy of the same format under its files folder). Only the hub writes it, behind a `.lock` file.

- `identity.json`: `version`, `id`, `name`, `secret` (X25519), `port`.
- `connections.json`: `version` 1 and `entries`, each with `id`, `name`, `peerName`, `key`, `address`, `manual`, `paired`, `lastSeen`, `lastHost`, `lastPort`, `bluetoothRadio` (`here` or `there`), `bluetoothRadioAt` and `keyChanged`.

### Network

TCP 5035 carries the links (Noise KK against the pinned keys, or a pairing request while a pair dialog is open) and UDP 5035 the beacons, sent while Connections is open, a pairing is under way or any machine has Infrared, Serial or Bluetooth on a connection, even once its link is up. Incoming links and beacons are only taken from loopback, private (10/8, 172.16/12, 192.168/16), link-local and ULA (fc00::/7) addresses. Frond dials any address, so a connection added by address can be on a VPN, but the far side still has to see this one at an address in those ranges.

### Dana USB Wi-Fi

The Dana's external USB port holds one device: nothing, the printer or the Wi-Fi adapter. The `usbWifi` capability (`usb_wifi` in `tools/device-profiles.json`, Dana only) says a device has the adapter. The adapter is an emulated Microsoft MN-510 (Prism 2.5, 045e:006e) on the ISP1161's external root port (`src/common/UsbPrism2Adapter.h`), its Ethernet frames go to libslirp through `frondNet::WifiRouter` (`src/common/net`), and `UsbWifiRuntime` plugs it in. It shows one open network, "Frond" on channel 6, so any WEP key connects and ad hoc finds no peers. The guest is 10.0.2.15, the router 10.0.2.2 and DNS 10.0.2.3, as on the T|X's Virtual Wi-Fi. The choice is made with `usb-port`, kept by reset and by a session load, and `usb-port-state` reads it back with the link state. A session saved with the adapter keeps its MAC, settings and what was part way over USB (a request half sent, a reply not yet read), but a load makes a fresh slirp, so connections drop. Frontends send the machine's USB port choice at every start, Off included, and then read `usb-port-state`, so the setting wins over the device a session was saved with.

The Dana Wireless (`alphasmart-dana-wireless`, device type 8, `builtInWifi` / `built_in_wifi`) runs the Dana's ROM with 16 MiB and an MN-510 leaf on the ISP1161's second root port, attached while PK0 is high (`UsbWifiRuntime moduleWifi`), with its own MAC and router. The core sets the ROM's `snum` token to read as a Wireless one and refuses a ROM with no such token. `usb-port wifi` is refused there, and the USB port holds Off or Printer. Its session keys `module-mac`, `module-adapter` and `module-bus` are the external adapter's `wifi-mac`, `wifi-adapter` and `wifi-bus` for the module (the last two only while its radio is on). A `.frond` session carries its device name, so a Dana session doesn't load as a Wireless or the other way round.

Desktop: the Connections panel has a USB port list (Off, Printer, Wi-Fi adapter) with a readout, and polls `usb-port-state` once a second while Wi-Fi is chosen. Android: the Connections sheet has a USB port row with the same three choices. Both save the choice as `usbPort` in the machine settings and send it at every start. On the Dana Wireless the list is Off and Printer, and a Wi-Fi row (On, Off and a readout from `wifi-module-state`, polled once a second) sends `network-mode wireless|disabled`, saved as `wifiModule`.

### Machine settings

The per-machine settings file `<name>.frond.settings.json` has `infrared`, `serial`, `usb`, `bluetooth` and, on the Dana, `usbPort` (and `wifiModule` on the Wireless). Values:

| Key | Values |
| --- | --- |
| `infrared`, `serial` | `off`, `pty`, `tcp:PORT`, `link:local` (This computer, desktop), `link:ID` |
| `infrared` | also `phone` on a device with the `irPhone` capability: the desktop passes `--irda phone`, Android sends `irda-mode phone` once the core answers and opens no link |
| `infrared` | also `printer` on devices with infrared printing: the desktop passes `--irda printer`, Android sends `irda-mode printer` once the core answers and opens no link. Both poll `irprinter status` every second while it is the choice |
| `infrared` | also `sync` (IR HotSync) on a HotSync device with infrared: the desktop passes `--irda sync`, Android sends `irda-mode sync` once the core answers and opens no link |
| `serial` | `modem` on a device with the `modem` capability and `ppp` for direct PPP on 68k serial ports. Android sends the mode once the core answers. |
| `usb` | `off`, `pty`, `tcp:PORT` |
| `usbPort` | Dana: `off`, `printer` or `wifi`, the USB port choice. The desktop sends `printer attach on` or `usb-port wifi` once the core answers, Android does the same on connect. Older settings with `usbPrinter` true count as `printer`; the file still writes `usbPrinter` when the choice is the printer |
| `wifiModule` | Dana Wireless: `false` when the built-in Wi-Fi is off, left out when on. Sent as `network-mode disabled` or `wireless` at every start, before the USB port choice |
| `bluetooth` | `off`, `radio` (This Frond), `phone` (This Frond with the mobile phone), `socket:/absolute/path`, `link:ID` |

A `link:ID` that isn't in the store acts as `off` and shows as Unknown connection. The Android metadata `settings` holds `infrared`, `serial` and `bluetooth` the same way, with only `off`, `radio` and `link:ID` (and `modem` for `serial`, `phone`, `printer` and `sync` for `infrared`). Nothing goes into the `.frond` session. With a link or `radio` choice the desktop starts the core with `--irda`, `--serial` or `bluetooth-mode` pointing at the hub's sockets.

### btvirt

`make deb` builds `btvirt` with `tools/build-bluetooth-provider.py` and installs it as `/usr/lib/frond/btvirt`. For This Frond's radio the hub looks for `FROND_BTVIRT`, `../lib/frond/btvirt` beside the binary, `btvirt` beside the binary, then the build tree, and runs it in `<runtime>/frond/radio/`. It stops 5 seconds after nothing uses it.

## GDB and PACE monitor

`--gdb PORT` starts a GDB Remote Serial Protocol server on 127.0.0.1 only, with no password. The guest doesn't start until GDB connects. Use an ARM GDB that reads XML target descriptions.

```gdb
target remote 127.0.0.1:3333
info registers
x/8i $pc
break *0xADDRESS
continue
detach
```

Scope:

- One ARM CPU, all-stop mode. r0 to r15 and CPSR (register 25), virtual memory reads and writes through the MMU, step, continue, Ctrl-C, up to 16 address breakpoints (`Z0`, `Z1`).
- Watchpoints (`Z2` to `Z4`), signals, kill, binary writes, VFP and multiple clients aren't supported.
- Detach, EOF or reset clears the breakpoints and resumes the guest. The listener stays open for the next client.
- The debugger runs on the emulation thread, so the desktop socket doesn't answer while it's stopped. The Fast engine isn't used while attached.
- At a PACE (68k) stop the ARM registers show the suspended native context. Native step, register writes and memory writes return `E16` there. Use the monitor commands for 68k state, not `si`.

Monitor commands:

| Command | Meaning |
| --- | --- |
| `monitor pace` | JSON with D0 to D7, A0 to A7, PC, SR and the state pointer, or `available: false` outside PACE. |
| `monitor pace-break ADDR` | Break before the 68k instruction at this hex address (no `0x`, even). Up to 16. |
| `monitor pace-clear` | Remove all PACE breakpoints. |
| `monitor pace-stop on\|off` | Stop right after a PACE exception, before its handler runs. |
| `monitor pace-last` | JSON for the latest PACE exception seen while attached. |
| `monitor pace-step` | Arm one 68k instruction. The next plain `continue` runs it and stops. `monitor pace-step off` cancels. |
| `monitor pace-last-step` | JSON for the last stepped instruction. |
| `monitor attribution` | Foreground app metadata at the TX native UI wait. Names and creators are hex. |

Breakpoints and snapshots aren't saved in sessions. On Android, Settings > Debugger > gdb server binds to loopback by default. Turn on **Allow gdb over the network** in the same settings before starting the machine to connect from another computer.

### SH-3 on the HP 360LX

`--gdb PORT` works the same way on the HP 360LX. `gdb-multiarch` picks `sh3` by itself when it connects; with another GDB use `set architecture sh3`. Use `set endian little` first.

```gdb
set endian little
target remote 127.0.0.1:3333
break *0x12008
watch *(int*)0x10010
monitor asid 12008 2
monitor faults illegal,address
continue
monitor history 50
```

- Registers are r0 to r15, PC, PR, GBR, VBR, MACH, MACL, SR, SSR, SPC and both banks of r0 to r7. `info registers` leaves some out, so use `p/x $sr` or `info all-registers`.
- Up to 64 breakpoints and 16 watchpoints of up to 4096 bytes. Breakpoints never change guest memory. A watchpoint stops after the access, and only sees the CPU, not DMA.
- Memory goes through the TLB as it is at the stop. A page that isn't in it gives an error, even if Windows CE would map it on the next access. ROM and the chip's I/O registers can't be written, and I/O registers outside the CPU can't be read.
- Windows CE 2.0 maps the running process at 0, so the same address is another program's code after a switch. Limit a stop to one address space with `monitor asid`.
- A breakpoint in a delay slot works, and a step from the branch stops in the slot. Changing the PC in a slot drops the branch. If an interrupt or exception comes during a step, it stops at the handler.
- Time doesn't pass in the guest while it's stopped, and it takes the same cycles with or without the debugger. With a breakpoint, watchpoint, fault stop or history on, both engines run one instruction at a time, which is slower.
- There's no debugger on the Windows build.

| Command | Meaning |
| --- | --- |
| `monitor asid [ASID\|any]` | Show the current address space, or limit every stop to one (hex). |
| `monitor asid ADDR ASID\|any` | Limit the breakpoint or watchpoint at this address. |
| `monitor faults [LIST\|off]` | Show or choose the faults to stop on: `address`, `fetch-address`, `illegal`, `tlb-miss`, `protection`, `first-write`, `trap`, `unresolved-miss`. Off to start with. |
| `monitor history [COUNT]` | The last instructions with cycle, PC, ASID, SR and opcode, up to 1024. |
| `monitor history on\|off\|clear` | Record all the time. Otherwise only while running one instruction at a time. |
| `monitor cycles` | Emulated cycles and instructions so far. |

Windows CE takes `tlb-miss` and `fetch-address` in normal running. `unresolved-miss` is a miss CE hands to its exception code, which is a bad pointer or a page it still has to load. It stops in the kernel, and the message gives the instruction and address that missed.

`--fault-history illegal,address` writes up to 1024 instructions for each of the first 32 such faults, with or without GDB.

## 68k Palms (frond-68k)

### Clipboard

`--clipboard` lets Palm apps read and replace host clipboard text while the emulator window has focus. It is off by default. Only enable it for trusted software. The limit is 1,000 Palm bytes. Pasting uses the Western Palm character set and converts line endings to LF. An absent, oversized or unencodable host clip leaves the Palm clipboard alone.

For another host, supply synchronous UTF-8 callbacks in `frondDevice::HostClipboard` (`core/src/common/device/HostClipboard.h`). On the emulator thread set `Feature::SetClipboardIntegration(host.active())` before each `RunEmulation`, then call `frondDevice::ServicePalmClipboard(host)` from `core/src/cloudpilot/frond/PalmClipboard.h` immediately afterwards. The host's `allowed` callback checks user consent and foreground status. Return `std::nullopt` when reading is unavailable. Keep callbacks non-throwing and outside any guest calls. Disable integration at shutdown.

### Running the 68k core

`frond-68k` runs the 68k Palms on the CloudpilotEmu 68k core: the DragonBall EZ ones (Palm IIIx, IIIe, IIIxe, IIIc, V, Vx, m100, m105, Palm OS 3.1 to 4.1), the Palm III (the original DragonBall 328, Palm OS 3.0) and the DragonBall VZ ones (m125, m130, m500, c500, m505, m515, m520, Dana, Palm OS 4.0 and 4.1). It is a separate program from `frond`, built by `make out/frond-68k` (the cloudpilot sources with `FROND_68K=1`, no network proxy, readline or Fast engine) and shipped in the Debian package as `/usr/lib/frond/frond-68k-core` beside `frond-core`. The desktop and Android apps start it for 68k devices. Run it by hand like this:

```sh
out/frond-68k --rom palm-os-3.5-ez.rom --run-for 10 --framebuffer-output out.png
out/frond-68k iiix.frond --serial pty
```

### Command line

`frond-68k [--rom] FILE [options]`. FILE is a ROM or a saved session. `--version` (as the only argument) prints `frond-68k VERSION`. A wrong option prints the usage and exits 2.

| Option | Meaning |
| --- | --- |
| `--rom FILE` | The ROM or session. A plain positional file works the same. |
| `--device NAME` | Expect this device, for example `palm-iiix` or `palm-m515`. |
| `--check-rom` | Check the ROM (header, then Cloudpilot's own check) and print what it found, without starting. Not with a session. |
| `--run-for SECONDS` | Run headless for this many guest seconds, as fast as the host allows, 0.001 to 3600. The guest clock starts at 2026-10-26 00:00:00 and follows guest time, so runs repeat. Not with `--desktop-socket`. |
| `--framebuffer-output FILE` | Save the LCD as a PNG at the end of `--run-for`. |
| `--input-replay FILE` | Replay timed pen and key events and snapshots, the same format as in [Input replay](#input-replay). |
| `--speed original\|uncapped` | Original runs at the device's real clock (16.58 MHz on the IIIx, 20.25 MHz on the Vx and IIIc, 33.16 MHz on the VZ Palms), Uncapped at 8 times that with timers on real time. Default original. |
| `--contrast N` | Screen contrast 0 to 100. Default 50, or the session's. Not on the colour devices. |
| `--window-scale N` | Screen pixels per Palm pixel, 1 to 4. Default 2. The desktop passes twice its own scale. |
| `--window-fit MODE`, `--window-background RRGGBB` | Fit the device to a resizable window (`fit`, `whole` or `fill`) and the colour around it, as for `frond`. |
| `--smooth-lcd` | Smooth pixels instead of nearest-neighbour. |
| `--window-hidden` | Start with the window unmapped, for the desktop app to embed. |
| `--hide-buttons` | Start without the device's button bar art and keys. |
| `--controller-map MAP` | Game controller buttons for the device's keys, as `KEY:BUTTON,...` with SDL button names. |
| `-q`, `--no-sound` | Start with sound off. |
| `--audio-output FILE` | Write the emulated sound to a WAV file. |
| `--audio-period FRAMES` | Host audio period, 64 to 8192. Default 512. |
| `--tone-log` | Print each tone change (`tone: HZ Hz duty D at S s`). |
| `--modem-sync off\|pty\|tcp:PORT\|unix:PATH\|sync` | frond-68k uses this endpoint for a modem call to 4687962. Use `sync` for Sync Manager or a host endpoint for pilot-link. Devices with the `modem` capability. |
| `--serial off\|pty\|tcp:PORT\|unix:PATH\|modem`, `--irda off\|pty\|tcp:PORT\|unix:PATH\|phone` | Connect the serial port or infrared to a host PTY, a loopback TCP listener or a Unix socket. The PTY path is printed. `modem` puts the snap-on modem on the serial port (devices with the `modem` capability): any number dialled connects at 33600 to a PPP server with slirp behind it, guest 10.0.2.15, DNS 10.0.2.3. `phone` puts a mobile phone with the same modem on the IR port (devices with the `irPhone` capability, Palm OS 3.3 or later), reached over IrCOMM. |
| `--usb off\|pty\|tcp:PORT\|unix:PATH\|sync` | Connect the USB cradle on devices with USB. Use `sync` for Sync Manager. |
| `--springboard-attach FILE` | Fit a Springboard image at startup when the Visor has no module. |
| `--springboard-location LAT,LON\|host` | Set the attached GPS module to manual coordinates in decimal degrees, or wait for a host fix. |
| `--gdb PORT` | Start the GDB stub on 127.0.0.1:PORT, see below. |
| `--desktop-socket PATH` | Connect to the desktop's control socket, see [Control socket](#control-socket). The console is off then. |
| `--save-on-disconnect FILE` | As on the ARM core. |
| `--no-web-pages` | Treo 180, 180g, 270 and 300: the Web pages setting off. Blazer gets no SPIN proxy and the ROM's trust anchor isn't swapped. |
| `--web-cookies FILE` | The web pages' cookie jar (the desktop and Android pass `web-cookies.txt` in the machine's folder). Loaded before the first page, written again after a page changes it, removed when it's empty. Cookies with no expiry stay in memory. Without it, cookies are kept in memory only. |
| `--web-block-local` | Refuse web pages on loopback, private, link-local, CGNAT and other non-public addresses: literal addresses and `localhost` before fetching, every address a name resolves to in the fetcher, on every redirect. |

`--work-folder`, `--nand`, `--engine`, `--jog-controls`, `--bluetooth`, `--fast-audio`, `--hide-keyboard` and `--hide-jog-controls` are taken and ignored, as the desktop passes them to every core. `--card-swap`, `--card-identity` and `--card-protected` are refused with a one-line message and exit 2 on every 68k device; cards go in with `--sd-attach` and `--sd2-attach`.

The TRGpro uses `--sd-attach` with the `pc-card` protocol. Pass the quoted absolute card path, its 32-digit hexadecimal identity, `writable` or `protected`, and `pc-card` as one argument. Use `--ms-attach` for the Acer s11 and CLIÉs.

In the window F1 to F4 are the app buttons, the up and down arrows the rocker and Escape power. Typed text goes into the Palm.

68k sessions save bus timing in optional chunk `0x210`, version 1: LCD and refresh
deadlines, fractional charges, the partial usage window and open SDRAM rows.
Restoring this history preserves subsequent cycle charges. Older sessions still
load, with a deterministic starting phase and closed SDRAM rows; they cannot
reproduce bus history that was never saved. Invalid timing state is refused.

### Console commands

Read from standard input, one per line, unless `--desktop-socket` is used. Paths may be quoted.

| Command | Meaning |
| --- | --- |
| `quit` | Quit. |
| `save-session FILE` | Save the session. |
| `load-session FILE` | Load a session. The whole file is checked first and the machine is kept if it is refused. |
| `reset`, `reset-hard`, `reset-noext` | Soft reset, hard reset (erases the Palm), or a reset with extensions not loaded. |
| `input-replay FILE` | Load an input replay. |
| `snapshot FILE` | Save the Palm screen as a PNG. |
| `window-snapshot FILE` | Save the whole window, with silkscreen and buttons, as a PNG. |
| `audio-on`, `audio-off`, `sound-state` | Turn sound on or off, or show it. |
| `serial-mode off\|pty\|tcp:PORT\|unix:PATH\|modem\|ppp\|keyboard`, `irda-mode off\|pty\|tcp:PORT\|unix:PATH\|phone` | Set the serial or infrared endpoint and show its state. |
| `modem-sync off\|pty\|tcp:PORT\|unix:PATH\|sync` | Set the modem's HotSync link and show it. |
| `serial-state`, `irda-state` | Show the endpoint, `off` or `pty\|tcp\|unix ENDPOINT connected\|waiting`, for the modem `modem idle\|dialling\|online 33600` (then `; hotsync` and the HotSync link while it's on), or for the phone `phone idle\|linked\|dialling\|online 33600`. |
| `hotsync` | Press and release the cradle's HotSync button. |
| `backlight-state` | `backlight: on` or `off`. |
| `speed original\|uncapped` | Set the speed. |
| `speed-state` | Measured MHz, the limit, the percentage and the mode. |
| `bus-wait` | The wait states per byte and word cycle for ROM and RAM, as the guest set the chip selects. |
| `bus-timing` | The LCD line and DMA clocks, the DRAM refresh period, the LCD frame rate and the DragonBall registers they come from. |
| `display contrast=N smooth=on\|off` | Change the contrast or smoothing. |
| `launch NAME` | Launch an app by its database name. |
| `hidden [on\|off]` | Test only: set or show the state SDL's background event sets on Android, in which the guest stands still unless a host call is waiting. |
| `cycles` | Test only: `cycles: N`, the guest's system cycle count. |
| `guest-seconds` | Test only: `guest-seconds: S`, the guest time the core has run since it started. |
| `install FILE` | Install a PRC or PDB. |
| `db-list` | List the RAM databases. |
| `db-export FILE`, `db-export-all FILE` | Export the RAM databases, or all of them, to a ZIP. |
| `db-export-db NAME FILE` | Export one database as a PDB or PRC. |
| `gdb-start [PORT]` | Start the GDB stub on 127.0.0.1, port 2159 by default. |
| `gdb-stop` | Stop it and go back to breaking everywhere. |
| `gdb-state` | `off`, or `listening` or `connected`, then `running` or `stopped`. |
| `gdb-app FILE [NAME]` | Tell the stub which executable (COFF or ELF) the app came from, and its database name, see below. |

`launch`, `install` and the `db-` commands call into Palm OS, so they wait for the running app's next event loop call (EvtGetEvent) and run there, and the console takes no other command meanwhile. `launch`, `install` and the exports wake a sleeping Palm first with a power button press; `db-list` leaves it asleep and says so. If the app is busy for 30 guest seconds, the Palm is still asleep 5 guest seconds after that press or the debugger has stopped it, the command fails with the reason (`export failed: Palm OS is busy, ...`) and the session runs on. After an install, as after a HotSync, the app with the database's creator gets `sysAppLaunchCmdSyncNotify` unless it's in front, and an app installed while the launcher shows makes the launcher reopen with it listed. Another app in front stays.

### Control socket

The framing, the replies and the events are the same as for `frond`. `frond-68k` answers these: `keyboard-grab` (`on` or `off`), `device-state`, `guest-ready`, `replay-state`, `input-replay`, `save`, `install`, `export`, `export-db`, `db-list`, `launch-app`, `reset`, `hard-reset`, `quit`, `serial-state`, `serial-mode`, `irda-state`, `irda-mode`, `irda-stats`, `irda-sync-support`, `serial-stats`, `modem-sync`, `speed-state`, `display` (`contrast=` and `smooth=`), `sound-state`, `sound-mode`, `audio-on`, `audio-off`, and the 68k Palms' own `hotsync`, `speed` (`original` or `uncapped`), `backlight-state` and `gdb-start`, `gdb-stop`, `gdb-state`. `guest-ready` and the commands that need Palm OS answer `not-ready` until the UI is up. `install`, `export`, `export-db`, `db-list` and `launch-app` wait for the app's event loop as on the console, holding back later requests, and answer `not-ready` with the reason if it doesn't come, or `asleep` when the Palm is asleep (`db-list` without `wake` doesn't wake it), as on `frond`. `window-id` is answered as on `frond`. Events are `ready`, `close`, `shortcut`, `serial` and `infrared`.

What a 68k Palm doesn't have answers as absent to the state queries the desktop asks every device (`network-state` `disabled`, `hold-state` `unavailable`, `keyboard-state` `detached` unless the Palm Portable Keyboard is on the serial port, `usb-state` `off`, `sd-state` `none`, `microphone-state` and `microphone-epoch` `off` and `0`; `sd-state` is `none` on the ones without a card slot) and with `unsupported` to the rest: `usb-mode`, `bluetooth-state`, `bluetooth-mode`, `hold`, `keyboard-attach`, `keyboard-key` (without the Palm Portable Keyboard), `microphone-mode`, `network-mode` (other than `disabled`), `guest-orientation`, `rotate`, `replay-snapshots`, `sd-*` and `ms-*`.

Visor slot commands are `springboard-state`, `springboard-attach FILE`, `springboard-eject`, `springboard-insert` and `springboard-export FILE`. Export the ejected module and any mounted MMC images you want to keep before discarding them with `springboard-replace FILE`. `springboard-network` reports the module's PPP state. The GPS commands are `springboard-location-state`, `springboard-location manual LAT,LON`, `springboard-location host` and `springboard-host-fix LAT,LON`. Send `springboard-host-fix` without a position to clear the live fix. MiniJam commands are `springboard-mmc-state`, `springboard-mmc-mount SLOT FILE`, `springboard-mmc-discard SLOT` and `springboard-mmc-export SLOT FILE`, with slots A and B.

### Debugging 68k apps with GDB

The 68k runner has its own GDB stub on 127.0.0.1, off by default. Start it with `--gdb PORT` or the console command `gdb-start [PORT]` (2159 by default); `gdb-stop` and `gdb-state` stop it and show it. The monitor commands of the ARM stub don't exist here.

To debug an app built with prc-tools, install its `.prc`, then tell the stub which executable it came from so it can find the code and relocate the symbols:

```sh
gdb-app path/to/hello Hello      # the COFF or ELF file, then the database name
```

Then connect with prc-tools' gdb:

```sh
m68k-palmos-gdb hello
(gdb) set remotetimeout 120
(gdb) target remote 127.0.0.1:2159
```

With an app set, gdb waits at `target remote` until the app starts and stops at its first instruction (gdb 5.3 crashes if it first stops outside the app). Launch the app on the Palm. From there `break`, `continue`, `next`, `step`, `stepi`, `finish`, `info registers`, `bt` and `detach` work. A `next` over a call that waits for input, like an alert, only comes back once you answer it on the Palm. An app built for a newer Palm OS than the ROM (for example a 3.5 app on the 3.1 ROM) shows its "needs Palm OS 3.5" alert first.

gdb-multiarch can't read prc-tools' COFF files. Use it with `set architecture m68k`, `set endian big` and breakpoints at addresses: `gdb-app` prints how far the code moved, add that to the symbol's address from `m68k-palmos-nm`. On Android the gdb server is on in Settings, as for ARM.

The debugger costs almost nothing while no gdb is connected.

### Serial PPP

`tools/palm-pppd.sh` connects the serial port to slirp or pppd, see [68k Palm serial and PPP](using-frond.md#68k-palm-serial-and-ppp).

### Modem and mobile phone

The snap-on modem (`modem` capability, every 68k Palm except the m100 and m105) and the infrared phone (`irPhone` capability: the 68k Palms, T|X, TG50, E2, E3, Zire 72) are the core's own, with no link or socket. Both run one engine from `src/common` on guest time: `HayesModem`, `PppServer` and slirp (`SlirpIp`), and for the phone IrLAP, IrLMP, IAS, Tiny TP and IrCOMM (`src/common/ir`). A call isn't saved, only that one was up: the session keeps the modem's settings and S registers in a `modem-call` or `phone-call` metadata line, and on load the modem is back in command mode with them and says NO CARRIER. The phone says it once the guest's IrLAP has timed out and IrCOMM opens again, with a CD drop in the first DCE lines. Palm PPP doesn't notice either (the EZ serial port has no DCD, PPP ignores the text and sends no LCP echo), so the guest needs Disconnect and Connect in Network.

| What | Value |
|---|---|
| Flags | `--serial modem`, `--irda phone`, `--modem-sync` (the desktop passes `pty` for every `modem` device) |
| Console and control | `serial-mode modem`, `irda-mode phone`; `unsupported` on other devices, and for the phone on a 68k ROM before Palm OS 3.3 |
| Settings values | `serial` `modem`, `infrared` `phone` |
| `serial-state` | `modem idle\|dialling\|online 33600`, then `; hotsync pty PATH connected\|waiting` (or tcp, unix) with a HotSync link |
| `irda-state` | `phone idle\|linked\|dialling\|online 33600` |
| Desktop text | "Modem: idle", "Modem: dialling", "Modem: online at 33600", each with ", HotSync on PATH", and the same with "Mobile phone:" ("linked" too) |
| Exclusive | The phone and the infrared keyboard refuse each other; the desktop greys the keyboard while the phone is on |

The line is 33600. The guest is 10.0.2.15, the router 10.0.2.2 and DNS 10.0.2.3, with slirp behind it. PPP is async HDLC with LCP, PAP accepted if sent, and IPCP with DNS. A `login:` and `Password:` prompt comes first that takes any line, and the first 0x7e starts PPP, so the Unix template and Windows RAS both work. `login:` repeats every 3 s until something is typed, since the Palm throws away what comes in the first seconds after CONNECT, and the call hangs up after 60 s with no login. On Android DNS comes from `HostDns`, started by `FrondActivity`, which `Frond68kActivity` extends.

AT commands (`HayesModem`):

| Command | Does |
|---|---|
| `AT`, `A/` | Prefix (case folds); `A/` repeats the last line |
| `D`, `DT`, `DP` | Dial. Digits, `*`, `#`, `A` to `D`, `,` (S8), `W`, `@`, `!`, `;`, `L` redials. Dial time is S6 plus 100 ms a tone digit (pulse: 700 ms plus 100 ms a pulse), then 6 s of handshake, capped by S7 |
| `A` | NO CARRIER, there is never a call to answer |
| `E`, `Q`, `V` | Echo, quiet and verbose results (numeric CONNECT is always 1) |
| `X0` to `X4` | Result set. X0 and X1 can't give NO DIALTONE or BUSY, X2 not BUSY; above 4 is ERROR |
| `H`, `O`, `Z`, `&F` | Hang up, back online after `+++`, reset, factory settings |
| `I` | 0 gives the line speed, others "Frond data modem" |
| `Sn=v`, `Sn?` | S-registers, `?` prints three digits. S0, S2 (escape), S3, S5, S6, S7, S8, S12 are used |
| `&Dn` | A DTR drop does nothing (0), goes to command mode (1), hangs up (2) or resets (3) |
| `&C`, `&K`, `+...`, `*NCnn` and other vendor commands | Taken and ignored |
| `B`, `C`, `L`, `M`, `N`, `W` and other letters | Taken and ignored |
| `+++` | Escape after a guard time (S12 in 20 ms steps) on guest time, then `ATO` or `ATH0` |

Results: OK, CONNECT 33600, NO CARRIER, ERROR, NO DIALTONE, BUSY, NO ANSWER. Unknown letters give OK. Turning the serial line driver off powers the modem down: it hangs up and resets.

HotSync by modem: each dial picks the far end in `LineSwitch` (`src/common/modem/LineSwitch.h`). A number whose digits end in 4687962 (`kHotSyncNumber`, HOTSYNC on a keypad, so a dial prefix still works) goes to a `PipeLine`, whose raw bytes the transport passes to the `--modem-sync` link both ways; with that link off it gives NO ANSWER. When a TCP or Unix client, or a PTY's reader, that was there during the call goes away, the modem gives NO CARRIER once the bytes it sent last have reached the guest, or after a second with none taken (in online command mode they're dropped). Every other number goes to the PPP server, where Network HotSync reaches `pilot-xfer -p net:127.0.0.1` through slirp at 10.0.2.2 (TCP 14238). The Palm first sends a UDP wakeup (0xfade, type 1) to 14237 and connects only once it comes back as type 2; pilot-link has no UDP side, so `SlirpIp` answers a wakeup to 10.0.2.2 itself and doesn't pass it on.

Dial plan: the default plan is empty, so every number connects. `HayesModem::Options::dialPlan` maps dialled digit strings to BUSY, NO ANSWER, NO DIALTONE or NO CARRIER for tests. An empty number gives NO CARRIER.

IR phone details: it answers discovery in a random slot as "IrCOMM" (hints PDA and IrCOMM), takes SNRM with up to 115200 baud, window 1 and 512 byte frames, answers at the guest's own minimum turnaround, and serves `IrDA:IrCOMM` and `IrDA:IrLMP` in IAS. IrCOMM is 9-wire cooked, 3-wire cooked or raw, and the modem is powered while IrCOMM is open. `irda-stats` gives `frames_in= frames_out= bad= connects= resent= timeouts=`.

IR printer details: `irda-mode printer` (or `--irda printer`) puts an IrDA printer on a supported infrared port, "Frond Printer" with the printer and IrCOMM hints. It serves IrLPT (IAS class `IrLPT`, IrLMP LSAP 4, what PrintBoy uses) and IrCOMM. Each connection is a job, ended by the guest's LM disconnect, IrLAP DISC or its disconnect time; finished jobs are held until `irprinter save` or `clear`. A load or reset drops a job still coming in. An overflowing job gets an LM disconnect on IrLPT or IrCOMM. The desktop and Android reuse the USB printer's job handling for it (`PrinterPanel` and `PrintJob`, `PrintJobs` and `PrintStore`) with the `irprinter` command; unsaved or arriving output is confirmed before the choice changes. On Android one notice and one notification cover both printers on a Dana: "2 prints ready" with Show, which opens the Connections sheet's prints.

IR HotSync details: `irda-mode sync` (or `--irda sync`) puts a PC on the IR port, "Frond" with the computer and IrCOMM hints (`frondIr::IrSync`, the same IrLAP, IrLMP, IAS, Tiny TP and IrCOMM as the phone). Its IrCOMM port is a Sync Manager endpoint with transport `infrared`, so the HotSync app's IR to a PC/Handheld runs the serial HotSync protocol (SLP, PADP, CMP) to the machine's profile; the CMP answer keeps the speed. `irda-state` gives `sync idle|linked|open; ` then the `sync-state` line. On frond-68k it needs Palm OS 3.3 or later, and `irda-sync-support` answers `yes` or `no` for the running ROM; on frond only Palm OS devices take it. `sync-start` still uses the cradle; start an IR HotSync from the HotSync app.

Bluetooth phone (desktop only, any `bluetooth` device): the settings value `bluetooth` `phone` is This Frond's radio with `"phone": true` in the hub's `bt-attach`. While any machine asks for it the hub runs `bluetooth-opp-peer RADIO-SOCKET --dun` beside `btvirt` (`FROND_BT_PHONE`, else `../lib/frond/bluetooth-phone`, `bluetooth-phone` beside the binary, then the build tree; installed by `make deb` as `/usr/lib/frond/bluetooth-phone`). The hub's state is `nophone` when it's missing. The peer prints `DUN_STATE idle|dialling|online SPEED|off` lines; the hub passes the last one on as `call` in the attach status (`off` as `idle`). The peer is "Frond Phone" (class of device 0x52020C, address 02:46:52:4E:44:50 written with 0xfc01 at start, so a pairing holds whatever order radios join) with PIN 1234 and an SDP record for Dial-up Networking (0x1103, 0x1201) on RFCOMM channel 9. It takes one call at a time: another link's connect is ignored while a call is up, and the call ends on an RFCOMM DISC, L2CAP close or the link going. The channel's bytes go to `tools/bluetooth-dun.cpp`, a C shim over the same `HayesModem`, `PppServer` and `SlirpIp` on monotonic time, powered while the channel is open.

For local HotSync over Bluetooth, run `bluetooth-opp-peer RADIO-SOCKET --spp-hotsync --sync-folder DIR` beside `btvirt`. Pair with **Frond HotSync** from a Palm connection set to PC via Bluetooth and use that connection in HotSync. The peer advertises Serial Port (0x1101) on RFCOMM channel 9 and runs the Sync Manager's serial protocol on it. The peer sends up to the negotiated RFCOMM frame size and waits for credits when the link uses credit-based flow control. Use `--sync-profile NAME` to select a profile and `--pin PIN` to set the passkey (default 1234).

### Bluetooth GPS replay

For Bluetooth GPS replay, run the peer on the same private `btvirt` BR/EDR socket as the guest controller.

```sh
build/bluetooth-opp-peer/bluetooth-opp-peer RADIO-SOCKET --spp-gps REPLAY
```

Pair with **Frond GPS** using PIN 1234, or set a PIN with `--pin PIN`. On Windows Mobile, select the receiver on the outgoing Bluetooth serial port and set the GPS app to use that port.

The replay is a text file with checksummed NMEA sentences, one per line. Put a blank line between each second's sentences and send RMC before GGA. Include void RMC and no-fix GGA lines to replay a loss of fix. The peer sends CRLF on the wire, goes quiet at the end of the file and starts from the beginning each time the serial channel opens.

## Tungsten T and T2 slider

The control socket sends a `slider` event with `open` or `closed` when the slider moves.

## Machine management API

Desktop uses `SessionStore.h` and Android uses `Sessions.kt` with the shared rules in `core/src/common/session/MachineStore.h`. Android calls them through `MachineStore.kt` in the storage library.

- Use `freeName` for a display name and `reserve` to claim a new folder. Android uses a UUID for the folder. Desktop uses the machine name.
- A rename keeps the identity. Android updates the display name under its metadata lock. Desktop holds the old and new locks and uses `renamed` and `publish` to move the save and its sidecars together.
- For a duplicate, hold the source lock and call `duplicateCards` with the card library state. Give the copy a new identity. A card in another machine can be linked or left out.
- Check the header with `checkImport` and select portable files with `classify` and `packable`. Check device-specific media before accepting them. For export, `canExport` checks whether a settled save is enough when the machine is running.
- Use `publish` only between private or locked folders. It moves the listed entries and reverses completed moves on failure. Keep the source folder until the move succeeds.
- To delete a machine, hold its run lock, return its cards to the library and call `removeContents`. The caller removes the lock and empty folder last.

Use `faxLimit` for a portable `cards/fax-XXXXXX.tif` path. For the Nokia 9000, 9000i, 9110 and 9110i, call `geosLimit(device, relative, unsavedDuplicate)` before extraction. Zero rejects the path. Call `geosFile(folder, device, relative, unsavedDuplicate)` in the locked source or private staging folder to check the file. Only pass true when duplicating an unsaved machine. This allows the raw startup `nokia-geos-mmc.img` on the 9110 and 9110i. Saved cards use the usual SD files.

## Printing API

Use `frondPrint::Printers` in `shared/print/Printing.h` with the machine’s USB printer, infrared printer, Printer via PC and serial printer capabilities. `available` lists the choices, `command` gives the control socket name and `poll` checks the current selection. Serial and Printer via PC may still have output after disconnecting.

- Call `ready` with the attachment, completed byte count and idle time in milliseconds. Collect after three seconds of quiet. Keep incoming infrared bytes separate until the job finishes.
- Append each saved job to the held bytes under the spool lock or on the desktop UI thread. Call `Ledger::received` with the new total and keep the returned state’s version with the preview.
- `preview` gives pages for the system printer or PDF adapter. Printer via PC uses WPRT. The other printers use Generic text. Offer raw export even when the data cannot be drawn.
- Save the original bytes unchanged. Call `finish` with the captured version and outcome after a successful export, print or discard. If the version changed, keep the held data.
- Each printer keeps up to 32 events for the current run in `Ledger::history`. Android reads them through `PrintJobs.history()`. Events store only the version, held byte count and outcome. They contain no document data.

## Firmware API

Use `frondImages` in `core/src/common/Firmware.h`. The desktop picker and Android’s `FirmwareStore`, `TungstenRom` and `PalmUpdater` use the same routines.

- `layout` gives the primary file name and whether a second NAND file is required, optional or unused. The Treo 650, Microsoft Device Emulator and Sony Ericsson firmware sets have their own selectors.
- `identify` and `model` recognise the split Tungsten T and T2 archives and the Treo 600 updater. Use `extract` to build the ROM in a scratch file. `candidate` and `inspect` check Tungsten T5 and LifeDrive updaters.
- Validate the staged files with the device loader before calling `install`. Under the firmware lock, call `recover` before staging and keep the lock through installation. Desktop uses `.part` and Android uses `.new`. An omitted optional NAND removes the previous image. On a failed move, installation tries to restore the old files and the unsupported firmware marker.

For three-part firmware, use `frondImages::RitaSet` in `core/src/common/RitaSet.h`. Choose `Family::PSeries` (32 MiB per file) or `Family::S80` (40 MiB). Android uses `RitaFirmware` with `s80 = true` for Series 80. Only P-series sets can carry the `any-firmware` marker.

Under `active-set.lock`, write and flush `core.bin`, `language.bin` and `c-drive.bin` in a fresh `set-` directory with a six-character ASCII letter or digit suffix. Call `activate` after validation. It replaces the ten-byte `active-set` file atomically and removes old sets only after flushing the directory. Use `active` to read the selected directory name and `remove` under the lock to clear the selection and sets.

## Connections API

Use `frondConnection::Connections(deviceType).route(port, scheme, occupied)` in `core/src/common/Connections.h`. Pass the part of the saved choice before the first colon. Keep addresses and credentials inside the transport. The result gives the endpoint kind, the mode command and a status. The platform resolves peer IDs, keeps its existing socket arguments and checks device-specific services. Only a transport that supplies an infrared board may opt in to the `board` scheme with `boardAvailable`. The route decision uses `Peripherals::port` and has no side effects.

Give each exclusive port one `PortOwner`. Any control thread may call `claim(baud)`. A successful claim returns a generation. Check every new guest rate with `changeBaud` and decline unsupported rates. A transport thread can call `revoke` or `linkLost` without waiting for the emulator or calling the UI. On close call `release`. Pass the original generation to each operation and stop producers before destroying the owner.

Tag received bytes (including loss indications) and send completions with the claim generation. The emulator thread calls `receive` or `complete` when it takes an event from the transport queue and drops it unless the result is `Ready`. A timed completion marks the last byte leaving the wire or a transmission cut short, in nanoseconds on the transport clock. TCP and PTY give `Unknown` with time zero. Android also checks the generation on link engine callbacks. None of these checks advance the guest clock.

## Peripherals API

Use `frondPeripheral::Peripherals` in `core/src/common/Peripherals.h` with the device type. Android uses `Peripherals.kt` with the device ID. The device profile lists present and working hardware. Use `hardware` to tell absent hardware from a pending driver. It includes the Spitz USB host on the shared cable connector.

For a live change, pass the current attachment and any competing use of the connector. A successful result gives the control socket command. Wait for the reply before recording an attachment. The core checks the actual hardware again.

- `port` checks a serial, infrared, Bluetooth or USB port. A fitted 3Fax occupies serial and the infrared keyboard uses the beam port.
- `keyboard` checks the keyboard model and connector. Use `on` or `off` for infrared and `keyboard` or `off` for serial.
- `card` checks the Series 7 and netBook PC Card slot and the netPad radio slot. Pass each accessory’s last reply, including whether storage occupies the slot. An inserted card can be ejected while another card’s state is unknown.
- `usbChoices` lists the available dock choices. `usbHost` with an empty choice returns the command to read the dock. With the first word of its reply as the current attachment, request `drive`, `mouse`, `keyboard`, `printer` or `off`. Send the image path for a drive. Detach before changing accessories. On a Spitz board disconnect the USB cable before inserting a drive.

## Messaging Centre API

Use `frondRadio::MessagingCentre` in `core/src/common/radio/MessagingCentre.h`.

- In a frontend, call `Open` on the messaging folder. Use `Register` with the saved machine ID and its SMS and MMS capabilities to get a stable number. Use `SendText`, `SendJpeg`, `Messages`, `AttachmentBytes`, `Retry` and `Discard` for the conversation.
- In a running machine, call `Attach` once per mailbox. Pass the returned router, number and capabilities to the radio and the MMS service to the data connection. A second attachment fails while either service holds the number.
- On the modem thread, use `Radio` to send SMS and poll for deliveries. Reserve space before acknowledging a delivery. Only an unknown number falls back to the paired line. Use `SendSmsResult` to distinguish an unknown number from an unavailable recipient.
- Call `Radio::Reject(id)` for a message the handset cannot decode. The Centre marks it failed and keeps it for retry. Leave a message queued if the inbox is full.
- Use `Calls::Reject()` for a second call on a busy line. It leaves the current call’s audio intact. Use `ClearReceivedVoice()` on hold to clear only the incoming samples.
- Use `Calls` for dialling, answering, hanging up and sending and receiving 8 kHz mono audio. Pass a cellular link for GSM. The default line echoes the CDMA test call.
- Include `radio/MessagingFax.h` for `Fax`. Use `Publish` for each completed TIFF and `Pages` and `Read` with the machine’s cards folder. These operations also work when the machine is stopped.

## Recovering organiser links

When two unlinked records have the same contents as the handheld stores them, Frond links them one for one. A name, phone number, event title and date, task title or memo heading can suggest a match. A record with no candidate syncs as a new record.

- In a device session, look for `SyncChange::possibleMatch` on a conflict. Set `JobControl::decideMatch` to handle these separately, or use `decide` for all conflicts. Check `allowed` before offering a choice. Private comparisons hide both records and rule out overwriting either one.
- Return `handheld` or `computer` to use that version, `both` to keep the records separate or `defer` to ask again next time. With several candidates, keeping two separate can lead to another question. A missing answer defers the match. In a preview, pass decisions by change ID with the plan's token.
- On Windows Mobile 5 and 6 a new or reset partnership can take an extra round. With two-way sync and existing profile records, Frond waits for the handheld's upload before offering unmatched records. A deferred match stays on hold across syncs.

## Finding duplicate organiser records

Sync the handheld first to include its latest changes. In Sync Manager open Find duplicates for that profile. After a merge or undo, sync again to apply the changes to the handheld. Each handheld uses its usual sync settings.

For a client using `SyncProfile`, take the profile's `ProfileSyncLock` for each operation and release it while the user decides.

- `FindDuplicates` returns identical pairs first, then possible matches. It includes records with separate handheld links. It leaves out private, archived and deleted records and records waiting for a sync decision or an unfinished write. A shared note, address and birthday, or time and place can suggest a pair after a name or title changes.
- Pass `more` and advance `skip` by the number of pairs returned. Each page holds up to 100 pairs or about 8 MiB, with at least one pair when there are results. Start over after a change.
- Pass a pair to `ResolveDuplicates` with the preferred record in `a`. It fills empty fields from `b` and marks `b` deleted. Only identical pairs can be merged in a batch. Pass true for `keepSeparate` to exclude a pair from later scans. Skipping a pair leaves it for another scan.
- Offer `UndoDuplicates` when `canUndo` is true. The profile keeps one merge or batch across restarts. Undo checks the records again and refuses to overwrite later edits. If a merge or undo fails because the records changed, scan again.

## Organiser sync on a Palm

`frondDevice::PalmSession` (`core/src/common/device/PalmDevice.h`) previews and syncs contacts, calendar, tasks and memos.

- Open a session with `OpenPalm`, or lend it the client of a HotSync that's running with `BorrowPalm`. The handheld needs a HotSync user, or the sync ends with `refused`.
- Call `PreviewSync`, show the plan, then call `Sync` with the plan's token in `expected`. If either side changed since, it ends with `changed` and you start again from a new preview.
- Set `JobControl::decide` for conflicts and kinds with a preview rule. Return nothing until there is an answer, the session keeps the handheld on the line meanwhile. What you defer comes up again on the next sync, and the handheld keeps its own marks for that kind.
- After `uncertain` or `disconnected`, open a new session and sync again. What did arrive is found there.
- Set `SyncRequest::linkIdentical` for the first sync of a profile that lost its links. This also checks for contacts with a missing photo and asks about every batch of deletions in `decideRemovals`.
- With a borrowed session, write the handheld's last sync computer (`WriteUserInfo`) and end the HotSync yourself.

## Organiser sync on a Pocket PC 2003

A Windows Mobile session on the legacy route (`core/src/common/device/WindowsMobileDevice.h`) syncs contacts, calendar, tasks and memos with Pocket Outlook, with the same calls and rules as on a Palm.

- Open a session with `OpenWindowsMobile`. For a lent RAPI client, pass `BorrowWindowsMobile` a `NetworkLink` that listens on port 5678 as `replication`. Without it that session has no organiser sync.
- `PreviewSync` changes nothing on the handheld. A `Sync` that has something to do sets up this computer's partnership, and ends with `refused` when both places are taken or the user connected as a guest.
- Memos need a rule or a choice in the profile, or only the handheld's come over. Private ones go only with `privates` in the rule. Notes with a drawing stay on the handheld and count as `unsupported`.
- `SyncRequest::linkIdentical` isn't needed, identical records are always linked.

## Treo 650 phone

`phone-state` reads radio, SIM and signal state. Send `phone-power` with `on` or `off`, `phone-sim` with `in` or `out` on GSM with the radio off, and `phone-signal` with a number from 0 to 31. The controls return the new phone state.

The frontends pass `--messaging-folder` for the local Messaging Centre store and `--messaging-machine` for the saved machine's ID. The same ID opens the same conversation after a rename.

To try GSM voice on one computer, start two native cores with `FROND_TREO_GSM_LINK` set to two unused loopback UDP ports, separated by a colon. Reverse the port order for the second core. The core with the lower local port has +12025550101 and the core with the higher one has +12025550102. Turn both radios on and dial the other number in Phone. The Messaging Centre's session numbers are for SMS and MMS.

## Environment variables

### Core

| Variable | Meaning |
| --- | --- |
| `FROND_JIT` | `1` or `0` picks the Fast or Exact engine at run time, over `--engine`. |
| `FROND_JIT_SYNC` | `1` waits for each compile where it was asked for, so runs repeat exactly. `0` uses the compile thread. Tests and replays default to sync. On Linux x86-64 with X51v Fast defaults, each JIT has a 96 MiB code cache with background compilation and 64 MiB in sync mode. |
| `FROND_JIT_THREAD` | `0` compiles in place instead of on the compile thread. |
| `FROND_JIT_AHEAD` | How many links on from a requested block to compile ahead. `0` is off, the default. |
| `FROND_JIT_HOT` | Times a block is reached before it's compiled. `1` compiles at once. Default 4. |
| `FROND_JIT_MAX_UNCHECKED` | Most cycles generated code runs without checking its budget. `0` means unchecked. |
| `FROND_JIT_STATS` | Print JIT counters at exit. |
| `FROND_JIT_REUSE_PROFILE`, `FROND_JIT_INVAL_LINE_PROFILE` | With `FROND_JIT_STATS`, also count the reuse of saved blocks across translation tables, or the instruction cache line invalidates by instruction address. |
| `FROND_JIT_TTB_TAGS` | `0` turns off the Zaurus Fast engine's keeping of each process's user code by translation table. |
| `FROND_JIT_TTB_LAZY` | On ARM64 and x64, Zaurus Fast with background compilation checks guarded user code pages when execution reaches them after a mapping change. Set to `0` to check all pages for the current process at once. |
| `FROND_JIT_TTB_GUARD` | `0` makes the Zaurus Fast engine drop user code pages Linux unmaps instead of keeping them behind a page guard. |
| `FROND_JIT_NO_KEEP` | Any value turns off the ARM920T (Zodiac) Fast engine's keeping of page table word records. |
| `FROND_JIT_XSCALE_FULL_MAP` | Set to `1` to check all compiled code pages on XScale FCSE mapping checks. |
| `FROND_JIT_NO_MVA` | Set to `1` to key ARM920T and XScale Fast maps by virtual address in FCSE mode and discard low entries on each FCSE PID change. |
| `FROND_JIT_NO_SUBPAGED` | Set to `1` to disable XScale's Fast map entries for pages with 1 KiB subpages. |
| `FROND_JIT_NO_STORE_WORDS` | Set to `1` to disable the ARM920T Fast path for stores to writable words on RAM pages that hold code. |
| `FROND_JIT_FASTMEM` | Set to `1` on arm64 with 4 KiB pages to let generated code reach guest memory through the reserved arena directly. Off by default. |
| `FROND_JIT_FASTMEM_VERIFY` | Any value but empty or `0` reserves that arena on any host and checks its mapping against the JIT's page tables, stopping on a mismatch. For tests. |
| `FROND_PXA270_IRQ_MASK` | Set to `1` to check IRQ and FIQ against their own CPSR masks on PXA270 devices (the ARM920T checks them that way already). Used by the JIT differential test. |
| `FROND_PXA270_TTB_HEAT` | On ARM64 and Linux x64, `1` counts PXA270 user block visits per translation table with background compilation. Zaurus defaults to 16 visits per user block and 2 per kernel block unless `FROND_JIT_HOT` is set. |
| `FROND_QUEUED_BRANCHES` | `2` or `4` lets a PXA270 Fast run queue that many branches in generated code. Default 1. |
| `FROND_DELAY_SKIP`, `FROND_POLL_SKIP` | Set to `0` to disable Fast delay-loop or GPIO polling-loop skips, respectively. |
| `FROND_COMMIT` | The commit `libraries.tsv` in a package names, for a container without git. The package targets set it. |
| `SSL_CERT_FILE` | The certificates the AppImages check secure web pages with, over the system's. |
| `FROND_COPY_SKIP` | Set to `0` when a Series 5mx Pro machine is made to turn off only the skip of the bootloader's sector copy from the CF card. `FROND_POLL_SKIP=0` turns it off too. |
| `FROND_JIT_COMPILED_TAILS` | Set to `0` so a Fast block that doesn't fit the cycles left runs in the interpreter instead of its checked compiled version. Not for the ARM920T. |
| `FROND_JIT_LOOKUP_CACHE` | Set to `0` to turn off the Fast engine's lookup caches in front of its code page and store page maps. |
| `FROND_JIT_HINT_DROP_WALK` | Set to `1` to walk all of a page's cache hint entries each time the hint drops them, for measuring. |
| `FROND_JIT_NO_HINT_WORDS` | Set to `1` to turn off the XScale Fast store word masks for pages with 1 KiB subpages. |
| `FROND_JIT_MEMORY_RUNS` | Set to `0` to look up each word separately in Fast LDM and STM transfers. This also turns off call learning. |
| `FROND_JIT_FIXED_POINT` | In Fast with XScale FCSE, grouped memory transfers and the full memory model, Linux x86-64 recognises whole fixed-point divide and reciprocal routines. Set to `0` to disable whole calls or `1` to include multiplication. Other x64 hosts default to off. |
| `FROND_JIT_LEARN_CALLS` | Set to `0` to turn off learning and replaying repeated ARM calls. On by default for the Axim X51v in Fast on Linux x86-64, Linux ARM64 and Android ARM64 with the full memory model and grouped transfers. Fastmem disables learning. |
| `FROND_JIT_LEARN_LOOPS` | Set to `1` to try batching hot ARM countdown and checksum loops on Linux x64, Linux ARM64 and Android ARM64 in Fast with background compilation on XScale without FCSE or late memory charges. Set `FROND_JIT_LOOP_STATS=1` as well to print native iteration counts when the JIT closes. |
| `FROND_JIT_SHARED_HIGH` | Set to `0` so ARM920T Windows CE Fast keeps a copy of the code above 32 MB for each process instead of one shared copy. |
| `FROND_JIT_WORD_HIDE` | Set to `0` to turn off the Fast hiding of page table words the kernel clears and puts back, on the Device Emulator and the iPAQ h4350. |
| `FROND_JIT_XSCALE_KERNEL_OPS` | Set to `0` to run the Windows CE kernel's coprocessor and mode instructions in the interpreter on the XScale machines that run them in generated code. |
| `FROND_PXA_LITE` | Set to `0` to keep the full memory timing model in Fast on the XScale machines that use the lite one at Original. |
| `FROND_WINCE_HLE` | Set to `0` to turn off the Fast engine's native Windows CE slot clear and restore. Takes effect for code compiled after. |
| `FROND_WINCE_ABORT_IN_RUN`, `FROND_WINCE_API` | Set to `0` to leave Windows CE data aborts, or API trap prefetch aborts, from generated code to the end of the Fast run instead of taking them in it. |
| `FROND_SH3_SINGLE_STEP` | `1` runs the HP 360LX's Exact engine one instruction at a time, without the block runner or quiet chains. For tests; `test-sh3-jit-differential` uses it as the reference. |
| `FROND_ASP_POLL_SKIP` | Set to `0` to disable the Zodiac Fast skip for the pen FIFO poll. |
| `FROND_CARD_POLL_SKIP`, `FROND_CARD_LOOKAHEAD` | Set to `0` to turn off the Zodiac's Fast skip of the ROM card driver's STATUS waits, or its Fast card lookahead (the MMC/SD status reads worked out ahead of the board's time). |
| `FROND_SLOT2_LEAN`, `FROND_SLOT2_POLL_SKIP` | Set to `0` to turn off the Zodiac's Fast lean path for the second SD slot's block reads, or its Fast skip of that slot's status waits. |
| `FROND_SURFACE_WAIT_SKIP` | Set to `0` to turn off the Zodiac Fast skip of Xploids' draw retry. |
| `FROND_ZODIAC_CROSS`, `FROND_ZODIAC_CROSS_END` | Set to `0` to stop a Zodiac Fast quiet span running past the queued graphics batches' completions, or past the last one's. |
| `FROND_ZODIAC_KEEP_CHECKS`, `FROND_ZODIAC_SUBMIT_LAG` | Set to `0` to turn off, in Zodiac Fast, keeping the lean CS5 checks across a lagged ring submit, or leaving the board behind the chip at a ring submit. |
| `FROND_ZODIAC_DEFER_SUBMIT`, `FROND_ZODIAC_DEFER_CROSSING` | Set to `0` to turn off, in Zodiac Fast, queuing a ring submit without charging the cycles before it, or doing that past queued batches' completions in a crossing span. |
| `FROND_ZODIAC_GFX_THREAD` | Set to `0` to run the Zodiac Fast engine's graphics fills on the emulation thread instead of the fill worker thread. |
| `FROND_ZODIAC_GFX_STATS` | Print the fill worker's counts (jobs, waits, full ring, wakes, busy time) when the process exits. |
| `FROND_INPUT_TRACE` | Write host input timing to this file, or set it to `stderr`. |
| `FROND_FRAME_TRACE` | Write a line per frame handed to the window to this file: host time, guest time and the host time the guest's time stands for (the end of the last slice in real time), all in microseconds. |
| `FROND_ZODIAC_STOP_ON_EXCEPTION` | Stop at a Zodiac CPU exception instead of handing it to the guest. |
| `FROND_ZODIAC_BT_LOG` | Print Zodiac Bluetooth diagnostics. |
| `FROND_H4350_BLUETOOTH_TRACE` | Print iPAQ h4350 radio power changes and HCI command opcodes. |
| `FROND_ACX_TRACE` | rx1950 Wi-Fi trace. Set to `1` for firmware activity or `2` to include register accesses. |
| `FROND_RX1950_UART_TRACE`, `FROND_RX1950_USB_TRACE`, `FROND_RX1950_RNDIS_TRACE` | Enable rx1950 UART, USB or RNDIS diagnostics. |
| `FROND_IPAQ210_UART`, `FROND_IPAQ210_BT_LOG`, `FROND_IPAQ210_CF_TRACE` | Enable iPAQ 210 UART output, Bluetooth tracing or CompactFlash tracing. |
| `FROND_AIRSYNC_TRACE` | Append Windows Mobile AirSync diagnostics to this file. |
| `APPDATA`, `XDG_DATA_HOME` | Sync Manager looks under `APPDATA/Frond/sync` on Windows or `XDG_DATA_HOME/frond/sync` on Linux. |
| `FROND_IDLE_SKIP` | `0` turns off the Fast engine's skip of the PalmOS 5 kernel idle wait loop (Zire 72 and T\|X), for measuring. |
| `FROND_ZODIAC_GPU` | Zodiac in Fast: `on` (or `1`) draws the graphics engine's fills on the host GPU, `diff` draws them on both and checks each GPU fill against the CPU's, reporting mismatches to stderr. Off by default. |
| `FROND_ZODIAC_GPU_DEVICE` | The EGL device's DRM node to draw on, e.g. `/dev/dri/renderD128`, or `surfaceless` for Mesa's surfaceless platform. Default: the first hardware device. |
| `FROND_ZODIAC_GPU_QUIET` | Leave out the GPU's fill and transfer counts when it stops. |
| `FROND_ZODIAC_GPU_CHECK` | Check for a GL error after every fill and patch, as well as after each batch. |
| `FROND_ZODIAC_GPU_MIN_PIXELS` | Fills under this many pixels stay on the CPU when the GPU hasn't drawn their bytes. Default 0, every fill the GPU can take. |
| `FROND_TWGFX_HLE` | Tapwave Zodiac 2 (v1.1 ROM) in Fast: `1` runs the TwGfx blits, fills and surface calls as host code, charging the cycles the ROM's own code takes, `0` turns it off, `count` counts the calls and runs them all as guest code, `check` (Exact) runs the host code beside every call and compares the results. On by default. |
| `FROND_TWGFX_HLE_STATS` | Set to `1` to print the TwGfx calls taken and declined per entry at exit. |
| `FROND_TWGFX_CHECK_OUT` | With `FROND_TWGFX_HLE=check`, write the summary and a sample line per call to this file instead of stderr. |
| `FROND_ZODIAC_GPU_READ_RGBA` | Read GPU pages back as RGBA integers, the GLES path every driver has. |
| `FROND_GLES_HLE` | Dell Axim X51v: `1` runs Dell's OpenGL ES calls on the host GPU, `trace` counts the calls by export and passes them on to the guest driver, `0` turns it off. Overrides the machine's Host GPU 3D setting. Fast only, on by default; when set, a summary prints at exit. |
| `FROND_GLES_HLE_ANY_CORE` | Set to `1` to let the system pick the core for the GLES HLE's drawing thread. On ARM64 it otherwise stays off the slowest cores when there are three or more faster ones. |
| `FROND_GLES_HLE_DEBUG` | Set to `1` to print every GLES HLE call with its arguments. |
| `FROND_PACE_FAULT_DIAGNOSTICS` | Log guest permission faults seen from PACE. |
| `FROND_TG50_ORIGINAL_PACE_DIAGNOSTIC` | TG50 PACE entry diagnostics. |
| `FROND_TG50_AUDIO_TRACE` | Trace the TG50 audio codec to stderr. |
| `FROND_MS_TRACE` | File to write a Memory Stick register trace to. |
| `FROND_MS_SUMMARY` | With `FROND_MS_TRACE`, write failures only. |
| `FROND_SAVE_TIMING` | Print a line to stderr for each background save with its timings. |
| `FROND_SAVE_REFERENCE` | For tests: before each socket save, also do the whole save on the emulation thread to this file, at the same instant, to compare the background save with. |
| `FROND_SAVE_TEST_WRITES` | For tests: during each background write, write a numbered mark to the last NAND page and SD sector, standing in for the guest. |
| `FROND_TWGLUE_LOG` | Zodiac: file to write a log of a Tapwave game's TwGlue and r9 module calls to. See below. |
| `FROND_PALM_CONDUIT_HOST` | Path of `PalmConduitHost.exe`, the helper Sync Manager runs for Palm conduits. The desktop app sets it when it finds the helper. |
| `FROND_SDL_THREAD_ABORT` | Set to stop the process, instead of reporting once, when an SDL game controller call comes from outside the SDL thread. The tests set it. |
| `FROND_VFS_TRACE` | Trace guest file calls for Memory Stick file access to stderr. |
| `FROND_TRACE_WAKE` | Log `native: host wake` to stderr each time the core wakes an idle UI task for a host call (T|X and Zire 72). |
| `FROND_WIFI_TRACE` | Trace the virtual Wi-Fi card. |
| `FROND_WEBCAMS` | Desktop app: a colon separated list of video devices that replaces the search of /dev/video*, for tests. |
| `SDL_VIDEODRIVER`, `SDL_AUDIODRIVER` | Standard SDL; `dummy` for headless. |

### TwGlue call log

`FROND_TWGLUE_LOG=FILE` writes a text log of what a Tapwave Native Application calls on the Zodiac, from the desktop app or `out/frond`. The log starts when the ROM first calls the game's ARM entry, the TNA header (`ANWT` at +28), with r0 = 0 and the TwGlue table in r1 (the `entry` line); the second call, PilotMain, gives the `entry2` line and Call68KFunc in r2. Only calls made from game code (lr outside the ROM) are logged. Each call to a table entry gives a `call` line with the guest time in ms, the slot index and name, r0 to r3, the first four stack words, lr and any text the values point at. When the function returns, a `ret` line gives r0. Calls through the r9 module tables are logged the same way as `call DAL 146`, `Boot 518` or `UI n`, by module and index only, since the names aren't known. Calls the game makes to Call68KFunc are logged as slot 1000. A call is logged once, when the game jumps into the function; coming back to its first instruction while the call is still open (a branch to itself, or a restart after an interrupt or abort) adds nothing. Only call data is written, nothing from the game.

A few slots get more fields. Values are signed decimal words unless said:

| Slot | On the `call` line | On the `ret` line |
| --- | --- | --- |
| 214 VFSDirEntryEnumerate | `iter=` the iterator at r1 before the call | `iter=BEFORE->AFTER`, then from the FileInfoType at r2 `attr=` and `name="..."`, with `(info unchanged)` when both are as they were before the call |
| 241 VFSVolumeEnumerate | `iter=` the iterator at r1 before the call | `iter=BEFORE->AFTER` and `vol=BEFORE->AFTER`, the UInt16 at r0 |
| 333 TwInputSetFormat | `features=[...]`, the r2 bytes at r1 as words | |
| 336 TwInputPoll | | `n=` the queue's poll count and `buf=[...]`, the r2 bytes at r1 as words. Logged for the first 8 polls of each queue, then only when a word changes that isn't a 294 or 295 (time, sequence) one going by the queue's format, up to 2000 more |
| 386 TwGfxBlendBlt, 387 TwGfxMaskBlendBlt | `point=[x y]` at r1 and `rect=[...]` the 16 bytes at r3 | |
| 472 TwGetDBDataDirectory | | `r1.u16=` the UInt16 at r1 and `r2.buf="..."`, the string at r2 up to its NUL, reading at most r3 bytes and never more than 256, with `hex=` added when it isn't printable |

Arrays are cut at 64 words. A pointer that can't be read gives `?`.

While it is on the machine runs one instruction at a time on the interpreter, Fast included, so it is much slower than normal. With it off nothing changes. Start it before the game launches, as a state saved after the entry call has no entry to read the table from. The slot names are from Ecliptic's `twglue_names.txt` (MIT). Only unconditional `ldr pc,[rN,#+imm]` r9 module calls are caught. Each launch starts over: open calls, input formats and poll counts are dropped. The log keeps its table across a guest reset or relaunch, and a relaunch of the same game at the same table gets no new entry line (no reset hook yet).

### Nokia Communicator tests

| Variable | Meaning |
| --- | --- |
| `NOKIA_E3G_SESSIONS` | Private folder with configured 9000 and 9000i `.frond` files for the smoke recipes. |
| `FROND_TEST_COMMUNICATOR_9000_DIR` | Private stock PDA flash and three-piece archives for the desktop import test. |

### Build

| Variable | Meaning |
| --- | --- |
| `FROND_FAST` | `0` leaves the Fast engine (Dynarmic) out. Default on for x86-64 and arm64. |
| `BUILD_JOBS` | Parallel jobs for the desktop and Dynarmic builds. Default 4. |
| `OBJ_ROOT` | Where the core's objects, Dynarmic, the desktop build and the test binaries go. Default `build/out`; it and `out/` can each be a link to a faster disk. `make clean` empties both and leaves the rest of `build/`. |
| `ARM64_JOBS` | Jobs for the arm64 Docker build. |
| `APPIMAGE_JOBS` | Jobs for the AppImage Docker builds. |
| `DESKTOP_DEV_PATHS` | `ON` lets desktop builds find helpers in the checkout. Packaging can set it to `OFF`. |
| `DYNARMIC_CMAKE_ARGS` | Extra CMake arguments for building Dynarmic. |
| `WINDOWS_SHIM_CXX`, `WINDOWS_SHIM_OUT` | Compiler and output directory for `make installer-shims`. |
| `WINDOWS_SHIM_WINDRES` | The resource compiler for `make installer-shims`. Default the compiler's target name plus `-windres`. |
| `FROND_SHIMS` | Folder the packaging scripts take the installer helpers from. Default `out/installer-shims`. |
| `FROND_DYNARMIC_SRC`, `FROND_DYNARMIC_LIBS` | Where the core's makefile finds the Dynarmic source and libraries. `make` sets them from `DYNARMIC_SRC`. |
| `DYNARMIC_SRC` | The Dynarmic source. Default `vendor/dynarmic`. |
| `PKG_ROOT` | Where the arm64 and AppImage Docker builds work. Default `build`. |
| `UARM_BIN`, `CLOUDPILOT_BIN` | Where the ARM and 68k runners are linked before they're copied to `out/`. Set by `make`, with a separate place for package builds. |
| `PALM_SDK` | Palm OS SDK for `make frondbench`. |
| `CEGCC` | The cegcc compiler for `make frondbench-ce`, and its headers for the MIPS and SH-3 builds. Default `/opt/mingw32ce`. |
| `FRONDBENCH_LINUX_GCC` | The ARM compiler for `make frondbench-linux`. Default `arm-linux-gnueabi-gcc`. |
| `SLIRP_RESOLV_CONF` | `resolv.conf` the Android build gives libslirp. |

## Tools

In `tools/` unless the name has a folder. Most take `--help`.

| Tool | What it does |
| --- | --- |
| `frond-plp.py` | Run Linux plptools against Frond’s Terminal (PTY) serial endpoint. Build the modem-line shim with `make frond-plp`. |
| `copy-core.py DEST` | Copies `core/` (without build output) to another folder for builds that need their own objects. Running it again only updates what changed. |
| `generate-device-data.py` | Writes the device profile data for Python and Android. `--check` fails if it's stale. |
| `zodiac-rom.py` | Makes the Zodiac ROM from Tapwave's Zodiac 1.1 update zip or the PRC inside it, with the same checks as the app's import. |
| `create-zaurus-nand.py` | Builds raw NAND with spare bytes from an extracted Sharp card updater. Defaults to SL-C3100 1.02. Use `--model SL-B500` for Japanese 1.50 or `--model SL-5600` for English 1.32. Poodle updater images omit the maintenance loader and start with erased home storage. |
| `make-zaurus-lcfonts.py` | Generates the look-alike Zaurus LC Fonts in `storage/ZaurusLcFontsData.inc`: seven 1-bit QPFs with the JIS X 0208 set, from M+ BITMAP FONTS (10 px), Shinonome (12 px) and Noto Sans CJK JP (16 to 36 px). Needs xfonts-mplus, xfonts-shinonome, fonts-noto-cjk and Pillow. `--qpf-dir DIR` also writes the files. |
| `cjk-glyphs.py` | Generates the Chinese and Japanese character bitmaps for `CjkGlyphs.h`: the Zaurus keyboard's legends from Noto Sans CJK JP, the Psion 618c's icon names from Noto Sans CJK TC. |
| `device-profiles.cpp`, `device-profiles.json` | Dumps and holds the device profiles. |
| `package-deb.py`, `package_policy.py` | Build a Debian package from a fixed file list, and check one. |
| `packaging/library_list.py` | Writes `libraries.tsv`, the version and origin of every library in a package. The packaging scripts run it. |
| `packaging/library-sources.py PACKAGE...` | Makes `out/Frond-VERSION-library-sources.tar`, the source of the libraries in those packages whose licences ask for it. `packaging/library-sources.tsv` says which do. Needs python3-yaml, zstd, 7z, unsquashfs and dpkg-deb. |
| `installer_shims.py` | Finds the installer helpers for the packages, and stops if any are missing. |
| `guest-channel/` | For test programs on the HP 360LX and the Intel XScale machines, with Frond started with `--guest-channel`. `frond_channel.h` sends markers, log lines, results and code ranges to Frond. Without the option, and on a real machine, the calls do nothing. `frond_sh3.asm` has its calls for Microsoft's SH-3 tools. `FrondJobs.exe` starts programs on the 360LX for Frond's `job-launch`, from `FrondJobs.c` (`make ce-jobs`). `send.py` sends socket commands from a terminal and compares runs from a checkpoint. |
| `frondbench/` | FrondBench, a Palm benchmark app (`make frondbench`). Its detailed run writes the format in `frondbench-ce/bench.h`. |
| `frondbench-ce/` | FrondBench for Windows CE on ARM, MIPS and SH-3 (`make frondbench-ce frondbench-ce-mips frondbench-ce-sh3`). The results format is in `bench.h`. |
| `frondbench-linux/` | FrondBench for the ARM Zaurus models (`make frondbench-linux`), a static program with its own system calls and an `.ipk` of it. Its results are in the same format. |
| `frondbench-ce/compare.py FIRST SECOND` | Lists two FrondBench results files test by test, the biggest differences first. Also takes a folder of Palm Memos as text, or MemoDB.pdb. |
| `prepare-e3-wifi.py INSTALLER OUTPUT` | Makes the numbered Tungsten E3 Wi-Fi driver PRCs from Palm's Wi-Fi Installer 1.2 (its SHA-256 is checked) into a new private folder, see `using-frond.md`. |
| `build-wince-autorun.py OUTPUT` | Rebuilds the Windows CE ARMv4T autorun helper with LLVM 19 (`clang-19`): a `.exe` writes the image itself, any other name writes the C++ header `WinCeAutorunData.h`. |
| `build-bluetooth-provider.py`, `build-bluetooth-opp-peer.py` | Build the BlueZ H4 provider (`btvirt`, also installed by `make deb` as `/usr/lib/frond/btvirt`) and the virtual peer (OPP and SPP test peer, and the Bluetooth phone, installed as `/usr/lib/frond/bluetooth-phone`). |
| `bluetooth-opp-peer.c`, `bluetooth-dun.cpp`, `bluetooth-hotsync.cpp`, `bluetooth-rfcomm-stream.h`, `bluez-bdaddr.patch`, `bluez-bthost-config.patch`, `bluez-bthost-stream.patch` | Sources and patches for those. |
| `palm-pppd.sh DEVICE` | Runs slirp (or pppd with `--pppd`) on a 68k Palm's serial PTY or `tcp:PORT`, see 68k Palm serial and PPP. `slirp-select-fix.c` is the shim it preloads. |
| `frond-legacy-ppp.cpp` | Legacy ActiveSync PPP helper for the h4350. Build with `make out/frond-legacy-ppp` and run through `palm-pppd.sh` with `--rapi-port`. See [ActiveSync](using-frond.md#activesync). |
| `ipaq-h4350-import.py`, `wince_rom_compression.py` | Inspect HP ROM 1.10.03 ENG and build a staged DiskOnChip image. The compression module decodes the WinCE XIP sections for the firmware checks. See [HP iPAQ h4350](using-frond.md#hp-ipaq-h4350). |
| `ipaq-h4350-doc.cpp` | Writes the staged DiskOnChip image from the OS and optional IPL and bootloader bytes sent by the importer. |
| `link-pty.py ENDPOINT` | Puts a PTY in front of a TCP endpoint (`PORT`, `HOST:PORT` or `listen:PORT`) for programs that only open serial devices. `--link PATH`, `--seconds N`. |
| `link-irda.py FIRST SECOND` | Joins two infrared endpoints. `--seconds N`. |
| `link-bluetooth.py serve\|join A B` | Carries Bluetooth controller connections over TCP. `--seconds N`. |

### Microsoft Device Emulator

#### Cellular radio

Start a Windows Mobile 6 through 6.5 phone image with `--mde-cellular local` to attach
the virtual SIM and packet network on COM1. To call or text another machine, give each
one `--mde-cellular PORT:PEER` with two free loopback UDP ports, in reverse order on the
other one. The machine with the lower local port has +12025550101 and the other has
+12025550102. A Treo 650 joins with `FROND_TREO_GSM_LINK`, see Treo 650 phone.
Pass `--messaging-folder DIR --messaging-machine ID` to share the Treo's Messaging
Centre store. The SDK images lack a cellular MMS client, and the Windows Mobile 6.5.3
SDK images and Pocket PC 2003 SE lack the radio driver. The Windows Mobile 5 phone images
run fakeril.dll, which never opens COM1.

Reopening a session restores the radio and disconnects any call or packet data
connection. `--mde-cellular off` removes the radio.

#### Infrared on Windows Mobile 6.1

Windows Mobile 6.1 Professional needs this guest registry change before File Explorer can
beam. Apply it in each guest, then soft reset.

```ini
[HKEY_LOCAL_MACHINE\Drivers\BuiltIn\IRDA2410]
"Dll"="serial_smdk2410.dll"
"MemBase"=dword:50008000
"MemLen"=dword:0000002c
"Irq"=dword:0000000f
"InterruptBitsShift"=dword:00000006
"DeviceArrayIndex"=dword:00000001
"ISTTimeouts"=dword:00000200
"Index"=dword:00000007
"Port"="COM7:"

[HKEY_LOCAL_MACHINE\Comm\Irsir1\Parms]
"Port"=dword:00000007
"IntIR"=dword:00000001
```

Give each machine `--mde-infrared tcp:PORT` with a different port and join them with
`tools/link-irda.py`. On the receiving guest, turn on Settings → Connections → Beam →
Receive all incoming beams, then beam a file from File Explorer on the other.

#### ActiveSync

Create a profile called Default with `out/frond-sync --folder SYNC create Default` and
start with `--sync-folder SYNC` and `--mde-sync dma` for the cradle or `--mde-sync serial`
for COM1. With serial, pick the 115200 Default connection in the guest's ActiveSync
settings. `out/frond-sync --folder SYNC files Default` prints the folder for file copies.

On Linux and macOS, add `--sync-profile Default --rapi-listen unix:PATH` to expose RAPI
to local programs. The socket has mode 0600. Use a directory where other users cannot replace
your socket, such as your own directory or `/tmp`. Frond replaces a stale socket
at that path.
You can also use `--rapi-listen tcp:PORT`, which listens on 127.0.0.1. Any local
process that can connect to the TCP port can issue guest calls.

Send one UTF-8 JSON object per line. Each request has an `id`, an `op` and a
guest `path`. Start the line with `{`. Frond returns one JSON object per line with
the same `id`. A malformed request closes the client connection.
Guest paths use Windows backslashes, escaped as required by JSON.

| Operation | Other fields and result |
| --- | --- |
| `put` | `data` contains standard padded base64. Creates or replaces the file. The new copy is written as `.frond` beside the old file and then takes its place, so there has to be room for both (code 112 if not) and an error keeps the old file. A stopped write can leave the `.frond` or `.frond-old` copy, which the error names. A replaced file stays hidden and a read-only one is refused with code 5. A file in ROM is covered by the new one until you remove it, if the handheld allows it (Pocket PC 2003 does, Windows Mobile 5 answers code 5). |
| `get` | The reply has the file as base64 in `data`. |
| `exec` | Optional `args` is a Windows command line string. `launched:true` confirms the process started. |
| `remove` | Deletes a file. |
| `rename` | `destination` is the new guest path. |
| `mkdir` | Creates a directory. |

For example, to write the two bytes `hi`:

```json
{"id":1,"op":"put","path":"\\rapi-test.txt","data":"aGk="}
{"id":1,"ok":true}
```

File payloads can be up to 16 MiB. Errors have `ok:false`, a `message` and a
`kind` of `protocol`, `disconnected`, `busy` or `guest`. Guest errors also have
a Win32 `code`, such as 2 for a missing file. A line too long to read gets a
protocol error with a null `id` and the client connection closes.

Open ActiveSync in Windows Mobile if the guest has not started it. Calls return
`busy` during the sync once RAPI opens.
Frond keeps the RAPI connection open after the sync until the guest or cradle
disconnects. Requests during a disconnect return `disconnected`. To sync again,
reconnect the cradle with the running bar or the `activesync-start` control
command. Reconnect after a failed sync to restore RAPI access.

## Make targets

`make` builds `out/frond` and the desktop app.

| Target | What it does |
| --- | --- |
| `all` | Core and desktop app. |
| `prepare` | Does nothing, kept so older command lines work. |
| `out/frond` | The core only. |
| `out/frond-68k` | The 68k Palm runner. |
| `ipaq-h4350-doc` | The h4350 DiskOnChip writer in `build/out/`, used by `tools/ipaq-h4350-import.py`. |
| `out/frond-legacy-ppp` | The h4350 legacy ActiveSync PPP helper. |
| `desktop` | The Qt app, `out/frond-desktop`, and `out/installer-shims` when the MinGW-w64 compilers are installed. |
| `deb`, `deb-arm64` | Debian packages. The arm64 one is built in Docker. |
| `appimage`, `appimage-arm64` | AppImages for x86-64 and arm64, built in Docker on Debian 12. They carry mtools in `usr/lib/frond` for SD file exchange. |
| `installer-shims` | Build the Windows CE installer helpers with MinGW. |
| `clean` | Remove build output. |
| `device-profiles` | Build the device profile dump. |
| `generate-device-data`, `check-device-data` | Write, or check, the generated profile data. |
| `frondbench` | Build FrondBench with m68k-palmos-gcc and arm-palmos-gcc. |
| `frondbench-ce` | Build FrondBench for Windows CE with arm-mingw32ce-gcc. |
| `frondbench-linux` | Build FrondBench for the Zaurus and its `.ipk` with arm-linux-gnueabi-gcc. |
| `frondbench-ce-mips` | Build it for the BE-300 with mipsel-linux-gnu-gcc. |
| `frondbench-ce-sh3` | Build it for the HP 360LX with sh4-linux-gnu-gcc. |
| `bluetooth-opp-peer` | Build the virtual peer for OPP tests, the Bluetooth phone, HotSync and GPS replay. |

## Palm Portable Keyboard

`serial-mode keyboard` (or `--serial keyboard`) on frond-68k puts the Palm Portable Keyboard on the cradle serial port of a device with `serial_keyboard` (the PalmPilot Personal and Professional, the 2 MB Upgrade machines and the Palm III, IIIx, IIIe, IIIxe and IIIc); other devices answer `unsupported`. The model (`core/src/common/serial/PortableKeyboard.h`) follows Think Outside's Hardware and Electronics Reference 1.1: 9600 8N1, HotSync line pulses on power up or a key in low power (3, 1 s apart, then asleep), ID `FA FD` plus the held keys on an RTS rising edge, make code `Y<<3|X`, break `|0x80` sent twice for the last key, 6 buffered key downs, low power with RTS low or 10 minutes idle. The keyboard sees RTS through the line driver, so opening the port with RTS on can generate a rising edge. On Palm OS 2.0 the driver also pulses PM1 as GPIO, then returns the pin to the UART to get the ID after flushing the receive buffer. `serial-state` is `keyboard ready|low-power|pulsing|asleep|idle`. The window's keys go to it by physical US position (`PortableKeyboardKeys.h`). Control: `keyboard-state` is `attached` while it is plugged in, `keyboard-key HEX d|u` presses or lets go of a matrix code (`busy` when the 6-key buffer is full). Console: `keyboard-down NAME` and `keyboard-up NAME` take SDL scancode names, `keyboard-type TEXT` types US characters 10 keys a second (`\n` is Enter), `keyboard-state` prints the phase.


### Newton standalone options

| Option | What it does |
|---|---|
| `--newton-save PATH` | Save the machine as a `.frond` file or into an existing session folder. |
| `--newton-reset soft\|hard` | Reboot the guest or erase its store and return to setup. |
| `--newton-backup-battery N` | Set the original board's backup battery level from 0 to 100. |
| `--newton-card KIND[:PATH]` | Insert SRAM, flash, eMate-compatible 5 V flash, a simulated modem or Voyager Ethernet. A saved ejected card is kept. |
| `--newton-card-slot N` | Choose the PC Card slot, starting at 1. |
| `--newton-card-export PATH` | Export the card's storage to a raw file. |
| `--newton-card-protected` | Write-protect the card. |
| `--newton-card-eject`, `--newton-card-reinsert` | Remove or put back a card in the saved session. |
| `--newton-dock-action ACTION` | Start install, applications, remove, backup, restore, notes, names, dates or sync over serial Dock. |
| `--newton-dock-file PATH`, `--newton-dock-package NAME` | Give the Dock action its file or the installed 2.x package to remove. |

The launcher sends `newton-dock-install`, `newton-dock-applications`, `newton-dock-remove`, `newton-dock-backup`, `newton-dock-restore`, `newton-dock-notes`, `newton-dock-names`, `newton-dock-dates` and `newton-dock-sync`.
For PC Card controls, slot numbers start at 1. The model and slot determine which card types the live controls insert.

| Command and arguments | What it does |
|---|---|
| `newton-card-state [SLOT]` | List the card state for a slot, or for all slots. Each line gives the slot, media, position and write protection. |
| `newton-card-insert SLOT MEDIA MODE [PATH]` | Insert a raw `sram`, `flash` or `flash5v` image, or insert `modem` or `ethernet` without an image. |
| `newton-card-create SLOT MEDIA MODE BYTES` | Insert blank storage of a supported size for that media. |
| `newton-card-export SLOT PATH` | Save the card's current raw bytes, even if ejected. |
| `newton-card-eject [SLOT]`, `newton-card-reinsert [SLOT]` | Change the socket state, retaining the card in the session. Without a slot, these commands use the standalone card selection. |
| `newton-card-protect SLOT MODE` | Set an ejected storage card to `locked` or `unlocked`. |

For insert and create, prefix `locked` or `unlocked` with `replace-` to replace an ejected storage image after confirming. File paths are absolute.

### Host notifications

`HostNotifications.h` gates vibration by device, user preference and foreground state. Guests drive their own alarms through sound, LEDs and vibration. The Messaging Centre shows one cue for a batch of messages from other machines while the conversation is open. It keeps only the newest incoming row ID in memory. The public Android print notice says “Print ready”.
