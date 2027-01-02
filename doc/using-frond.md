# Using Frond

How to run machines in Frond on Linux and Android. This guide covers both and says where they differ. The 68k Palms (see [Devices](#devices)) have their own notes under Settings, Buttons and Connections. Install steps are in the [README](../README.md#install), and the firmware each device takes is in [Firmware files](#firmware-files). For command line options, console commands and the control socket see [developer-reference.md](developer-reference.md).

## Apple Newton and compatible machines

Choose a [stock ROM](#firmware-files) for your model in **Add machine**. Tap the calibration targets in order. On the eMate you can also type on the drawn keyboard.

To run the J1 Armistice debug image or eMate K Diags 1.4.3, turn on **Allow unsupported ROMs** in Settings before adding the image. Choose Apple Newton J1 Armistice for the debug image or Apple eMate 300 for K Diags.

On a Newton with serial Dock available, choose **Install…** or **List installed packages** under **Applications**, then open **Connection** or **Dock** on the Newton and connect over serial. Open installed packages in the Newton's **Extras**. Remove them using **Preferences** → **Memory** on Newton OS 1.x or from **Extras** on Newton OS 2.x.

In **Storage**, open **Files…** to export Notes as text, Names as vCards or Dates as a calendar. **Back up…** and **Restore…** use the same serial connection. **Sync Manager** syncs Contacts, Calendar, Tasks and Memos.

Under **Storage**, open **PC Card** to create a blank card, import a raw image or insert a modem on supported models. Format a blank card in Newton OS. Frond keeps each card's bytes and inserted or ejected state with the session. Export image saves a separate raw copy. Eject a storage card before changing its write protection or replacing it.

On the MessagePad 2000, insert the Ethernet card in **PC Card 1**. Install Apple System Update 717260, Newton Internet Enabler 2.0 and a compatible NE2K driver in the Newton to use it. Newton Dock over TCP also requires a guest Dock extension. The second socket and the MessagePad 2100 Ethernet choice stay greyed out.

On the original MessagePad and MessagePad 100, choose **LocalTalk over UDP** under **Serial port** in machine settings or while the Newton runs. Frond then joins the local network's LToUDP group. The stock Connection app can find a peer and open directed AppleTalk traffic. Select **Off** before using Frond's serial Dock. Full Dock sessions over LocalTalk remain unverified.

On a stock eMate 300, choose **Printer** under infrared connections and print to an IrLPT printer from Newton OS. Frond receives jobs at 9600 baud. Save or print the job from Frond. Use **Open lid** or **Close lid** in the display controls to wake or sleep the eMate.

K Diags supports reset. Newton Dock and Sync are unavailable while it runs.

Newton machines use Exact. The NotePhone telephone, Marco radio, MessagePad 130 external keyboard and TV remote, eMate charging, and MessagePad 2000 and 2100 sleep and wake are still pending.

## Devices

| Device | OS | Screen | Card | [Sound](#settings) | [IR](#infrared) | [Bluetooth](#bluetooth) | [Net](#network) | [Host link](#serial-port) |
|---|---|---|---|---|---|---|---|---|
| **Palm OS 5, ARM** | | | | | | | | |
| Palm T\|X | 5.4 | 320×480 colour | SD | yes | yes | yes | virtual Wi-Fi | USB, serial |
| Palm Treo 600 | 5.2.1 | 160×160 colour | SD | yes | yes | | | USB |
| Palm Treo 650 | 5.4 | 320×320 colour | SD | yes | yes | yes | GSM GPRS or Sprint 1x | USB, serial |
| Palm Treo 680 | 5.4 | 320×320 colour | SD | yes | yes | yes | | USB, serial |
| Palm Treo 700p and 755p, Centro | 5.4 | 320×320 colour | SD | yes | yes | yes | | USB, serial |
| Palm Tungsten T | 5.0 | 320×320 colour | SD | yes | yes | yes | | USB, serial |
| Palm Tungsten T2 | 5.2.1 | 320×320 colour | SD | yes | yes | yes | | USB, serial |
| Palm Tungsten E | 5.2.1 | 320×320 colour | SD | yes | yes | | | USB |
| Palm Zire 21 | 5.2.1 | 160×160 grey | | buzzer tones | yes | | | USB |
| Palm Zire 71 | 5.2.1 | 320×320 colour | SD | yes | yes | | | USB, serial |
| [Sony CLIÉ TJ25](#sony-clié-tj25-tj27-tj35-and-tj37) | 5.2 | 320×320 colour | Memory Stick | tones and alarms | yes | | | USB, IR |
| [Sony CLIÉ TJ27](#sony-clié-tj25-tj27-tj35-and-tj37) | 5.2 | 320×320 colour | Memory Stick | tones and alarms | yes | | | USB, IR |
| [Sony CLIÉ TJ35](#sony-clié-tj25-tj27-tj35-and-tj37) | 5.2 | 320×320 colour | Memory Stick | yes | yes | | | USB, IR |
| [Sony CLIÉ TJ37](#sony-clié-tj25-tj27-tj35-and-tj37) | 5.2 | 320×320 colour | Memory Stick | yes | yes | | virtual Wi-Fi | USB, IR |
| Palm Tungsten C | 5.2.1 | 320×320 colour | SD | yes | yes | | virtual Wi-Fi | USB, serial |
| Palm Tungsten T3 | 5.2.1 | 320×480 colour | SD | yes | yes | yes | | USB, serial |
| Palm Tungsten T5 | 5.4 | 320×480 colour | SD | yes | yes | yes | | USB, serial |
| Palm LifeDrive | 5.4 | 320×480 colour | SD, 4 GB drive inside | yes | yes | yes | virtual Wi-Fi | USB, serial |
| Tungsten E2 | 5.4 | 320×320 colour | SD | yes | yes | yes | Wi-Fi card | USB, serial |
| Tungsten E3 | 5.4 | 320×480 colour | SD | yes | yes | | | USB, serial |
| Zire 31 | 5.2 | 160×160 colour | SD | yes | yes | | | USB |
| Palm Z22 | 5.4 | 160×160 colour | | speaker tones | yes | | | USB, IR |
| Zire 72 | 5.2 | 320×320 colour | SD | yes | yes | yes | Wi-Fi card | USB |
| Sony CLIÉ TG50 | 5.0 | 320×320 colour | Memory Stick | yes | yes | yes | | USB, serial |
| [Sony CLIÉ NX60](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90) | 5.0 | 320×480 colour | Memory Stick | yes | yes | | | USB, serial |
| [Sony CLIÉ NX70V](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90) | 5.0 | 320×480 colour | Memory Stick | yes | yes | | | USB, serial |
| [Sony CLIÉ NX73V](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90) | 5.0 | 320×480 colour | Memory Stick, CompactFlash | yes | yes | | CF Wi-Fi | USB, serial |
| [Sony CLIÉ NX80V](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90) | 5.0 | 320×480 colour | Memory Stick, CompactFlash | yes | yes | | CF Wi-Fi | USB, serial |
| [Sony CLIÉ NZ90](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90) | 5.0 | 320×480 colour | Memory Stick | yes | yes | | | USB, serial |
| [Sony CLIÉ UX50](#sony-clié-ux50-ux40-th55-and-vz90) | 5.2 | 480×320 colour | Memory Stick, Internal Media | yes | yes | yes | virtual Wi-Fi | USB, serial |
| [Sony CLIÉ UX40](#sony-clié-ux50-ux40-th55-and-vz90) | 5.2 | 480×320 colour | Memory Stick, Internal Media | yes | yes | yes | | USB, serial |
| [Sony CLIÉ TH55](#sony-clié-ux50-ux40-th55-and-vz90) | 5.2.1 | 320×480 colour | Memory Stick | yes | yes | on TH55E | virtual Wi-Fi | USB, serial |
| [Sony CLIÉ VZ90](#sony-clié-ux50-ux40-th55-and-vz90) | 5.2.1 | 480×320 colour | Memory Stick, CompactFlash, Internal Media | yes | yes | | virtual Wi-Fi | USB |
| Tapwave Zodiac 1 and 2 | 5.2 | 480×320 colour | two SD | yes | yes | yes | | USB, serial |
| **Palm OS 1 to 4, 68k** | | | | | | | | |
| Pilot 1000 and 5000 | 1.0 | 160×160 grey | | piezo | | | | serial |
| PalmPilot Personal | 2.0 | 160×160 grey | | piezo | | | | serial |
| PalmPilot Professional | 2.0 | 160×160 grey | | piezo | | | PPP | serial |
| Pilot and PalmPilot with Palm 2 MB Upgrade | 3.0 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm III | 3.0, 3.3 or 4.1 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm IIIx | 3.1, 3.5 or 4.1 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm IIIe | 3.1 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm IIIxe | 3.5 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm V | 3.1, 3.3 or 4.1 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm Vx | 3.3 or 4.1 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm IIIc | 4.1 | 160×160 colour | | piezo | yes | | PPP | serial |
| Palm m100, m105 | 3.5 | 160×160 grey | | piezo | yes | | PPP | serial |
| Palm m125 | 4.0 | 160×160 grey | SD or MMC | piezo | yes | | PPP | serial |
| Palm m130 | 4.0 | 160×160 colour | SD or MMC | piezo | yes | | PPP | serial |
| Palm m500 | 4.1 | 160×160 grey | SD or MMC | piezo | yes | | PPP | serial |
| IBM WorkPad c500 | 4.0 | 160×160 grey | SD or MMC | piezo | yes | | PPP | serial |
| Palm m505, m515 | 4.1 | 160×160 colour | SD or MMC | piezo | yes | | PPP | serial |
| Palm m520 | 4.1 | 320×320 colour | SD or MMC | piezo | yes | | PPP | serial |
| Sony CLIÉ T415 | 4.1 | 320×320 grey | Memory Stick | yes | yes | | PPP | USB, serial |
| [Handspring Visor and Visor Deluxe](#handspring-visor-and-treo) | 3.1H | 160×160 grey | Springboard | piezo | yes | | PPP, Springboard | USB, serial |
| Handspring Visor Solo | 3.1H2 | 160×160 grey | Springboard | piezo | yes | | PPP, Springboard | serial |
| Handspring Visor Platinum, Edge, Neo and Pro | 3.5.2H | 160×160 grey | Springboard | piezo | yes | | PPP, Springboard | USB, serial |
| Handspring Visor Prism | 3.5.2H | 160×160 colour | Springboard | piezo | yes | | PPP, Springboard | USB, serial |
| Handspring Treo 90 | 4.1H | 160×160 colour | SD or MMC | piezo | yes | | PPP | USB, serial |
| Handspring Treo 180 and 180g | 3.5.2H | 160×160 grey | | piezo | yes | | PPP | USB, serial |
| Handspring Treo 270 | 3.5.2H | 160×160 colour | | piezo | yes | | GSM GPRS, PPP | USB, serial |
| Handspring Treo 300 | 3.5.2H | 160×160 colour | | piezo | yes | | CDMA 1xRTT, PPP | USB, serial |
| **Other** | | | | | | | | |
| AlphaSmart Dana | 4.1 | 560×160 grey | two SD or MMC | yes | yes | | USB Wi-Fi adapter, IR phone | |
| AlphaSmart Dana Wireless | 4.1 | 560×160 grey | two SD or MMC | yes | yes | | built in, IR phone | |
| **Windows Mobile, ARM** | | | | | | | | |
| [Dell Axim X51v](#dell-axim-x51v) | Windows Mobile 5 | 480×640 colour | SD and CompactFlash | yes | yes | yes | virtual Wi-Fi | ActiveSync via USB |
| HP iPAQ h4350 | Windows Mobile 2003 | 240×320 colour | SD | yes | yes | yes | virtual Wi-Fi | ActiveSync via native USB or serial |
| HP iPAQ rx1950 | Windows Mobile 5 | 240×320 colour | SD | yes | yes | | virtual Wi-Fi | ActiveSync, USB and serial |
| [HP iPAQ rx5915](#hp-ipaq-rx5915) | Windows Mobile 5 | 320×240 colour | SD, 2 GB internal | yes | | yes | virtual Wi-Fi, GPS | ActiveSync over USB |
| [HP iPAQ 210](#hp-ipaq-210) | Windows Mobile 6 | 480×640 colour | SD, SDHC and CompactFlash | yes | | yes | virtual Wi-Fi, CF Ethernet | USB ActiveSync |
| [Microsoft Device Emulator](#microsoft-device-emulator) | Pocket PC 2003 SE, Windows Mobile 5 to 6.5.3 | colour, by SDK image | shared folder | yes | yes | | Ethernet, GSM on supported images | ActiveSync over DMA or COM1 |
| **Windows CE, MIPS** | | | | | | | | |
| Casio Cassiopeia BE-300 | Windows CE 3.0 | 240×320 colour | CompactFlash | yes | | | CF Ethernet or modem | |
| **Windows CE, ARM** | | | | | | | | |
| [HP Jornada 720 and 728](#hp-jornada) | Windows CE 3.0 | 640×240 colour | CompactFlash | yes | | | serial or PC Card modem, PC Card Ethernet | USB serial, serial |
| [HP Jornada 820](#hp-jornada) | Windows CE 2.11 | 640×480 colour | CompactFlash | yes | | | serial or PC Card modem, PC Card Ethernet | serial |
| **Windows CE, SH-3** | | | | | | | | |
| HP 360LX | Windows CE 2.0 | 640×240 grey | CompactFlash, PC Card | yes | yes | | serial or PC Card modem | PC Link transport |
| **Sony Ericsson, ARM** | | | | | | | | |
| Sony Ericsson P800 | Symbian UIQ | 208×320 colour | Memory Stick | app audio | yes | yes | GPRS on Frond's own network | PC Link sync, files, install and backup over cable |
| Sony Ericsson P900 | Symbian UIQ | 208×320 colour | Memory Stick | app audio | yes | yes | GPRS on Frond's own network | PC Link sync, files, install and backup over cable |
| Sony Ericsson P910i | Symbian UIQ | 208×320 colour | Memory Stick, Pro | app audio | yes | yes | GPRS on Frond's own network | PC Link sync, files, install and backup over cable |
| **Psion SIBO, V30** | | | | | | | | |
| Psion Series 3, Acorn Pocket Book | SIBO | 240×80 monochrome | two SSD slots | buzzer and dial tones | | | | 3-Link |
| Psion Series 3a, Acorn Pocket Book II | SIBO | 480×160 grey | two SSD slots | yes | | | | 3-Link |
| Psion Series 3c, Series 3mx | SIBO | 480×160 grey | two SSD slots | yes | yes | | | Remote Link |
| Psion Siena | SIBO | 240×160 grey | external SSD drive | buzzer | yes | | | Remote Link |
| Psion Workabout | SIBO | 240×100 grey | two SSD slots | buzzer | | | | LIF dock and expansion serial |
| Psion Workabout MX | SIBO | 240×100 grey | two SSD slots | buzzer | yes | | PPP | LIF dock and expansion serial |
| **Psion EPOC, ARM** | | | | | | | | |
| Psion Revo | EPOC R5 | 480×160 grey | | yes | yes | | IR phone or modem | PLP link |
| Psion Revo Plus (also sold as Diamond Mako) | EPOC R5 | 480×160 grey | | yes | yes | | IR phone or modem | PLP link |
| Psion Revo 618c | EPOC R5, Chinese | 480×160 grey | | yes | yes | | IR phone or modem | PLP link |
| Psion Series 5mx, Ericsson MC218, Series 5mx Pro | EPOC R5 | 640×240 grey | CompactFlash | yes | yes | | IR phone or modem | PLP link |
| Psion Series 5 | EPOC R3, prototype R1 | 640×240 grey | CompactFlash | yes | yes | | IR phone or serial modem | PLP link |
| Oregon Osaris | EPOC R4 | 320×200 grey | CompactFlash | yes | yes | | IR phone or serial modem | PLP link |
| Geofox One | EPOC R3 | 640×320 grey | PC Card | yes | yes | | IR phone, serial or PC Card modem | PLP link |
| Psion Series 7 | EPOC R5 | 640×480 colour | CompactFlash, PC Card | yes | yes | | PC Card modem | PLP link |
| Psion netBook | EPOC R5 | 640×480 colour | CompactFlash, PC Card | yes | yes | | PC Card Ethernet, WaveLAN or modem | PLP link |
| Psion netPad | EPOC R5 | 640×240 or 240×640 colour | MMC | yes | yes | | WaveLAN or GSM/GPRS (see below) | PLP link |
| **Newton OS, ARM** | | | | | | | | |
| Apple MessagePad and MessagePad 100 | 1.0 or 1.3 | 240×336 grey | SRAM and flash PC Card | yes | Sharp ASK | | PC Card modem | Newton Dock |
| Sharp ExpertPad PI-7000 and Siemens NotePhone | 1.x | 240×336 grey | | | | | | |
| Apple MessagePad 110 | 1.2 | 240×320 grey | SRAM PC Card | | | | | |
| Apple MessagePad 120 and Motorola Marco | 1.3 | 240×320 grey | internal flash | | | | | Newton Dock on MessagePad 120 |
| Apple MessagePad 130 | 2.0 | 240×320 grey | SRAM and flash PC Card | | | | | Newton Dock |
| Apple eMate 300 | 2.2 | 480×320 grey | SRAM and 5 V flash PC Card | yes | Sharp ASK and IrDA | | PC Card modem | Newton Dock |
| Apple MessagePad 2000 and 2100 | 2.1 | 320×480 grey | internal flash | | | | PC Card Ethernet on MessagePad 2000 | Newton Dock on MessagePad 2000 |
| **Linux, ARM** | | | | | | | | |
| Sharp Zaurus SL-5500 | Sharp Qtopia (Linux) | 240×320 colour | CF and SD | buzzer and headphones | | | | USB PC Link on 3.10 |
| Sharp Zaurus SL-B500 and SL-5600 | Sharp Qtopia (Linux) | 240×320 colour | CF and SD | speaker and headphones | | serial port | | USB PC Link |
| Sharp Zaurus SL-C700 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | yes | CF network card, IR phone | USB |
| Sharp Zaurus SL-C750 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | yes | CF network card, IR phone | USB |
| Sharp Zaurus SL-C760 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | yes | CF network card, IR phone | USB |
| Sharp Zaurus SL-C860 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | yes | CF network card, IR phone | USB |
| Sharp Zaurus SL-A300 | Sharp Qtopia (Linux) | 240×320 colour | SD and optional CF backpack | yes | yes | | | USB |
| Sharp Zaurus SL-C3000 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | | CF network card, IR phone | USB |
| Sharp Zaurus SL-C1000 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | | CF network card, IR phone | USB |
| Sharp Zaurus SL-C3100 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | | CF network card, IR phone | USB |
| Sharp Zaurus SL-C3200 | Sharp Qtopia (Linux) | 640×480 colour | CF and SD | yes | yes | | CF network card, IR phone | USB |
| [Sharp Zaurus SL-6000L](#sharp-zaurus-sl-6000l) | Sharp Qtopia (Linux) | 480×640 colour | SD and CF, second CF in jacket | yes | SIR | | Virtual Wi-Fi | USB PC Link, serial |
| [Nokia 9210](#nokia-9210) | Symbian Series 80 | 640×200 inner, 84×48 cover | MMC | yes | yes | | PC Link files | Serial |
| [Nokia 9210i](#nokia-9210) | Symbian Series 80 | 640×200 inner, 84×48 cover | MMC | yes | yes | | PC Link files | Serial |
| Nokia 9300 | Symbian Series 80 | 640×200 inner, 128×128 cover | MMC | yes | yes | yes | GPRS on Frond’s virtual network | USB PC Link sync and files |
| Nokia 9300i | Symbian Series 80 | 640×200 inner, 128×128 cover | MMC | yes | yes | yes | GPRS and Wi-Fi on Frond’s virtual network | USB PC Link sync and files |
| Nokia 9500 | Symbian Series 80 | 640×200 inner, 128×128 cover | MMC | yes | yes | yes | GPRS and Wi-Fi on Frond’s virtual network | USB PC Link sync and files |
| Nokia E90 | Symbian S60 3.1 | 800×352 inner, 240×320 cover | | | | | | |
| Nokia 770 | Maemo 2.2 | 800×480 colour | RS-MMC | yes | | yes | Wi-Fi | |
| Nokia N800 | Maemo 4.1 | 800×480 colour | two SD slots | yes | | yes | Wi-Fi, FM | USB |
| Nokia N810 | Maemo 4.1 | 800×480 colour | miniSD, 2 GB internal | yes | | yes | Wi-Fi, serial GPS | USB |
| Nokia N900 | Maemo 5 | 800×480 colour | microSD, 32 GB internal | yes | | yes | Wi-Fi, FM | USB |
| **GEOS, x86** | | | | | | | | |
| Nokia 9000 and 9000i | GEOS | 640×200 grey, 50×38 cover | | Speaker and Clock alarm | Infrared printer | | Circuit-switched data | PC Link cable backup and restore |
| Nokia 9110 and 9110i | GEOS | 640×200 grey, 84×48 cover | MMC with machine stopped | PIT speaker | IrDA and infrared printer | | Circuit-switched data | PC Link cable backup and restore |
| **Magic Cap, 68k** | | | | | | | | |
| Sony Magic Link PIC-2000 | Magic Cap | 480×320 grey | PC Card | yes | yes | | built-in modem | Magic Bus serial |
| Motorola Envoy | Magic Cap | 480×320 grey | PC Card | | | | | Magic Bus serial |

- Newton machines use Exact. For setup and limitations see [Apple Newton and compatible machines](#apple-newton-and-compatible-machines).
- Most ARM devices have two engines. Exact runs the device exactly and Fast is a JIT that runs quicker on a slow computer or phone. New machines start on Fast. Pick one in each machine's [Settings](#settings). The HP 360LX always runs Exact.
- The 68k devices, from the Pilot 1000 to the m520, the Handsprings, the Danas and the CLIÉ T415, run in their own runner, `frond-68k`, with the Exact engine only. Models with networking use PPP over serial or the dial-up modem, see [68k Palm serial and PPP](#68k-palm-serial-and-ppp).
- The iPAQ h4350 runs Windows Mobile 2003 from a DiskOnChip image built from HP's updater. It installs CABs from its SD card. See [HP iPAQ h4350](#hp-ipaq-h4350).
- The iPAQ rx1950 runs Windows Mobile 5. It installs CABs from its SD card and syncs over [ActiveSync](#activesync).
- The iPAQ rx5915 runs Windows Mobile 5 from a dump of its ROM. It has a GPS receiver and installs CABs from its SD card. See [HP iPAQ rx5915](#hp-ipaq-rx5915).
- The iPAQ 210 runs Windows Mobile 6 from HP's stock update. It installs CABs from its SD card and syncs over USB ActiveSync. See [HP iPAQ 210](#hp-ipaq-210).
- The Microsoft Device Emulator runs Microsoft's SDK images, Pocket PC 2003 SE and Windows Mobile 5 to 6.5.3. A host folder is its Storage Card, it syncs with ActiveSync over DMA or COM1, and the phone images can call and text. See [Microsoft Device Emulator](#microsoft-device-emulator).
- The Casio BE-300 needs `bootrom.bin` and `All_nand_300.bin` together. On first boot, wait for the starting screen to go dark, then press **Power** once. Hold each crosshair until it moves, then press **OK** to accept the clock settings. Press **Top Menu** to see the apps. Use one CompactFlash card at a time for storage, Ethernet, a modem or the camera. After setting up LAN, eject and reinsert the Ethernet card. Boot and app launches can be slow.
- The HP 360LX runs Windows CE 2.0 for Handheld PC. It uses CompactFlash for files, beams over infrared and dials over COM1 or its PC Card modem. See [HP 360LX setup](#hp-360lx).
- The SIBO machines use RAM and flash SSD packs and connect to a PC over serial. They have an Exact interpreter and a Fast engine that reuses decoded ROM blocks. See [Psion SIBO](#psion-sibo).
- The ARM Psions install `.sis` files, back up and restore C: and sync Agenda over PLP. The Revo and Series 5mx families also sync Contacts. The Series 5 and 5mx families and the Osaris take CompactFlash. The Geofox One takes an ATA PC Card or a PC Card modem. See [Psion Revo](#psion-revo), [Series 5mx family](#psion-series-5mx-family) and [Series 5, Osaris and Geofox One](#psion-series-5-oregon-osaris-and-geofox-one).
- The Series 7, netBook and netPad run EPOC R5. They have colour screens, cards and a serial or infrared PLP link. See [Psion Series 7, netBook and netPad](#psion-series-7-netbook-and-netpad).
- The PIC-2000 and Envoy run Magic Cap on a 68349 in the Exact engine only. See [Magic Cap](#magic-cap).
- The Zaurus clamshells run Sharp's Qtopia on Linux. Each takes its own NAND backup. The SL-C3000, SL-C3100 and SL-C3200 also need an internal CF image, which Frond can build. See [Sharp Zaurus setup](#sharp-zaurus-sl-c3000).

What each device has, and what isn't done yet, is in [Availability and limits](#availability-and-limits) and its [Device notes](#device-notes).

### Additional 68k Palm devices

These models run in `frond-68k` with the Exact engine. Both apps offer these models.

| Device | Palm OS | Screen | Storage | Sound | Links |
|---|---|---|---|---|---|
| Sony CLIÉ S300 | 3.5 | 160×160 grey | Memory Stick | piezo | IR, serial, USB |
| Sony CLIÉ S320 and S360 | 4.0 | 160×160 grey | Memory Stick | piezo | IR, serial, USB, Sony modem |
| Sony CLIÉ N600C and N610C | 4.0 | 320×320 colour | Memory Stick | piezo | IR, serial, USB, Sony modem |
| Sony CLIÉ T600C, T615C and T625C | 4.1 | 320×320 colour | Memory Stick | piezo, FM MIDI and sampled audio | IR, serial, USB |
| Sony CLIÉ SJ22 | 4.1 | 320×320 colour | Memory Stick | piezo | IR, serial, USB |
| Sony CLIÉ SL10 | 4.1 | 320×320 grey | Memory Stick | piezo | IR, serial, USB |
| Acer s11 | 4.1.2 | 160×160 grey | Memory Stick | piezo, MP3 playback and recording | IR, serial, USB |
| TRGpro | 3.5 | 160×160 grey | CompactFlash | piezo | IR, serial |
| HandEra 330 | 3.5.3 | 240×320 grey | SD and CompactFlash | tones, PCM playback and microphone | IR, serial |
| Legend P168 | 4.1 | 240×320 colour | SD or MMC | MP3 playback and voice recording | serial |
| Palm Tungsten W | 4.1.2 | 320×320 colour | SD or MMC | piezo | IR, serial, GSM SMS and GPRS |
| Sony CLIÉ N700C | 4.1 | 320×320 colour | Memory Stick | piezo | |
| Sony CLIÉ N710C and N770C | 4.1 | 320×320 colour | Memory Stick | piezo and MP3 playback | |
| Sony CLIÉ NR70 and NR70V | 4.1 | 320×480 colour | Memory Stick | FM MIDI, sampled audio and MP3 playback | |
| Sony CLIÉ T650C, T675C and SJ33 | 4.x | 320×320 colour | Memory Stick | FM MIDI, sampled audio and MP3 playback | |
| Palm VII and VII EZ | 3.2 | 160×160 grey | | piezo | IR, serial, Mobitex |
| Palm VIIx | 3.5 | 160×160 grey | | piezo | IR, serial, Mobitex |
| Palm i705 | 4.1 | 160×160 grey | SD or MMC | piezo | IR, serial, USB, Mobitex |

For USB HotSync on the CLIÉ S300 and Acer s11, choose Frond's **HotSync** button to prepare the USB link. In Palm OS, set up a USB profile in **Connection** preferences, select it in the **HotSync** app and tap the HotSync icon.

The S360 wired remote and the T6xx infrared remote are unavailable. The SL10 runs on AAA cells.

On the TRGpro and HandEra 330, remove CompactFlash storage before inserting the CompactFlash modem. For Modem HotSync, dial 4687962. Loading a save ends the call.

The HandEra 330 has independent SD and CompactFlash slots. Use **Storage** to pick the slot. HandEra VoicePad records from the microphone. CompactFlash Ethernet is unavailable.

The Legend P168 plays MP3 files from `/PALM/AUDIOPLY` on the card. In **Voice Memo**, tap **Internal** to switch to SD before recording. The recordings are WAV files under `/PALM/VOICEMEM`. The internal music store is empty. USB, infrared and headphone switching are unavailable.

On the CLIÉ NR70 and NR70V, click or tap the hinge to switch between the keyboard and tablet layouts. The guest Graffiti area rotates with the display. The NR70V can use a host camera in the stock camera app. Pick the NR70 to use the same ROM with no camera. For models with MP3 playback, place MP3 files under `/PALM/PROGRAMS/MSAUDIO` on the Memory Stick and open stock **AudioPlayer**. ATRAC3 and MagicGate media, USB, wired headphones and remote input are unavailable on these models and the N7xx. The N700C has the stock ATRAC3 player.

On the Tungsten W, turn the radio on from **Mobile**. Use **Messages** for SMS and the stock GPRS template in **Network** preferences for guest data. The virtual modem supplies a test SIM. USB, call audio and the wired headset are unavailable.

#### Palm.Net on the Palm VII and i705

Raise the antenna on a Palm VII, VII EZ or VIIx. On the i705, turn on the radio in **Wireless** and wait for coverage. Keep the stock Palm.Net proxy in Web Clipping. Frond supplies the local Mobitex network and proxy. Open a Web Clipping app (PQA) to load a page. Frond fetches pages using the host connection and converts them for the Palm screen. Pages and links from the original service may no longer exist. HTTPS uses the host's certificate checks. On Android, cleartext HTTP is available for local loopback pages.

For a serial dial-up connection, select **Modem** in Frond's serial port settings. In Palm OS Network preferences, set up a dial-up service using **Standard** on the VII and VII EZ, **Palm Modem US/Canada** on the VIIx or **PalmModem** on the i705.

For VIIx iMessenger or i705 MultiMail with a Palm Wireless account selected, open **Palm.Net mail** in Frond's settings. Enter your account's IMAP and SMTP hosts, ports and users, and choose the security mode offered by your provider. Use an app password if the provider requires one. Desktop keeps passwords until you quit. Android stores them with Android Keystore. Leave the Palm's stock Palm Wireless gateway selected and send or get mail in the guest app. The bridge handles text mail.

## Firmware and machines

Each device you run is a machine on the Devices list (Home on Android). For devices with a recognisable NOR image, Frond can pick the model for you. Frond never changes your original firmware.

- **Firmware…** (File menu on Linux, the menu on Android) imports a NOR image and, where the device has one, a NAND image. **Add machine** does the same and then starts a new machine with its own settings. On Android you can also import the firmware when you add a device. Device can detect the model from the NOR image, or you can choose it. The 68k Palms take one ROM file each (see [Firmware files](#firmware-files)), shown as ROM image, and no NAND. The Zodiac also takes Tapwave's Zodiac 1.1 update, the zip or the PRC in it, as its NOR image. Frond makes the ROM from it and stops if it isn't that update. The HP iPAQ rx1950 takes `CEBL.nbf` from HP's Windows Mobile 5 ROM 1.01.00 ENG as its NOR image and `CEOS.nbf` from the same ROM as its OS image. Another OS `.nbf`, like a custom ROM, works as the OS image too, with a warning that it isn't the tested one; a file that isn't an `.nbf` is refused. A NOR image that belongs to another device than the one chosen is refused. The images are copied into `~/.local/share/frond/firmware/<device>/` on Linux, so you can move the originals. Importing a different file over a device's stored firmware asks first. **Stored firmware…** (File menu on Linux) lists what is stored with Remove, which asks first and lists the machines of that device. Saved machines still start; new machines of that device need the firmware again.
- On the CLIÉ NX60, NX70V, NX73V, NX80V, NZ90, TJ25, TJ27, TJ35, TJ37, UX50, UX40, TH55 and VZ90, pick the original split firmware ZIP. Frond builds the ROM from the archive.
- On the [Dell Axim X51v](#dell-axim-x51v), pick the SD flash image, the updater or a full disk dump.
- On the iPAQ rx5915, pick the DSK1 dump. See [HP iPAQ rx5915](#hp-ipaq-rx5915).
- On the iPAQ 210, pick the extracted stock `HPImage.bin` as the firmware image. See [HP iPAQ 210](#hp-ipaq-210).
- The first start runs the device's own setup. On Palm OS, if taps land in the wrong place, calibrate the screen in Prefs. The iPAQs start with Windows Mobile's screen alignment, then their setup; to calibrate again later use Settings, System, Screen.
- **Edit settings…** changes a machine's display and sound settings while it's stopped. Cancel keeps the old ones. Two machines of the same model can have different settings.
- **Edit settings…**, **Rename…**, **Duplicate**, **Export…** and **Delete** are in the row's menu (right-click or the … button on Linux). **Import machine…** in the File menu (Import machine… in the Android menu) brings an exported machine back. A row shows the device (left out when the machine still has its name), when it was saved and its size in MB, with the date, time and number in your locale's format. On Linux, Delete and F2 on the list delete and rename the selected machine, Ctrl+N adds one, and Enter or a double-click starts it. Delete asks first and says the saved state and settings go. "Saved by an older Frond" rows can only be deleted.
- **Export settings…** and **Import settings…** are in the File menu (the ⋮ menu on Android) for the app's settings and every machine's, and in a machine's row menu for that machine alone. Export asks whether to put everything in one file, or make one file for the app and one for each machine. Import lists what it will change and asks before applying it, and leaves out anything it can't use (a machine that isn't set up here, one that is open, one of a different device). A machine's file only goes onto a machine of the same device. The file is JSON and both apps read it. The window size, the peripheral choices and the controls are each app's own, so those only carry between the same app. Firmware, cards, saved machines, folders, SoundFont and MIDI choices and connections to other Fronds are never in it.
- **Hard reset** clears user data from the device. On the CLIÉ NX60, NX70V, NX73V, NX80V, NZ90 and TJs it turns Hold off first. **Save first** in its prompt saves the machine before erasing. The T|X, LifeDrive, Tungsten C, E, T3 and T5, E2, E3, Palm Z22, TG50, NX73V, NX80V, TJ25, TJ27, TJ35, TJ37, Treo 600, Zire 21 and 71, the 68k Palms and Dana then ask whether to erase all data, press up to erase. The Zire 31, CLIÉ NX60, NX70V and NZ90 (NZ90U) erase at once and start at Welcome. The Zire 72 and CLIÉ NZ90 (NZ90E) erase at once and start at calibration, and the NZ90E then asks for a language. The rx1950 erases its storage (your files, programs and settings) and starts at Windows Mobile's first screen. The rx5915 does the same and keeps iPAQ File Store and the SD card. The h4350 clears programs, settings and files in RAM and keeps iPAQ File Store and the SD card.
- **Reset…** (a soft reset) is in the Machine menu on Linux and the ⋮ menu on Android.

On Linux each machine is a folder, `~/.local/share/frond/sessions/<name>/`, with the session (`<name>.frond`), its settings (`<name>.frond.settings.json`), a lock file, the card files (`sd.frondsd`, `ms.frondms` or `ms.frondmsp`) and, on a device with NAND, its internal NAND (`nand.frondnand`). A machine that was never saved has a `<name>.frond.new` marker instead of the session. Export writes the same folder with the NAND packed as `nand.frondnand.gz`, so keep the settings with it when you move it. A T|X exports at about 43 MB though its folder is about 160 MB, and an E2 at about 9 MB against 40 MB. Android exports the folder as a zip, and both apps import either. Android keeps the same folders in the app's storage. A machine is locked while it's open, so two windows can't overwrite it. SIBO machines keep their SSD packs, the slot assignments and accessory images under `cards/`. Keep that folder with the session when moving it by hand.

Nokia Communicator sessions keep the imported firmware, the live C: drive and the lid position. **Reset** keeps C:. On the 9300, 9300i and 9500, **Hard reset** restores the factory C: drive. Export the machine with its MMC to carry the card along.

Sony Ericsson P800, P900 and P910i sessions keep the matched firmware, the live C: drive and the flip position. **Reset** keeps C:. **Hard reset** restores the C: drive from the imported factory image. Export the machine with its Memory Stick, or keep `ms.frondms` or `ms.frondmsp` beside the session when moving it by hand.

A Dell Axim X51v session keeps the source OS disk in the session and the live DiskOnChip in `nand.frondnand`. Keep the NAND, SD and CompactFlash files with the session when moving it by hand.

Additional 68k Palm sessions keep the guest’s RAM, ROM and linked card files. When moving a HandEra 330 machine by hand, keep both its SD and CompactFlash files with it. The NR70 and NR70V also keep the swivel position. Export the machine from the app to carry the card files with it.

Visor sessions keep the attached Springboard image and whether the module is inserted or ejected. Keep the machine’s `springboard.img` with the session when moving it by hand.

Series 7, netBook and netPad sessions keep the firmware, RAM size, C: drive and mounted cards. The netPad also keeps its panel and case orientation. Save and stop the machine before switching between Exact and Fast. Export the machine from the app to move it with its card files.

The 6 MiB E2 de-NVFS image is imported as Tungsten E2, with 32 MiB RAM by default and no NAND file needed. Its databases live in RAM, so save the session to keep them. The NOR must have the rePalm/Dmitry.GR card header at 0x20000, with the card running to the end of the image. Power and automatic sleep are disabled for this firmware; it stays awake while running.

The Tungsten E3 uses the modified 8 MiB ROM on the E2 board, with 32 MiB RAM by default. NAND is optional. Its saved device name stays `palm-e2-franken`. The 320×480 screen includes Palm OS's input area and status bar, with no extra silkscreen below it. Home and Menu use the status bar whether the input area is open or closed. Frond keeps sleep disabled for this ROM, so the E3 has no Power control. The ROM has no Bluetooth stack, and its network library needs one, so the E3 has no Bluetooth, mobile phone or dial-up; those rows are greyed out.

The Palm Z22 takes one raw NAND dump with spare bytes. Choose it in Import firmware. Follow Palm OS setup if it opens. If you land in Date & Time, tap Done and then Home. The Display icon beside Graffiti has Low and High brightness and a contrast slider. For USB or infrared HotSync with Sync Manager, choose Sync Manager on that connection, then start the sync in the Palm HotSync app. The speaker plays alarms, system sounds and game tones. Stock Palm OS on this model leaves sampled audio playback unavailable.

ROM choices for the 68k devices, Zodiac and Psion models

- The Palm III takes its OS 3.0, 3.3 or 4.1 ROM (2, 1.3 and 1.7 MB, retail or debug). Pick 3.0 for the OS it shipped with, 3.3 for the last 3.x one and 4.1 for the newest, which boots like the IIIx 4.1. 3.3 and 4.1 have the setup pages, 3.0 goes straight to Preferences. The IIIx and the rest take no Palm III ROM.
- The IIIx takes the OS 3.1 ROM (retail or debug), a generic OS 3.5 EZ ROM (retail or debug), or the IIIx/V OS 4.1 ROM. For a IIIe, select Palm IIIe when importing the IIIx retail OS 3.1 ROM (1,212,416 bytes).
- The IIIxe takes its OS 3.5 ROM (1,605,632 bytes), the V the OS 3.1, 3.3 or 4.1 ROMs, the Vx the OS 3.3 or 4.1 ROM (2 MiB), and the IIIc its OS 4.1 ROM (1,736,704 bytes).
- The m100 and m105 take the OS 3.5.1 ROM (2 MiB). Frond offers the m100 when it sees one, so choose the m105 yourself.
- The m125 takes its OS 4.0.1 ROM (3 MiB), the m130 its OS 4.0 ROM (4 MiB), the m500 its OS 4.1 ROM (2,424,832 bytes) and the c500 the WorkPad ROM (2,621,440 bytes) or the m500's, so choose the c500 yourself.
- The m505, m515 and m520 take their own OS 4.1 ROMs (4 MiB), and none of these four takes another's.
- The CLIÉ T415 takes the retail T415 ROM, including the 8 MiB dump with two identical copies of its 4 MiB flash. The Sony T400 ROM from POSE also works.
- The original Visor and Visor Deluxe share the 3.1H ROM. Detection picks Deluxe, so choose Visor yourself for the 2 MiB model. The image sometimes labelled Visor 3.52 belongs to the Platinum. The Neo and Pro share a ROM too. Choose Pro yourself for the 16 MiB model.
- For the Treo 90, use the raw ROM from the 1.1 updater (4.1H3) if you have it. The 1.0 updater ROM and the POSE ROM also work. For the Treo 180 and 180g, use the raw ROM from the Treo 180 Series Updater 1.0, which is for both models, and choose the Treo 180g when using it on that model. The 180g image in the Handspring 3.3H1 POSE ROM pack is damaged and Blazer crashes at launch. Use the raw ROM image from the updater for the Treo 300.
- Both Danas use the same ROM, so choose AlphaSmart Dana Wireless when you add one, as the ROM itself says Dana.
- Zodiac 1 (32 MiB) and Zodiac 2 (128 MiB) use the same 1.1 ROM. Choose **Tapwave Zodiac 1** when adding that model. Automatic detection picks the Zodiac 2. For either model, pick Tapwave's `Zodiac_1.1_ROM_Update.zip` (or the `.prc` in it) as the NOR image and Frond takes the ROM out of it. `tools/zodiac-rom.py UPDATE OUT.rom` does the same on its own.
- The Psion Revo and Revo Plus take an 8 MiB EPOC ROM file and the 618c a 16 MiB one. Frond picks the Revo for an 8 MiB ROM, so choose Psion Revo Plus yourself for that one. A ROM for another Psion is refused with the name of the right device.

- The Series 5mx takes the UK build 260 ROM or the OEM build 254 ROM, and the MC218 takes the English build 259 ROM. The Series 5mx Pro takes a bootloader and an OS or boot card. See [Psion Series 5mx family](#psion-series-5mx-family).

- The Series 5, Osaris and Geofox One each take a single EPOC ROM. Choose the RAM size when adding the machine. See [Series 5, Osaris and Geofox One](#psion-series-5-oregon-osaris-and-geofox-one).

- The Series 7 and netPad take their own firmware. The netBook takes a bootloader and an OS image and starts from CompactFlash. See [Psion Series 7, netBook and netPad](#psion-series-7-netbook-and-netpad).

- The SIBO models each take a stock ROM. Choose the RAM size in Add machine. Older clamshells can also take a 3-Link ROM. See [Psion SIBO](#psion-sibo).

A session has your firmware, installed apps and personal data in it. Keep it to yourself.

### Firmware files

Which file each device takes. The sections below cover the ones that need more.

| Device | ROM or core | Extra files |
|---|---|---|
| Palm T\|X | 16 MiB | 132 MiB raw dump, with spare bytes |
| Palm Treo 600 | Cingular GSM 1.11 updater as its ZIP or PRC, or the raw 8 MB flash | none |
| Palm Treo 650 | [Palm updater EXE or ZIP](#palm-treo-650) | built from the updater |
| Palm Treo 680 | Palm SD updater ZIP, AT&T 2.11 or ROW 2.12 | none |
| Palm Treo 700p | SprintTreo700pSDUpdate.zip | none |
| Palm Treo 755p | Treo755p_1_07_SPNT_SDupdater.zip | none |
| Palm Centro | Palm-CentroCDMA.split_.zip or Palm-CentroGSM.split_.zip | Treo 680 SD updater ZIP for the boot loaders |
| Palm Tungsten T | [Palm-TungstenT.split_.zip](#palm-tungsten-t-and-t2) | none |
| Palm Tungsten T2 | [Palm-TungstenT2.split_.zip](#palm-tungsten-t-and-t2) | none |
| Palm Tungsten E | 3,997,696 bytes | none |
| Palm Zire 21 | 3,213,440 bytes | none |
| Palm Zire 71 | 4,194,304 bytes | none |
| Palm Tungsten C | [9,764,864-byte ROM dump](#palm-tungsten-c) | none |
| Palm Tungsten T3 | [16 MiB ROM dump](#palm-tungsten-t3) | none |
| Palm Tungsten T5 | Palm's 1.1 updater, EXE or ZIP | built from the updater |
| Palm LifeDrive | Palm's 2.0 updater, EXE or ZIP | built from the updater |
| Tungsten E2 | 8 MiB | 34,603,008 bytes raw dump, optional |
| Tungsten E3 | the modified 8 MiB E2 ROM | optional |
| Zire 31 | 3,997,696 bytes | none |
| Palm Z22 | | 34,603,008-byte raw boot dump, with spare bytes |
| Zire 72 | 14,942,208 bytes | none |
| Sony CLIÉ TG50 | 13,041,664 bytes | none |
| Sony CLIÉ NX60 | `Sony-NX60.split_.zip` | none |
| Sony CLIÉ NX70V | `Sony-NX70V.split_.zip` | none |
| Sony CLIÉ NX73V | `Sony-NX73V.split_.zip` | none |
| Sony CLIÉ NX80V | `Sony-NX80V.split_.zip` | none |
| Sony CLIÉ NZ90 | `Sony-NZ90E.split_.zip` or `Sony-NZ90U.split_.zip` | none |
| Sony CLIÉ TJ25 | `Sony-TJ25.split_.zip` | none |
| Sony CLIÉ TJ27 | `Sony-TJ27.split_.zip` | none |
| Sony CLIÉ TJ35 | `Sony-TJ35.split_.zip` | none |
| Sony CLIÉ TJ37 | `Sony-TJ37.split_.zip` | none |
| Sony CLIÉ UX50 | `Sony-UX50.split_.zip` (X_1.07U) | built from the archive on first start |
| Sony CLIÉ UX40 | `Sony-UX40.split_.zip` (XX_1.03U) | built from the archive on first start |
| Sony CLIÉ TH55 | `Sony-TH55E_early.split_.zip` or `Sony-TH55U.split_.zip` (AT-1.02) | none |
| Sony CLIÉ VZ90 | `Sony-VZ90.split_.zip` (A-35.00, Japanese) | built from the archive on first start |
| Tapwave Zodiac 1 and 2 | the 8,192,000 byte ROM, or Tapwave's Zodiac 1.1 update (the zip or the PRC in it) | none |
| Pilot 1000 and 5000 | the same 512 KiB Palm OS 1.0 ROM, choose the model for its RAM size | none |
| PalmPilot Personal and Professional | one 1 MiB Palm OS 2.0 ROM for the chosen model | none |
| Pilot and PalmPilot with Palm 2 MB Upgrade | the upgrade card's Palm OS 3.0 ROM, choose the original Pilot or PalmPilot case | none |
| Palm III, IIIx, IIIe, IIIxe, IIIc, V, Vx, m100 and m105 | one ROM file, 1.2 to 2.1 MB | none |
| Palm m125, m130, m500, m505, m515, m520 and IBM WorkPad c500 | one ROM file, 2.4 to 4.2 MB | none |
| Handspring Visor and Visor Deluxe | shared 2 MiB 3.1H ROM | none |
| Handspring Visor Solo | 2 MiB 3.1H2 ROM | none |
| Handspring Visor Platinum, Edge and Prism | one stock ROM dump for the chosen model | none |
| Handspring Visor Neo and Pro | shared 3.5.2H3.0 ROM dump | none |
| Handspring Treo 90 | one raw 4.1H ROM, preferably the 1.1 updater ROM | none |
| Handspring Treo 180 and 180g | Treo 180 Series Updater 1.0 raw ROM, for both models (3.5.2H4.0) | none |
| Handspring Treo 270 | stock 3.5.2H5.7 ROM | none |
| Handspring Treo 300 | raw 4 MiB 3.5.2H6.2 ROM from the updater | none |
| AlphaSmart Dana and Dana Wireless | one ROM file, 6 MiB | none |
| Dell Axim X51v | [Dell A12 English or A04 Spanish](#dell-axim-x51v), an `.nb0`, a ZIP containing it or the A12 updater EXE or IMG | built from the disk image |
| HP iPAQ h4350 | [HP ROM 1.10.03 ENG](#hp-ipaq-h4350) | one staged DiskOnChip image made from the updater |
| HP iPAQ rx1950 | `CEBL.nbf` from HP's WM5 ROM 1.01.00 ENG (264,794 bytes) | OS image: `CEOS.nbf` from the same ROM (67,095,130 bytes), or another OS `.nbf` |
| HP iPAQ rx5915 | [DSK1 dump](#hp-ipaq-rx5915) of its ROM | built from the dump |
| HP iPAQ 210 | `HPImage.bin` extracted from HP's stock Windows Mobile 6 update (56,365,056 bytes) | included in `HPImage.bin` |
| Microsoft Device Emulator | [stock Microsoft SDK image (.bin)](#microsoft-device-emulator) | built in the machine |
| HP 360LX | 9,471,656-byte Windows CE 2.0 ROM, or 32 MiB flash dump with erased padding | none |
| Casio Cassiopeia BE-300 | 16 KiB boot ROM | CE 3.0 NAND image (All_nand_300.bin) |
| HP Jornada 720 and 728 | 32 MiB flash image, raw or MAME ZIP | none |
| HP Jornada 820 | 15,680,824-byte stock English ROM dump | none |
| Sony Ericsson P800 | Stock R1C02 core and language pack | matched R1B02 factory C: image |
| Sony Ericsson P900 | Stock R5A09 core and R5A07 language pack | matched R5A07 factory C: image |
| Sony Ericsson P910i | Stock R5B01 core and East EMEA language pack | matched East EMEA factory C: image |
| Psion Series 3, Acorn Pocket Book | 512 KiB stock SIBO ROM for the chosen model | none |
| Psion Siena | 1 MiB stock SIBO ROM | none |
| Psion Series 3a, Pocket Book II, Series 3c, Series 3mx, Workabout and Workabout MX | 2 MiB stock SIBO ROM for the chosen model | none |
| Psion Revo and Revo Plus | one 8 MiB EPOC ROM file | none |
| Psion Revo 618c | one 16 MiB EPOC ROM file | none |
| Psion Series 5mx | 16 MiB UK EPOC 1.05 (260) ROM | none |
| Ericsson MC218 | 12 MiB English EPOC 1.05 (259) ROM | none |
| Psion Series 5mx Pro | 128 KiB v1.09 bootloader | German EPOC 1.05 (319) or community-patched English 319, supplied as `SYS$ROM.BIN` or on a raw CompactFlash boot card |
| Psion Series 5 | 6 MiB EPOC 1.01 (145) ROM, English, German, Italian or Dutch, or the known English 1.00 (113) dump with reconstructed kernel and loader code | none |
| Oregon Osaris | 8 MiB EPOC 1.02 (209) ROM, English or French | none |
| Geofox One | 8 MiB English EPOC 1.01 (146) ROM | none |
| Psion Series 7 | English EPOC 1.05 (254), build 754 or 756, 12 or 16 MiB | none |
| Psion netBook | 2 MiB v11 boot flash, `nb_bl_v011.bin` or `netbook.zip` | OS image: UK EPOC 1.05 (450), `OS.IMG` or `nb_450uk.zip`; optional raw CompactFlash image |
| Psion netPad | 16 MiB German EPOC 1.40 (174) dump, or the English EPOC 1.75 (247) updater or matching flash | none |
| Apple MessagePad, 100, 110 and 120, Sharp ExpertPad PI-7000, Siemens NotePhone and Motorola Marco | 4 MiB stock ROM for the chosen model, or its MAME ZIP | none |
| Apple MessagePad 130, 2000 and 2100, eMate 300 | 8 MiB stock ROM for the chosen model | none |
| Sony Magic Link PIC-2000 | 4 MiB ROM, see [Magic Cap](#magic-cap) | none |
| Motorola Envoy | 4 MiB Envoy 1.0 ROM, see [Magic Cap](#magic-cap) | none |
| Nokia 9210 | Packed 12 MiB NOR image | |
| Nokia 9210i | Packed 16 MiB NOR image | |
| Nokia 9300 | Stock 05.22 core (`.c01`) and matching language pack (`.l18` or similar) | User disk (`.u18` or similar) |
| Nokia 9300i | Stock 06.27 core (`.c01`) and matching language pack (`.l18` or similar) | User disk (`.u18` or similar) |
| Nokia 9500 | Stock 06.27 core (`.c01`) and matching language pack (`.l18` or similar) | User disk (`.u18` or similar) |
| Nokia E90 | Stock 300.34.84 or 400.34.93 core (`.c00`), language pack (`.v16` or `.v15`) and user disk (`.01U`), in any order | none |
| Nokia 770 | | `nand.bin` from the [Maemo 2.2 firmware import](#nokia-770) |
| Nokia 9000 and 9000i | Matching 4 MiB [PDA flash image](#nokia-9000-and-9000i) or original .001–.003 pieces on desktop | none |
| Nokia 9110 and 9110i | Matching 4 MiB [PDA flash image](#nokia-9110-and-9110i) | none |
| Nokia N800 | | `onenand.bin` from the [Diablo firmware import](#nokia-n800-and-n810) |
| Nokia N810 | | `onenand.bin` from the [Diablo firmware import](#nokia-n800-and-n810) |
| Nokia N900 | | Prepared [Maemo 5 machine](#nokia-n900) |
| Sharp Zaurus SL-5500 | 16 MiB stock NOR image, `OSPACK` | optional raw SD and CF images |
| Sharp Zaurus SL-B500 and SL-5600 | | [Raw NAND with spare bytes from the stock card updater](#sharp-zaurus-sl-b500) |
| Sharp Zaurus SL-C700 | | `SYSTC700.DBK` or raw NAND with spare bytes |
| Sharp Zaurus SL-C750 | | `SYSTC750.DBK` or raw NAND with spare bytes |
| Sharp Zaurus SL-C760 | | `SYSTC760.DBK` or raw NAND with spare bytes |
| Sharp Zaurus SL-C860 | | `SYSTC860.DBK` or raw NAND with spare bytes |
| Sharp Zaurus SL-A300 | `all.nb0` from the Sharp 1.10, 1.20 or 1.50 updater | none |
| Sharp Zaurus SL-C3000 | optional CS0 boot PROM dump | `SYSTC300.DBK` backup or raw NAND dump with spare bytes, plus a CF image or Sharp's HDD1 archive |
| Sharp Zaurus SL-C1000 | optional CS0 dump for fonts | `SYSTC100.DBK` or raw NAND with spare bytes |
| Sharp Zaurus SL-C3100 and SL-C3200 | optional CS0 dump for fonts | `SYSTC310.DBK`, `SYSTC320.DBK` or raw NAND with spare bytes, plus an internal CF image, Sharp HDD1 or TRIsoft SYSPART ZIP |
| [Sharp Zaurus SL-6000L](#sharp-zaurus-sl-6000l) | | `SYST0006.DBK` or 64 MiB raw NAND including spare bytes |

Frond works out the device from the NOR and never changes your files. To try a ROM it doesn't recognise, turn on [Allow unsupported ROMs](#allow-unsupported-roms) in Settings and pick the device yourself. The exact SIBO ROM versions are in [Psion SIBO](#psion-sibo). Which ROM each 68k device and the Zodiac take is above.

#### Additional 68k Palm firmware

Use one ROM file and the model’s name. The N600C and N610C use the same normalised ROM, so choose the model for its buttons and case. These are the boot files for the [models above](#additional-68k-palm-devices).

| Device | ROM |
|---|---|
| Sony CLIÉ S300 | 1,638,400-byte stock image |
| Sony CLIÉ S320 | 2,949,120-byte stock image |
| Sony CLIÉ S360 | 2,916,352-byte big ROM |
| Sony CLIÉ N600C and N610C | 3,538,944-byte N600C image or normalised N610C image |
| Sony CLIÉ T600C | 3,538,944-byte stock image |
| Sony CLIÉ T615C and T625C | 4 MiB image from the first half of the verified 8 MiB mirrored dump for the selected model |
| Sony CLIÉ SJ22 | 8 MiB stock image |
| Sony CLIÉ SL10 | 4 MiB stock image |
| Acer s11 | 3 MiB stock image |
| TRGpro | Stock image padded with erased bytes to 2,424,832 bytes |
| HandEra 330 | 2,064,384-byte stock image |
| Legend P168 | 8 MiB stock image |
| Palm Tungsten W | 6,225,920-byte stock image |
| Sony CLIÉ N700C | 3,407,872-byte stock image |
| Sony CLIÉ N710C | 4 MiB image from the first half of the verified 8 MiB mirrored dump |
| Sony CLIÉ N770C | 4,030,464-byte `EU413.rom` from the Memory Stick updater |
| Sony CLIÉ NR70 and NR70V | 8 MiB stock NR70V image. Choose NR70 for the model with no camera. |
| Sony CLIÉ T650C | 8 MiB image with the bytes of each 16-bit word swapped from the MAME dump |
| Sony CLIÉ T675C and SJ33 | Separate 8 MiB stock images |
| Palm VII and VII EZ | Separate 2 MiB images from the stock Palm OS 3.2 updater |
| Palm VIIx | 2 MiB stock image |
| Palm i705 | 4 MiB image from the first mirror of the verified 16 MiB dump |

### Allow unsupported ROMs

Turn on **Allow unsupported ROMs** in Settings (in both apps) to import a ROM Frond doesn't recognise. Choose the device yourself, and Frond warns that it may not start. The Series 5mx Pro doesn't take one, and the Microsoft Device Emulator only takes images built for its own board. A machine made this way still opens after you turn the setting off. On the rx1950 the setting takes any NOR of HP's size, and keeps the stored one if you only pick a new NAND. On the Treo 650 it takes an updater that isn't GSM 1.20 or Sprint 1.12 as the **Other** firmware, and machines on Other firmware have no messaging.

### Palm Tungsten T and T2

Choose **Add machine**, select your model and pick its stock split ZIP. Frond builds the 8 MiB boot ROM from the ZIP. The Tungsten T uses 16 MiB of RAM and the T2 uses 32 MiB. Fast is the default engine.

Drag down from the centre of the button bar's top edge to open the slider and use Graffiti. Drag up from the same edge to close it. You can also use **Open slider** in **Display**. The session remembers the slider position.

Install PRC and PDB files from **Applications**, as on the other Palms. **Storage → Internal** has Files, Back up and Restore.

### Palm Tungsten C

Choose **Add machine → Palm Tungsten C** and pick its ROM dump. Follow the Palm OS setup and tap the calibration targets. It has 64 MiB of RAM and starts on **Fast**.

Type with the computer keyboard or the drawn keys. Shift is Caps, and digits and `;` `/` `-` `'` `,` type the blue symbols. Hold Alt for the blue key with any other key, F6 is Home, the Menu key is Menu and the number pad's Enter presses the centre of the five-way.

For Wi-Fi, choose **Virtual Wi-Fi (Frond)** in Network and join Frond from Wi-Fi in Palm OS Preferences. It has no Bluetooth, and its ROM has no voice recorder, so the microphone is only for apps you install.

Install PRC and PDB files from **Applications**, as on the other Palms. **Storage → Internal** has Files, Back up and Restore.

### Palm Tungsten T3

Choose **Add machine → Palm Tungsten T3** and pick its 16 MiB ROM dump. Follow the Palm OS setup and tap the calibration targets. It has 64 MiB of RAM and starts on **Fast**.

Drag the top edge of the button bar to open or close the slider, or use **Open slider** in **Settings… → Display**. Open, the screen is 320×480 with the Graffiti area or a keyboard at the bottom. Closed, it's 320×320 with the status bar under it. Frond remembers which when you save.

The status bar has Home, Find and Menu on the left. On the right you can turn on writing anywhere on the screen, rotate the screen and hide the Graffiti area.

F5, or **Record** in the Android top bar, opens Voice Memo. Turn on **Microphone** first to record.

To receive over Bluetooth, set **Connectable** to Yes in Palm OS Preferences and tap **Done**.

Install PRC and PDB files from **Applications**, as on the other Palms. **Storage → Internal** has Files, Back up and Restore. Restore from the launcher, as an open app keeps its own data from being replaced.

### Palm Treo 600

Choose **Phone…** to turn the GSM radio on or off and set the signal strength. To insert or remove the virtual SIM, turn the radio off first. Call audio is unavailable.

### Palm Treo 680, 700p and 755p and Centro

On these four phones, press Home if Phone opens after a reset. Wait for the launcher before installing or restoring apps. Palm OS may skip databases it has open during a restore.

Choose **Phone…** to turn the simulated radio on or off and set the signal strength. You can also hold End to switch the radio on or off. The 700p, 755p and Centro use CDMA and have no SIM setting. On the Verizon Centro, check the signal bars. Phone leaves the network name blank on the home network.

On the 700p, 755p and Centro, dial **202-555-0101** to hear your microphone echoed back. Use headphones to avoid feedback. Other numbers hang up. No calls leave Frond.

For CDMA data, open **Prefs → Network** and tap **Connect**. The service may appear as **Unnamed**. Leave the password blank and accept the prompts. Use `10.0.2.2` to reach services listening on your computer’s loopback address. If **Disconnect** stays on the screen after you hang up, open Phone and go back to **Prefs → Network**.

The Treo 680 has no calls or mobile data. Turn the GSM radio off before inserting or removing the virtual SIM. For a machine saved before the radio was available, choose **Reset** once. Check the signal bars or look for Frond in Select Network.

### Palm Treo 650

Choose **Add machine → Palm Treo 650** and pick the Palm GSM 1.20 or Sprint 1.12 updater as an EXE or its original ZIP. Frond takes the boot loader from the updater and builds the internal flash. Import both if you want to choose a variant when making a new machine. A saved machine keeps the firmware it started with.

Follow the Palm OS setup and tap the calibration targets. On GSM, choose the language and press the physical Z when setup asks about the keyboard. **Settings… → Display → Show keyboard** opens the keys below the screen. The default engine is **Fast**.

Install PRC and PDB files from **Applications**, as on the other Palms, or through USB HotSync, infrared or Bluetooth beaming. **Storage → Internal** has Files, Back up and Restore.

While the machine runs, choose **Phone…** from the running menu or open the **Phone** section in **Connections**. **Radio on** turns on the virtual phone, and **Signal** sets reception. On GSM, switch the radio off before changing **SIM inserted**. You can also hold the red Power/End key to switch the radio. GSM has GPRS data, SMS and picture messages. Sprint has 1x data. Use stock Messaging to send to another session's virtual number. See [Messaging Centre](#messaging-centre). GSM voice calls work between two [paired native cores](developer-reference.md#treo-650-phone).

For GSM data, open **Prefs → Network** in Palm OS. Tap **Modify** on the factory service, select **GPRS** under **Connection**, and enter `frond` in **APN**. Tap **Connect**. GSM and Sprint data reach services listening on the host loopback address as `10.0.2.2` in the guest. For example, type `http://10.0.2.2:8000/` in stock Web when a local web server is listening on port 8000.

**Settings… → Display → Camera** lets you choose a test pattern, a picture or a camera available on the host. The stock Camera can save a 640 × 480 JPEG. Turn on **Microphone** in the running menu to send host microphone audio to the guest.

### Sony CLIÉ TJ25, TJ27, TJ35 and TJ37

Pick the original split ZIP when adding the machine or importing firmware. Leave the files in the ZIP. Follow the Palm OS setup and tap the calibration targets. It starts on **Fast**.

The Jog Dial is between the **<** and **>** keys below the screen. Home, Menu, Find and the Graffiti area are below the display and work with the stylus. On the computer keyboard, F1 to F4 are Date Book, Address, To Do and Memo Pad, Left and Right are the **<** and **>** keys, Page Up and Page Down turn the Jog Dial and End presses it.

**Hold** turns off the screen, the keys and the stylus.

The TJ27 and TJ37 have a camera. **Settings… → Display → Camera** lets you choose a test pattern, a picture or a camera on your phone or computer. CLIE Camera is drawn sideways, as you turn the real one on its side to take a picture. Press the Jog Dial or tap **CAPTURE**. The pictures are up to 640 × 480 and go to the Memory Stick if one is in, and CLIE Viewer shows them. The lens cover is always open.

The TJ35 and TJ37 play MP3s. The TJ35 has **AeroPlayer** built in, and on the TJ37 you install AeroPlayer or another player first. For AeroPlayer, open the Memory Stick's **Files** under **Storage**, make the folders `PROGRAMS` and `MSAUDIO` inside `PALM`, and put MP3 files in `/PALM/PROGRAMS/MSAUDIO`. **Headphones in** in the sound settings plugs in the headphones.

The TJ37 has Wi-Fi. Choose **Virtual Wi-Fi (Frond)** in Network. In Palm OS open **Prefs → Network**, pick **Wireless LAN**, tap **Details…**, scan and select **Frond**, then tap **Connect**. **NetFront** opens web pages and asks to connect again after a reset. Your computer is at `10.0.2.2`.

They take classic Memory Stick and Memory Stick PRO. Install PRC and PDB files from **Applications**, as on the other Palms. **Storage → Internal** has Files, Back up and Restore. Restore from the launcher, as an open app keeps its own data from being replaced.

HotSync works over USB and infrared. The serial cradle isn't emulated yet. They have no microphone, and the TJ25 and TJ27 have no headphone jack.

### Sony CLIÉ NX60, NX70V, NX73V, NX80V and NZ90

Pick the original split ZIP when adding the machine or importing firmware. Leave the files in the ZIP. Follow the Palm OS setup and tap the calibration targets. It starts on **Fast**.

Home, Menu, Find and the Graffiti area are on the display and work with the stylus. The Jog Dial and Back are beside the screen or the keyboard, see Jog controls in the [settings](#settings). On the computer keyboard, F1 to F4 are Date Book, Address, To Do and Memo Pad and F5 is the voice button. Page Up and Page Down turn the Jog Dial, End presses it and Home is Back. The rest types on the CLIÉ's own keyboard, left Alt is Fn and right Alt is Alt, or the blue and red keys on the NX73V and NX80V. Digits are Fn or blue and the top row of letters. The NX60, NX70V and NZ90 have `;` and `,` keys but no `-`, which is Fn and N. The NX73V and NX80V have `-` and `,` keys but no `;`, which is Shift and `,`.

**Hold** turns off the screen, the keys and the stylus. **Open lid**, **Close lid** and **Swivel screen** are in the display settings.

The NX70V, NX73V, NX80V and NZ90 have a camera. **Settings… → Display → Camera** lets you choose a test pattern, a picture or a camera on your phone or computer. CLIE Camera takes pictures up to 640 × 480, 1280 × 960 on the NX80V or 1600 × 1200 on the NZ90, and Movie Recorder records to the Memory Stick.

They take classic Memory Sticks from 4 to 128 MB. **Headphones in** in the sound settings plugs in the headphones. Voice Recorder uses **Microphone** in the running menu.

On the NX73V and NX80V, **Storage** also has the CompactFlash slot, which takes a storage card or Sony's **PEGA-WL110 Wi-Fi** card. Eject one before inserting the other. For Wi-Fi, insert the card, open Prefs → Network, pick **Wireless LAN** as the service, tap Details and Create, enter `Frond` as the SSID, then tap Connect.

HotSync works over USB and infrared. The light, the remote control, ATRAC3 music, the CompactFlash slot on the NX60, NX70V and NZ90 and Bluetooth on the NX73V and NZ90 aren't emulated yet.

### Sony CLIÉ UX50, UX40, TH55 and VZ90

Pick the original split ZIP when adding the machine or importing firmware. Leave the files in the ZIP. The TH55 accepts the European AT-1.02 archive, labelled `TH55E_early`, or the English-only TH55U. Bluetooth is on the European model. The older European AT-1.01 archive needs **Allow unsupported ROMs**.

For USB HotSync, choose Sync Manager in the USB connection settings, then start HotSync on the CLIÉ. Serial HotSync on the UX50 needs the Frond Serial helper. Install `FrondClieSerialSync.prc` over USB, run it on the CLIÉ and select **Frond Serial** in HotSync. Then choose Sync Manager for the serial port. The helper releases the shared infrared UART and switches the guest to serial HotSync. Install PRC and PDB files from **Applications**, as on the other Palms. **Storage → Internal** has Files, Back up and Restore. USB Data Import isn't in the apps.

The UX50 and UX40 have a keyboard below the screen. **Show keyboard** folds away its keys. The TH55's jog controls go to the left of the screen or can be hidden. Turn the VZ90's disc dial by dragging around its centre. Each click sends one jog step.

The UX50, UX40 and VZ90 have built-in Internal Media. These four models take classic Memory Stick and Memory Stick PRO. The VZ90 also takes CompactFlash storage. The Audio Player supports MP3. ATRAC/OpenMG and SMF/SMAF are unavailable, as are the VZ90’s PHS card and wired remote.

### Sony Ericsson P-series

In the firmware picker, choose **Sony Ericsson P800**, **Sony Ericsson P900** or **Sony Ericsson P910**, or use **Detect** with the stock core. Add the other two files under **Language pack** and **C: drive image** from the same set. The language pack is also called ROLF. On the P800 and P900 the three files are usually named with `.pd1`, `.pd2` and `.pd3` extensions in that order.

Complete the phone's first-run setup and choose **Flight mode** from its Power menu. Open **Applications** to use Contacts, Calendar and the other organiser apps.

Use **Open flip** or **Close flip** in Frond to change the visible screen and keypad. On the P910i you can use the thumb keyboard with the flip open. Create a Memory Stick in the card panel and use the phone's apps to copy files between C: and external storage.

With **Phone on** the phone joins Frond's own network, with its own virtual number. **Phone…** in the running menu has **Signal** and **SIM inserted**. The card can only go in or out while the phone's radio is off, so choose **Flight mode** or **Reset…** first. **Radio on** shows the state, as the Power menu switches the radio. The PIN is `1234`. Contacts keeps up to 100 names on the card under **SIM**. Use stock Messages to send to another machine's virtual number. See [Messaging Centre](#messaging-centre).

For data, make an internet account of the GPRS type with `frond` as its address under **Control panel → Connections → Internet accounts** and make it the preferred one. Services on the host are at `10.0.2.2`. For picture messages, add a WAP account with **Use Proxy** on, `10.0.2.5` as the address and `9201` as the port. Then open **Messaging accounts → MMS**, enter `http://10.0.2.5:8080/mms/` as the service centre address and pick that WAP account.

To sync Contacts, Calendar and Tasks, choose **Phone on** and set **Control panel → Connections → Cable** to **PC connect**, then click **Sync** in the top bar. Frond asks for a Sync Manager profile the first time. Pick a direction for each in **Sync settings**. The phone runs its own Remote sync and lists Frond there as a profile, which you can leave as it is.

- The result line says how many went each way. A change made on both sides is kept as a copy. If a sync stops halfway, run it again and it carries on without making copies. After the cable came off during a sync, the phone can take up to five minutes to answer again.
- Contacts map names, company, department, job title, web page, birthday, note, work and home addresses and up to seven phone numbers and e-mail addresses. Pictures, ring tones and further numbers stay on the phone. A birthday you clear in Sync Manager stays on the phone.
- Calendar maps timed and all-day entries, alarms, notes, locations, private entries and repeats a Palm can hold, with their exceptions. Entries over several days and other repeats stay on the phone, and the result line counts them. A reminder edited in Sync Manager turns into an appointment with no length on the phone. To-dos become tasks, with the to-do list as the category.
- Times are the same clock time on both sides, whatever time zone the phone is set to.

For PC Link files, choose **Phone on** and set **Control panel → Connections → Cable** to **PC connect**. Assign the machine a profile in **Sync settings**, then open **Sync Manager → Files → Browse phone** for that profile. Open C: for phone memory, D: for an inserted Memory Stick or Z: for ROM. Use **Send file**, **Save file**, **New folder** and **Delete**. If a name is already in use, choose **Replace**, **Keep both** or **Cancel**. Closing Files disconnects a cable that Files attached.

To install a program, set the Cable as for PC Link files and choose **Install…** in **Applications** with a `.sis` file for Symbian OS 6 or 7, UIQ ones above all. Frond shows the questions of the phone's own installer. Once you agree to replace a program, stopping at a later question can leave the old version removed. Check the phone before trying again. Start the program from the phone's **Applications**, and remove it with **Applications → Uninstall** there. Files queued in Sync Manager are installed after the next sync.

**Back up…** in **Storage** keeps everything on C: and the Memory Stick in the machine's sync profile. The phone restarts for it and again after, so choose from its Power menu when it's done. **Restore…** makes C: the same as a backup and puts its card files back, leaving newer files on the card. A backup only goes back on the same model. If a restore stops, the phone goes back to how it was before. The list of internet accounts and some settings stay in use, so they aren't in the backup, and the message names the files.

For infrared, select an infrared connection in Frond for each phone. Choose **Phone on** from the Power menu, then set **Control panel → Connections → Infrared** to **On**. On the sending phone, open a contact and choose **Contacts → Send as → Infrared**.

For Bluetooth, choose **Phone on** in the Power menu. In Frond, use **This Frond** for two machines on the same install or use a paired connection between installs. In the phone's **Control panel → Connections → Bluetooth**, turn Bluetooth on and select **Visible to other devices**. On the P800, set **Operation mode** to **Discoverable** on the **Settings** tab instead. Open **Devices** and tap **Add** to look for devices on the same virtual radio. To pair, tap one and enter the same passkey on both devices. To beam a contact, open it and choose **Contacts → Send as → Bluetooth**, then accept the connection on the receiving phone. After changing the virtual radio, turn Bluetooth off and on again in the phone. See [Connections between Fronds](#connections-between-fronds).

### Dell Axim X51v

Choose **Add machine → Dell Axim X51v** and pick the Dell A12 English SD flash image as an `.nb0` or a ZIP, Dell's A12 updater (R129272.EXE, its IMG or a ZIP holding the IMG), or a full Dell A04 Spanish disk dump made with FrondCeDump.

For other X51v images, turn on **Allow unsupported ROMs**. Some SD images omit the unused space at the end of the 40 MiB disk. Frond fills it in when the machine starts and leaves your file alone. The image must contain every partition in full.

The first start opens Windows Mobile setup. Follow screen alignment to Today. **Hard reset** rebuilds the internal DiskOnChip from the installed firmware and clears the machine's internal files and settings. The SD and CompactFlash cards keep their contents.

Assign an ActiveSync profile to install a CAB. Choose **Install…** in Applications to queue it, start USB ActiveSync and follow the installer in Windows Mobile. Frond provides card files, serial and infrared ports, Bluetooth and virtual Wi-Fi. Guest backup and restore are unavailable. 3D uses the Dell drivers. Demanding games can run slowly.

### HP iPAQ h4350

Build the DiskOnChip image from HP's Windows Mobile 2003 ROM 1.10.03 ENG in a Frond source checkout. The EXE needs `cabextract`. You can give the importer the extracted `dx11003u.nbf` in place of the EXE.

```sh
make ipaq-h4350-doc
python3 tools/ipaq-h4350-import.py SP28375.exe --doc-image h4350-public.raw
```

This image starts at the Windows Mobile kernel. To start through the original IPL and bootloader, supply both of your own dumps with `--ipl IPL --bootloader BDK0` and choose a new output file. The IPL can be a 1 KiB dump or the 8 KiB reset window. The BDK0 bootloader is 256 KiB.

In **Add machine → HP iPAQ h4350**, pick the generated file as **DiskOnChip image**. On Android, copy the generated file to the phone or tablet first. Follow Welcome, Align Screen and the rest of stock setup to reach Today. **Show keyboard** adds the thumb keys below the LCD. Fast is the default engine and Original follows the guest clock up to 398 MHz.

Save the machine to keep iPAQ File Store and the RAM files. With **Reset**, both survive. **Hard reset** starts setup again and keeps the contents of iPAQ File Store.

To use Wi-Fi, select **Virtual Wi-Fi** in Frond, then open **Start → iPAQ Wireless** in the guest and turn on WLAN. Choose **The Internet** and **Connect** when it finds the Frond access point. Services on the host are at `10.0.2.2` from the guest. Use **Bluetooth Manager** in Windows Mobile for Bluetooth discovery and serial links.

### HP iPAQ rx5915

Choose **Add machine → HP iPAQ rx5915** and pick the DSK1 dump of its ROM, made on the handheld with FrondCeDump or romdump. DSK3 is the root store with your own files, and Frond doesn't start from it. Follow the screen alignment and setup prompts. HP's Quick Launch opens at the end.

**Language** can put the parts Windows Mobile has in English in place of the ROM's own language. HP's own programs stay in the ROM's language. Choose it with the new machine or later in **Edit settings…**. A saved machine changes at its next hard reset.

The internal flash is 2 GB, and the machine's folder only takes the space that's in use. Save the machine to keep it. The rotate key turns the screen, and on Android **Follow the program** turns the phone with it.

Under **Connections**, turn on **Virtual Wi-Fi** or **Bluetooth**, then switch the radio on in **iPAQ Wireless** in the guest. The blue light between Power and Rotate is on while either radio is. Bluetooth can stay off after sleep. A soft reset brings it back.

**Location**, also under **Connections**, is where the GPS receiver is. **Manual position…** takes a latitude and longitude in decimal degrees. **Host location** on Linux reads gpsd running on the same computer, and **Phone location** on Android uses the phone's GPS and asks for permission the first time. **Off** has no satellites in view. The choice is saved with the machine.

ActiveSync works over the USB cable as on the [rx1950](#hp-ipaq-rx1950), in either mode of HP's **ActiveSync Mode** program.

### HP iPAQ 210

Choose **Add machine → HP iPAQ 210** and pick `HPImage.bin` from HP's stock Windows Mobile 6 update. Extract the file from the archive first. Frond builds the internal NAND from that one file. The first start can take several minutes. Follow the screen alignment prompts. Close Tips if it opens.

Save the machine to keep its RAM and internal storage. An exported machine includes its NAND, settings and cards. **Reset…** restarts Windows Mobile. **Hard reset** asks Windows Mobile to start a clean boot, which can erase programs, files and settings.

Under **Connections**, turn on **Virtual Wi-Fi** and join **Frond** in Windows Mobile. Turn on **Bluetooth** to beam to another machine. Under **USB**, choose **ActiveSync cable** to attach the virtual USB network cable. Click **ActiveSync** in the bar to sync with the machine's Sync Manager profile. In the guest's **USB to PC** settings, clear **Enable advanced network functionality** before using a serial route for the USB cable.

Under **USB dock**, choose a read-only flash drive image, keyboard, mouse or printer. Set the dock to **Off** before changing accessories. For a flash drive, open **Hard Disk** in Windows Mobile's File Explorer. **Save print output…** writes the bytes sent by the guest's printer driver. See [Storage cards](#storage-cards) for SD and CompactFlash.

### Microsoft Device Emulator

Choose **Add machine → Microsoft Device Emulator** and import a stock Microsoft SDK emulator ROM (.bin). If you have an SDK MSI, extract its image first. The firmware picker shows the OS, edition and screen size. It accepts Pocket PC 2003 SE, the four Windows Mobile 5 Pocket PC images (QVGA and VGA, with and without phone), Windows Mobile 6 Standard and Professional, and the supported 6.1, 6.1.4, 6.5 and 6.5.3 Classic and Professional images. Choose the RAM when you create the machine. **Image default** uses the size from the SDK profile. Windows Mobile 5 to 6.5.3 keep Storage in RAM, 32 MiB by default. **Storage** can make it 64 MiB with at least 128 MiB of RAM, or 128 MiB with 256 MiB, and the rest of the RAM is left for programs. Windows Mobile 5 needs 256 MiB of RAM for either. Like RAM, it's set when you create the machine. At 64 MiB of RAM these images only get about 2 MB of Storage.

With [Allow unsupported ROMs](#allow-unsupported-roms) on, it also takes other Windows CE 5 and 6 images built for the Device Emulator board, such as your own Platform Builder images. They're listed as **Other image** with their Windows CE version. When you create the machine, choose the **Screen** size and **Keys** (**Pocket PC** for touch, **Smartphone** for soft keys) along with the RAM, 64 MiB by default. A saved session keeps them. Storage shows only if the image has the WM5 and WM 6.x Storage setting.

Pocket PC and Windows Mobile Professional and Classic boot to Today. In Settings, use **Clock & Alarms** to set the time zone and **System → Screen → Align Screen** if taps need adjustment. Windows Mobile Standard boots to Home and uses the soft keys, five-way and number keys. Use its Settings to set the time zone.

- **Button bar** sets the keys under a Pocket PC screen. **Phone** follows the SDK skin, with App Launch 1 and 2, Talk and End round the five-way. **Four buttons** has the guest's Buttons 1 to 4 beside the five-way with the soft keys under them, and **Four buttons, soft keys below** has larger square keys with the soft keys in their own row. Their icons show what Windows Mobile 6 does with them at first: Start menu, rotate screen, context menu and OK/Close. Choose what each one does in the guest's **Settings → Buttons**.
- **Folder share** appears in the guest as **Storage Card**. On Android, use the import and export buttons to copy files between the shared folder and other apps. Use **Applications → Install…** to queue a compatible ARM CAB, then follow the installer in the guest.
- The **Advanced** group holds the **Network adapter**, **ActiveSync**, COM ports, **Infrared** and **Cellular radio**.
- **Network adapter** offers **CS8900** and **NE2000**. Pick the adapter your guest has a driver for. Frond supplies DHCP.
- **ActiveSync** uses **DMA** or **COM1**. Assign a profile in **Sync Manager** and start ActiveSync from the running bar. If you use COM1 for ActiveSync, leave that port free of other connections. Infrared uses COM3. Windows Mobile 6.1 Professional needs the [guest infrared setup](developer-reference.md#infrared-on-windows-mobile-61).
- **Cellular radio** uses COM1 on the Windows Mobile 6 through 6.5 phone images. Use `local` for the virtual radio and Messaging Centre, or the [port pair setting](developer-reference.md#cellular-radio) to connect a Frond peer. Compatible guests can call and send SMS. The stock images have no MMS client. Pocket PC 2003 SE, the 6.5.3 SDK images and the Windows Mobile 5 phone images (a built-in fake radio) have no supported radio driver.

A saved session keeps the image, RAM and emulated flash. Reopen it in Fast or Exact. The host folder and its files stay outside the session. Soft reset restarts the guest with its data. Hard reset runs the guest's clean boot. An active call or packet data connection disconnects on reopen.

### HP Jornada

Choose **Add machine** and pick the HP Jornada model and its firmware. The 720 and 728 take the same 32 MiB flash image as a raw file or MAME ZIP. Automatic detection chooses the 720, with 32 MiB of RAM. Choose the 728 for 64 MiB of RAM and a darker keyboard deck. The 820 takes the stock English Jornada 820 dump and has 16 MiB of RAM. All three run in Exact at Original speed.

From the command line, use `frond --device hp-jornada-720 IMAGE`, `frond --device hp-jornada-728 IMAGE` or `frond --device hp-jornada-820 IMAGE`.

Follow Windows CE Welcome. The 720 and 728 use a touchscreen for the calibration targets. The 820 uses the touchpad and its two buttons. A mouse moves the 820's pointer and left and right click work as they do on the deck.

Use **HP settings** in Windows CE to change brightness and contrast. Set the battery dimming delay under **Power Properties** → **Power Saving**.

The soft reset restarts Windows CE and keeps its files and settings. The hard reset clears RAM and returns to Welcome. A saved machine keeps its ROM, RAM and device state when reopened.

Under **Storage**, create or insert a CompactFlash image. Eject it to change write protection. The PC Card slot can take a modem or an Ethernet card while a CompactFlash image is still inserted. All three have a serial port, speaker and microphone. Use USB serial on the 720 and 728 or attach a USB mouse to the 820's USB host port.

The 820's external VGA output and PC Card ATA on all three are available in the board probes. The apps show the internal screen and use CompactFlash for storage images.

### HP 360LX

Choose **Add machine → HP 360LX** and pick your Windows CE 2.0 ROM. A raw `nk.bin` is 9,471,656 bytes. To dump your own handheld, run Gadgetoid's romdump on the HP and save the full 32 MiB dump to CompactFlash. Frond imports the full dump if the rest after the ROM is erased. The same Windows CE 2.0 image is used in the 320LX and 360LX. [ROM dump notes](https://github.com/Gadgetoid/sh3-emu/blob/f9c35750d57b68c65bed8944481be23a9388eda3/docs/machines/hp-320lx.md#L18)

Follow the Handheld PC Setup Wizard. Tap each of the five calibration targets, accept the calibration and finish the time and owner setup. The default engine is **Fast**. **Exact** uses the SH-3 interpreter. **Show keyboard** puts the US keyboard below the LCD. US and French AZERTY host keyboards can type on the US guest keyboard.

Use **Power** or Fn+Space to suspend in Windows CE. Press **Power** or Space to wake. The running controls also have **Backlight** and two contrast buttons.

A saved session keeps the firmware and the RAM where Windows CE stores its files, installed apps and settings. Opening it boots Windows CE with that RAM. A soft reset keeps the RAM and a hard reset clears it and starts the Setup Wizard again.

Under **Storage**, insert or create a CompactFlash image. Turn on **Use PC Card adapter** to move it from the built-in CF slot to the PC Card slot while the image is ejected. The PC Card adapter, the PC Card modem and PC Card Ethernet share one slot. Use Explorer in Windows CE to open files on the card.

- For serial dial-up, choose **Dial-up modem** under **Connections → Serial port**, then use **Remote Networking** in Windows CE with **Hayes Compatible on COM1**. Terminal uses the same COM1 connection. For the PC Card modem, turn on **Connections → PC Card modem** and select **Frond-PC_Card_Modem** in Remote Networking.
- **PC Card Ethernet** needs Microsoft's Ethernet files for Windows CE 2.0 (the SH3 folder: arp.dll, dhcp.dll, ndis.dll, ne2000.dll and network.cpl), which aren't in the ROM. Copy them to a CompactFlash card, then in Explorer turn on **View → Options → Show all files**, copy them into \Windows and soft reset. Turn on **PC Card Ethernet** and press OK in the IP Settings window that opens the first time. Windows CE gets 10.0.2.15 from Frond's network.
- To print, set **Connections → Infrared** or **Serial port** to **Printer**. In Pocket Word choose **File → Print**, with Port **Infrared**, **Serial @ 57600** or **Serial @ 9600**. Windows CE prints PCL, so use **Save raw file** and send the file to a PCL printer. See [Printing over infrared](#printing-over-infrared).
- For infrared file transfer, connect two Fronds over infrared. In Explorer choose **File → Send To → Infrared Recipient**, and choose **File → Receive** on the receiving handheld.
- **PC Link** can start the Windows CE serial or infrared connection. The guest reaches the first PPP negotiation with the legacy SynCE handshake. File sync still needs the legacy Linux SynCE stack and has yet to be verified. Infrared modem calls also remain unverified, so **Mobile phone** is greyed under Infrared.

### Nokia N800 and N810

Run `python3 tools/nokia-n8x0-import.py FIRMWARE MACHINE-FOLDER` on the stock RX-34 or RX-44 Diablo combined update. In **Add machine**, choose the matching Nokia and open `onenand.bin` from the folder the importer creates.

Both have the directional pad, Back, Menu and Home. The N810 also has a slide keyboard. The N800 takes two SD cards. The N810 uses the first slot for its removable miniSD and the second for its 2 GB internal storage. **USB cable** connects the virtual host to Diablo’s USB mass-storage gadget. **USB host** connects a read-only flash drive image, keyboard or mouse to Diablo. Disconnect one USB mode before using the other.

Under **Display**, set temperature in degrees Celsius on the N800 and N810, light on the N810 and N900, and tilt and proximity on the N900.

### Nokia N900

The N900 runs on Linux with EGL and OpenGL ES or on Android. Prepare it on Linux from Nokia’s RX-51 PR1.3 combined image and PR1.2 Vanilla eMMC image. The graphics step builds Frond’s guest EGL and GLES libraries and adds the Ubuntu Jaunty armel fbdev 0.4.0-4 driver. Extract `fbdev_drv.so` from the [armel driver package](https://old-releases.ubuntu.com/ubuntu/pool/main/x/xserver-xorg-video-fbdev/xserver-xorg-video-fbdev_0.4.0-4_armel.deb). The build needs an Arm EABI compiler, the EGL, GLES and X11 development headers, fakeroot, ubi-reader and the UBIFS tools.

```sh
tools/nokia-n900-import.py PR1.3-COMBINED PR1.2-VANILLA stock-n900
tools/nokia-n900-graphics.sh stock-n900 fbdev_drv.so graphics-n900
out/frond --prepare-n900 "$PWD/Nokia N900" graphics-n900/onenand.bin
```

With the Debian package, use `/usr/lib/frond/frond-core` in place of `out/frond`. On desktop, use **Import machine** on the prepared machine folder. For Android, make a ZIP containing the prepared machine’s `.frond` file named `session.frond`, `nand.frondnand` and `sd2.frondsd`. Import the ZIP from the machine list. Keep it private, like the original firmware.

The N900 starts in Exact. Use **Show keyboard** to move the slide. A hardware keyboard uses F4 and F5 for volume, F6 for half-press focus, F7 for the full press and F10 for power. Open the lens cover in the machine controls. Choose a Frond camera source or use the test pattern. Maemo apps can receive camera frames through V4L2. The stock Camera app currently fails to save photos. Find applications, backups and files in Maemo’s Application manager, Backup and File Manager. After a long graphics session fills the saved graphics history, a save keeps the storage but not the running state, so the N900 starts again when you open it. Save open work in Maemo first. **Hard reset** starts a fresh graphics session with the same storage. Maemo runs without a SIM. Cellular calls and SMS, internal GPS, TV-out and DSP video are greyed out. The virtual USB cable runs at full speed. Supply a WAV file for FM reception. FM transmission and consumer infrared have no host connection.

### Nokia 9210

To pack a stock update, run `python3 tools/nokia-9210-import.py 9210 CORE PPM 9210.bin` with the core and matching language pack. For a 9210i, use `9210i` and `9210i.bin`. Choose a new output filename.

In **Import firmware**, choose **Nokia 9210** or **Nokia 9210i** and select the packed NOR image for that model. It includes the language pack. On first start, let the phone prepare drive C: and follow the setup prompts. Use the command keys to the right of the display to accept each screen.

Use **Close lid** and **Open lid** to change keyboards. On a PC keyboard, use F1 to F8 for the application keys and F9 for Help. With the English layout, Shift and the full stop key type an apostrophe, and Shift and the plus key type a minus sign.

With the serial port off, choose **Files…** to browse C:, copy files to the computer, send new files or delete a file. Use a new name if a file already exists. Manage folders on the phone.

The stock updates lack the factory data for the cover phone. The cover shows **Contact service**. You can use the organiser with the lid open. Calls, texts and PC Suite sync are unavailable.

### Nokia 9300

In **Import firmware**, choose **Nokia 9300**, **Nokia 9300i** or **Nokia 9500**, or use **Detect** with the stock core. The 9300 uses version 05.22. The 9300i and 9500 use 06.27, with a different flash set for each model. Choose the **Language pack** and **User disk** from the same flash set and import it. On first start, follow the phone’s city, date and contact prompts.

Use **Close lid** and **Open lid** to switch between the cover keypad and the inner keyboard. The MMC slot takes cards from 32 MiB to 2 GiB. Use the phone’s File manager to browse its storage and its own installer to open a compatible SIS file.

Assign a Sync Manager profile to the machine, attach the **USB cable** and choose **Sync** to exchange contacts, appointments and tasks. The phone can send and receive contacts over infrared and files over Bluetooth.

Open **Sync Manager → Files** to copy files between the profile and the phone, create folders or delete individual files. The phone hides some files. Use its File manager to delete folders.

On the 9300i and 9500, use the phone’s wireless LAN settings to find and join **Frond**. In the 9300i browser, choose **Easy WLAN** and then **Frond**. On the 9500, close the lid and open **Camera** from the phone’s menu to take a photo. Frond’s **Camera** setting picks the picture source. Preview and JPEG photos work, and video recording remains unavailable because it needs the phone’s separate DSP path.

### Nokia E90

In **Import firmware**, choose **Nokia E90** and pick the core, language pack and user disk of firmware 300.34.84 or 400.34.93, in any order. All three have to be from the same version. On first start, pick a country and city, then set the date and time.

**Close lid** and **Open lid** switch between the cover screen with its keypad and the inner screen with its keyboard. On a hardware keyboard F1 to F8 are the application keys, Page Up and Page Down the soft keys beside the screen, Insert the middle of the directional pad, Home and End the call keys and F10 power. Closed, F1 and F2 are the soft keys.

### Nokia 770

Run `python3 tools/nokia-770-import.py FIRMWARE MACHINE-FOLDER` on the stock Nokia 770 Maemo 2.2 combined update. In **Add machine → Nokia 770**, choose the `nand.bin` in the folder the importer creates.

Frond saves the internal storage and card files with the machine. A live save reopens where you left off. If a host link or audio decoder was active during the save, Maemo starts from the saved storage. **Hard reset** restarts the tablet from power off and keeps files and settings. The buttons to the left of the screen are the directional pad, Back, Menu and Home. On a hardware keyboard, Escape is Back, F4 and F5 are Menu and Home, F6 is Full screen, F7 and F8 are Zoom in and Zoom out, and F10 is Power. The card slot takes RS-MMC images. To reset Maemo’s settings, use **Restore original settings** in the guest Control panel. **USB cable** connects the virtual host to Maemo’s mass-storage gadget. Use Frond’s MMC tools to copy files.

### Nokia 9000 and 9000i

Choose the matching model in **Add machine** and select a stock 4 MiB PDA flash file. The 9000 Winter release and the 9000i Lizzy 6.6.3 Spanish release have been tested. On desktop or in the standalone runner, you can also select the .001 file from the original update. Keep the .002 and .003 files beside it with the same base name.

On a new machine with a blank user disk, hold **Shift+Esc+F** during boot, choose **Format** and follow the stock setup after the reboot. Formatting clears the user disk. The 9000 and 9000i keep files on their internal flash.

Use the lid button to switch between the GEOS keyboard and cover keypad. In the standalone runner, press **F11**.

On the cover, use the left soft key to open the phone menu, the arrows to move and the right soft key to go back. Choose **Dialled**, **Received** or **Missed**, then press **Call** to dial the displayed number. **ABC** shows help. The cover keeps its recent calls with the machine. To try a call locally, choose **Frond test phone** under **Phone peer** in the machine settings and dial `12025550102` from the cover.

Enter a number on the cover, open **Menu → Phone book** and choose **Save**. To delete a saved number, select it, press **Clear** and confirm. **Messages** shows recent incoming texts. Use the arrows to change messages and **More** to read the next part. **Ring** switches the ringtone on or off. The phone book and messages stay with the machine.

The virtual SIM starts with PIN `1234`. Frond saves the PIN with the machine, so use a test PIN. The SIM number list comes from the cover phone book. If the virtual SIM locks, open **Menu → SIM** on the cover, enter the PIN and choose **OK**. For a PUK request, enter `12345678`, choose **OK**, then enter a new PIN and choose **OK**.

To send a local fax, open **Fax → Write fax**, add a recipient and press **Send**. Sent and received pages appear under **Messaging Centre → Faxes**. To receive a local test fax in the standalone runner, launch it with `--nokia-fax-input PAGE.g3` and answer the fax on the Communicator. Supply the raw Group 3 data for one page. The calls stay inside Frond.

Open the lid during a call to continue in Telephone.

For dial-up data, set **Network** to **Internet via host**. In stock Internet settings, define an access point with a dial-up number such as `2025550100` and leave the login script off. In WWW settings, choose and accept that access point before opening a page. On the Spanish 9000i keyboard, use the key labelled **Slash** in Frond to type a period for an IPv4 address.

On the desktop, assign the machine a profile in **Sync settings** and choose **Receive from phone** for Contacts. In **Sync Manager**, choose **Receive contacts**. On the Nokia, open **System → Contacts import/export**, choose **Cable** and export. You can cancel while Frond waits. Frond keeps existing contacts when the phone sends only part of the address book.

To export Contacts over the virtual cable, launch the standalone runner with `--pccom-contacts NEW.txt`. In **System → Contacts import/export**, choose **Cable** and export to the default `C:\NSERVER\CONTACTS.TXT`. To import Contacts on a separate run, launch with `--pccom-file CONTACTS.TXT` and choose **Import** using the same stock settings.

To print a Note, set Frond’s **Infrared** connection to **Printer**. In the stock Notes print dialog, open **Select printer**, choose the HP LaserJet 5MP and start the print. Use **Save raw file** to save the PostScript job.

Use **Battery** in machine settings to change the stock battery bars and toggle **Charging**.

### Nokia 9110 and 9110i

Choose the matching model in **Add machine** and select its stock 4 MiB PDA flash file. UK 6.08 for the 9110 and UK 7.04 for the 9110i have been tested. Frond creates the writable user disk when it adds the machine.

On a new machine with a blank user disk, hold **Shift+Tab+F** during boot, confirm the stock format prompt and follow setup after the reboot. The format erases the user disk. Only use the chord on a new machine or when you intend to clear its files.

Use the lid button to switch between the GEOS keyboard and the cover keypad. On the standalone runner, press **F11**. A saved machine reopens with its lid in the same position. You can switch between **Fast** and **Exact** in the machine settings.

Enter a number on the cover, open **Menu → Phone book** and choose **Save**. To delete a saved number, select it, press **Clear** and confirm. **Messages** shows recent incoming texts. Use the arrows to change messages and **More** to read the next part. **Ring** switches the ringtone on or off. The phone book and messages stay with the machine.

The virtual SIM starts with PIN `1234`. Frond saves the PIN with the machine, so use a test PIN. The SIM holds up to 20 contacts separately from the cover phone book. If the virtual SIM locks, open **Menu → SIM** on the cover, enter the PIN and choose **OK**. For a PUK request, enter `12345678`, choose **OK**, then enter a new PIN and choose **OK**.

To use a memory card, choose a raw **MMC image** when adding the machine. On the standalone runner, pass it with `--sd` when starting a new machine. Frond copies the image, attaches it as drive A: and keeps the card with that machine. To change cards later, stop the machine and choose **Change MMC…** or **Remove MMC…** from its menu. Frond saves the outgoing card as a raw image before changing the machine. The next start is a cold boot.

To connect over infrared, choose a connection or endpoint under **Infrared** in Frond. On the receiving Communicator, open **System → Infrared activation** and choose **Activate**. To send a business card from stock GEOS, open **SMS → Business cards**, open the card and choose **Transfer via IR**. Stock UK 6.08 and UK 7.04 both sent and received a business card in testing. To send a Note, select it in **Notes → Own texts** and choose **Menu → Transfer via IR**. Received Notes appear in **Downloaded files**.

On the 9110, choose **Printer** under **Infrared** in Frond. In a stock Note, choose **Menu → Print → Printers**, select **HP LaserJet 5MP** and choose **Start**. Frond holds the raw print job for saving from its printer controls.

To connect the stock **Terminal** app to a local byte stream, start the standalone runner with `--nokia-terminal 2025550101 unix:/absolute/path/to/terminal.sock` or `--nokia-terminal 2025550101 tcp:12345`. Connect a local peer to the listener before dialling. In **Internet → Terminal → Define**, create an 8-bit connection with the same number and press **Connect**. The listener carries raw terminal bytes. Other numbers use the Internet dial-up path.

The standalone runner can expose the raw Nokia cable with `--serial pty`, `--serial unix:PATH`, `--serial tcp:PORT` or `--serial host:PATH`. The stock cable and infrared share one port. Select Cable in the stock app and use one raw connection or built-in PCCom operation at a time.

On the desktop, assign the machine a profile in **Sync settings** and choose **Receive from phone** for Contacts. Leave the phone at the Desk with the cable free. In **Sync Manager**, choose **Receive contacts**. Frond starts PC Suite on the phone. The phone book needs at least one entry.

To export Contacts, open a saved machine at the Desk with `frond SESSION --pccom-contacts NEW.txt`. Leave the cable free. Frond starts PC Suite on the phone and saves a new text file once the received card count matches the phone’s count. Use a phone book with at least one entry.

To install an add-on by cable in the standalone runner, pass its package description and payload files with one `--pccom-file` option per file. For example, run `frond PDA_FLASH --pccom-file pickapic.ins --pccom-file pickapic.geo`. On the Communicator, open **System → Install/Remove software**, select **Cable** in Settings and press **Install**. Choose the package and press **Install** again.

On desktop and Android choose **Back up over PC Link…**. To restore, choose **Restore over PC Link…** and confirm the replacement. On the 9110 and 9110i, start without an MMC before restoring.

In the standalone runner, start a backup with `--pccom-backup NEW.zip`. Open **System → Backup/Restore**, choose **Cable** and keep the default backup directory. Choose what to back up, then press **Backup** and confirm. Frond writes the ZIP when stock reports completion. To restore, launch with `--pccom-restore BACKUP.zip`, choose **Restore** on the Communicator and follow its prompts. Existing guest files with the same name can be overwritten. Frond leaves the ZIP unchanged and lets you save the machine once stock reports that restore is complete. If the transfer is interrupted, quit and reopen the pre-restore session. Cable backup and restore were tested with UK 6.08 and UK 7.04.

For dial-up data, set **Network** to **Internet via host** in Frond. In GEOS, create an Internet access point with a dial-up number such as `2025550100` and leave the login script off. Select that access point when opening a page in WWW. Frond answers the emulated modem and connects through the host. Set **Network** to **Disabled** to drop the connection. Stock WWW loaded a local HTTP page on UK 6.08 and UK 7.04. On both versions, stock Mail fetched and opened a message from a local POP3 mailbox and hung up.

In the Communicator, open **Fax → Write fax**, add a recipient and press **Send**. On a saved machine, open **Faxes** in the Messaging Centre to open or save the completed TIFF pages. The standalone runner can put the pages in another folder with `--nokia-fax-output /absolute/path/to/faxes`. The call stays inside Frond.

To try calls and short text messages, set **Phone peer** to **Frond test phone** in the machine's connection settings and start the machine. Call or send a message to `+12025550102` in GEOS. The peer runs inside Frond and answers calls and replies to short messages. Call audio is unavailable.

On the 9000 and 9110 families, Sync Manager only receives Contacts. It leaves the phone book unchanged. PC Suite exports have no permanent card IDs. Frond skips identical cards and asks about possible matches. Frond reads Western European text in Latin-1 and counts cards with unrecognised characters as unsupported. A card with a changed name and number may appear as a new contact.

### Sharp Zaurus SL-5500

Choose **Add machine → Sharp Zaurus SL-5500** and select the complete 16 MiB `OSPACK` NOR image. On the first start, wait for Sharp’s reset to finish, then press **On/Off**. Tap the Welcome screen and follow Qtopia’s calibration, time, owner and security screens.

Use **Show keyboard** in Display settings to slide the cover down and reveal the QWERTY keys. Hold **Menu** to switch the front light.

For PC Link on stock 3.10, open **Settings → PC Link** in Qtopia, choose **USB – TCP/IP (advanced)** and tap **OK**. Allow about 50 guest seconds for the stock service to start, then choose **PC Link…** in Frond to copy files to or from **Main_Memory**.

The SL-5500 stores its home files in a RAM disk. Saving the machine keeps those files. **Hard reset** clears them and starts setup again. SD and CompactFlash files stay on their cards.

### Sharp Zaurus SL-B500

Extract the Japanese SL-B500 1.50 or English SL-5600 1.32 E card updater to a directory containing `zImage.bin`, `initrd.bin` and `mversion.bin`. Build a raw NAND image with spare bytes. For the Japanese updater, run

```sh
python3 tools/create-zaurus-nand.py --model SL-B500 --updater-dir updater --output sl-b500.nand
```

For the English updater, use `--model SL-5600` and give the image its own output name. In **Add machine → Sharp**, choose **SL-B500** and pick the prepared image under **NAND backup**. The first boot prepares home storage before Qtopia setup. Leave the machine running through the Sharp and Zaurus wait screens.

The machine folder keeps the NAND and saved state. **Hard reset** restores the stock internal home files. The SD and CompactFlash cards stay with the machine.

Set **PC Link → USB (TCP/IP)** in Qtopia and open **PC Link…** in Frond. It shows **Main Memory** and the SD and CF cards that Qtopia has mounted. **Start in update mode** is unavailable.

### Sharp Zaurus SL-C3000

Choose **Add machine → Sharp Zaurus SL-C3000**. Pick an SL-C3000 `SYSTC300.DBK` backup or raw NAND dump with spare bytes, and supply the internal disk. Frond keeps its own copies of these images.

- On desktop, choose **Use an existing CF image** for a raw disk image. To build an image, choose **Create a CF image**, pick the matching Sharp HDD1 archive and set **Capacity** from 4 to 32 GB. The archive needs its embedded factory seed. The image is sparse and takes more host space as sectors are written.
- On Android, choose **Create from HDD1 archive** and pick the archive, or **Import a CF image** and pick an **Existing CF image**, like one made by the desktop builder or `frond --zaurus-cf`.
- **CS0 boot PROM** is optional. With an existing CF image, supplying a CS0 dump boots through it. For a new CF image, the builder uses a CS0 dump to fill the empty stock LC Fonts. Without one it fills them with look-alike fonts, so the machine still boots straight into the kernel.

New machines start on **Fast**, the JIT. Choose **Exact** for the interpreter. On the first boot, follow Qtopia’s touchscreen, date and owner setup. A fresh start can take several minutes. Sharp 1.01 NAND backups from Conics, TRIsoft and an original SL-C3000 have reached setup. A reconstructed Sharp 1.11 image has reached touchscreen setup in Exact. The TRIsoft English backup can be restored through Qtopia’s **Backup/Restore** from `Backup_Files` at the root of a partitioned FAT16 SD image. An OpenZaurus kernel also needs its matching root filesystem.

#### SL-C700, SL-C750, SL-C760 and SL-C860

Choose the model under **Add machine → Sharp** and pick its DBK backup or raw NAND with spare bytes. On first boot, follow the Qtopia setup on screen. The machine folder keeps the NAND, saved state and any inserted card images together.

Set **PC Link → USB (TCP/IP)** in Qtopia. Open **PC Link…** on Linux, macOS or Android to copy files to and from **Main Memory** and any SD or CF cards Qtopia has mounted. Use **Applications** to queue an IPK on an ejected SD or CF card, then insert it and open the package in Qtopia. Use Qtopia's **Backup/Restore** with a card.

**Start in update mode…** opens Sharp's maintenance menu when the backup includes it. The CF camera and Intellisync are greyed out.

On the SL-C860, insert an SD or CF card. In Qtopia, open **Settings**, **PC Link**, choose **Storage** and the card, then tap **OK**. In Frond, choose **Read first sector** under **USB cable** to check the connection.
#### SL-A300

Choose **SL-A300** under **Add machine → Sharp** and select `all.nb0` from Sharp's 1.10, 1.20 or 1.50 updater. The NOR includes the bootloader. Stock 1.50 opens Japanese Qtopia. Tap the welcome screen and the five calibration targets, then confirm the date and time, owner and security pages.

Sessions save the NOR and RAM. The SD slot is built in and the CF slot is on the optional backpack. To copy files, open **PC Link…** under Storage on desktop or **More** on Android and choose **Main Memory**.

#### SL-C1000, SL-C3100 and SL-C3200

Choose the model under **Add machine → Sharp**, then pick its Sharp DBK or a raw NAND image with spare bytes. The SL-C1000 needs only the NAND. For the SL-C3100 and SL-C3200, supply a raw internal CF image or choose **Create a CF image** and give Frond the model's Sharp HDD1 archive or TRIsoft SYSPART ZIP. The stock sizes are 4 GB and 6 GB respectively.

An 8 MiB CS0 dump provides the original LC Fonts. Without it, the SL-C3000 CF builder fills the empty LC Font files with look-alike fonts, and the SL-C1000, SL-C3100 and SL-C3200 get them too. They have the same sizes and the same Japanese character set (JIS X 0208), drawn from M+ BITMAP FONTS at 10 px, Shinonome at 12 px and Noto Sans CJK JP from 16 to 36 px.

To copy files with the SL-C1000, mount an SD or external CF card in Qtopia and open **PC Link…** under Storage on Linux or macOS, or under **More** on Android. Choose the card's folder. The SL-C3100 and SL-C3200 use **Internal Disk** in PC Link, as the SL-C3000 does.

For an SL-C3100 with no NAND backup, extract Sharp's 1.02 card updater with an archive tool. Use its `zImage.bin`, `initrd.bin` and `mversion.bin` to make NAND and its `hdimage1.tgz` to make the internal disk. Use working copies. The first boot initialises the home partition and the factory disk folders.

```sh
python3 tools/create-zaurus-nand.py --updater-dir sharp-update --output c3100.nand
mkdir c3100
out/frond --zaurus-cf --device sharp-zaurus-sl-c3100 --hdd1 sharp-update/hdimage1.tgz --output c3100/microdrive.img
out/frond c3100.nand --device sharp-zaurus-sl-c3100 --work-folder c3100 --microdrive c3100/microdrive.img \
    --microdrive-writable --zaurus-factory-reset
```

After setup, enter `save-session c3100/c3100.frond` at the core prompt. Reopen that file or import the complete `c3100` folder.

#### Update mode

Choose **Start in update mode…** beside Reset (the Machine menu on desktop, ⋮ on Android). It shows Sharp's own Maintenance Menu. From there you can install Sharp's updaters or Cacko from an SD or CF card. The action is greyed out when the NAND has no update mode. A NAND made from Sharp's card updater has none. To add it, give Frond a DBK of the same model: `out/frond --zaurus-maintenance --nand c3100.nand --dbk SYSTC310.DBK --output c3100-update.nand`, or `--maintenance-dbk` with `tools/create-zaurus-nand.py`.

#### Controls

Use **Display → Lid** on desktop or **More → Settings → Display** on Android. Open shows the clamshell keyboard. Folded portrait shows the side roller, OK and Cancel. The bezel icons work by touch. **Battery door locked** is under Display on desktop and the Battery tab on Android.

Type with the host keyboard or tap the drawn keys. Alt is Fn, and F1 through F4 are Calendar, Address Book, Mail and Menu. F6 is Home. F10 is Power. In the stand-alone core and on Android with a hardware keyboard, F11 opens or closes the lid and F12 toggles the fold. On desktop, F11 is full screen and F12 is Screenshot.

Under Audio, plug in headphones or the **CE-RH2 remote**. The remote’s buttons appear when it is attached. Enable **Microphone** while running to let guest apps record. Reset and reopening disarm the microphone. **Low-latency audio** uses a shorter playback queue. Early Audio is unavailable on this model.

#### Storage and connections

- The internal CF, external CF and SD/MMC slot are separate. The SL-C1000 has no internal CF. Unmount a removable card in Qtopia before ejecting it from Storage. Change the SD or MMC card type with the slot empty. **Files…** edits FAT12 or FAT16 on an ejected card. You can export other filesystems as raw images.
- To install an IPK, eject a writable card, queue the file under **Applications** and reinsert the card. Open **Add/Remove Software** in Qtopia to install it.
- Save and stop before you duplicate or export a machine. A copy includes its private internal CF and removable cards. After an interrupted save, open the original machine and save it again before exporting. **Save a copy…** while running and **Hard reset** are unavailable.
- In Storage, use the external CF slot for a **Billionton BIL-10BT Ethernet** or **D-Link DCF-660W Wi-Fi** card. Eject it before inserting an external CF disk. Use Qtopia’s Network settings for the corresponding LAN or wireless connection.
- Under Infrared in **Connections**, choose a connection for beaming or **Mobile phone** for dial-up. On the Zaurus, use Qtopia’s **IrDA – PPP** service to dial.
- In Storage, **USB flash drive → Insert image…** plugs in a read-only raw USB disk. Eject it to use the Zaurus’s USB device cable. USB keyboards and mice are unavailable.
- Open **Connections → USB** on desktop or **More → Connections → USB cable** on Android. Choose **Read first sector** to read the first sector of the volume selected in Qtopia and write the result to the emulator log. Nothing is mounted. **PC Link cable** connects the stock USB TCP/IP link for testing. Select **Off** to disconnect before opening the file browser.
- To copy files through PC Link, set **PC Link → USB (TCP/IP)** in Qtopia. Open **Storage → Internal CF → PC Link…** on Linux or macOS, or **More → PC Link…** on Android. Use the file pickers to copy to or from the Internal Disk. A send refuses an existing filename. Close the browser to disconnect. On Android in Fast, audio pauses until you close it. The Windows file browser and Intellisync data sync are unavailable.

For a command line boot from stock NAND and a raw internal CF image, run the core (`out/frond` from a source build or `/usr/lib/frond/frond-core` in the Debian package).

```sh
out/frond SYSTC300.DBK --device sharp-zaurus-sl-c3000 --microdrive microdrive.img
```

Add `--spitz-prom cs0.bin` to boot through a CS0 dump. The core opens the internal image read-only by default. Pass `--microdrive-writable` with a working copy to keep disk writes. Use `--cf` for a raw image in the external CF slot and `--mmc` with `--sd` for a legacy MMC image. See the [developer reference](developer-reference.md#command-line) for USB probes and command line options.

### Sharp Zaurus SL-6000L

In **Add machine**, choose **Sharp Zaurus SL-6000L** and select the NAND backup. Use `SYST0006.DBK` from the stock English 1.12 E backup or a raw NAND image with spare bytes for this model.

If stock setup puts the machine to sleep, hold Power for about three guest seconds and give Qtopia time to redraw. Type with the host keyboard or tap the drawn keys. F1 through F4 open Calendar, Address Book, Menu and Mail. F8 is Record, F9 is cradle Sync and F10 is Power.

This command starts the stand-alone core with the stock backup.

```sh
out/frond SYST0006.DBK --device sharp-zaurus-sl-6000l
```

Choose **Virtual Wi-Fi** under **Network**. In the Zaurus Network settings, add a Wireless LAN service for the open network **Frond** and leave DHCP on.

For **PC Link**, open the Zaurus PC Link settings and choose **USB – TCP/IP (advanced)**. PC Link in Frond gives you access to mounted cards. You can attach the expansion jacket and import its CompactFlash image in the machine's storage controls.

## Back up and restore machines

Save and stop your machines. Choose **Back up machines…** from the File menu on desktop or the ⋮ menu on Android. Pick a new ZIP file. Frond includes saved machines it can open, their portable settings and the cards in their slots. A linked card returned to the drawer is included as an independent copy. Frond skips unsaved machines and saves from incompatible versions.

Keep the ZIP private. It can contain firmware and personal data. Keep separate copies of unused cards, sync profiles and files outside the machines. Use **Export settings…** for app preferences.

Choose **Restore machines…** and open the ZIP on either platform. Frond adds new copies and gives them free names. Existing machines stay as they are. If a machine fails to restore, the ones already restored stay in the list. Android needs temporary space for the ZIP as well as the restored machines.

## Running a machine

On Linux the window shows the running machine's controls instead of the list, and the title is its name. Double-click a row, press Enter or click **Start** to start it.

- **Save** (Ctrl+S) saves the machine. **Save a copy…** writes a separate snapshot and leaves the machine as it is.
- **Save and stop** saves and goes back to the list. Closing the window saves too, and the next launch resumes the last machine if **Resume last machine on startup** is on (File → Settings…). On Android, leaving the machine saves it.
- In Frond's **Settings**, set **Autosave** to every 1, 5, 10 or 30 minutes. It starts off. Each save updates the current machine. Frond skips a turn while busy, for example during sync. On Android the timer runs in the foreground. If an autosave fails, Frond tells you and stops the timer for that session. Save manually before closing.
- **Share clipboard text with 68k Palms** and **Share clipboard text with the Palm T|X** are separate and off by default. The T|X setting covers Copy, Cut and Paste in standard text fields on the stock ROM. Turn sharing on in Frond's **Settings** before starting a machine. While its window has focus, apps on that Palm can read and replace your computer's or phone's clipboard text. Use this only with apps you trust. Sharing is limited to text that fits the Western Palm character set and 1,000 Palm bytes. Frond keeps this choice on the host when you export settings.
- In Settings choose **Save FrondClipboard.exe…**, copy it to the iPAQ h4350, Dell Axim X51v or iPAQ 210 and turn on sharing for that model before starting it. Sharing is off by default and lets any guest app access clipboard text while focused. Open the helper for each transfer and choose **Yes** to send text to the host or **No** to bring it into the guest.
- **Emulator log** shows the core's messages. It has a Copy button.
- **Force stop…** shows up if the emulator stops answering (Linux only). It stops without saving.
- **Rotate** turns the view, and the button bar stays under the screen.

### Android bar, menu and sheets

On Android the controls sit in a bar along the top of the running machine. Taps outside it go to the device, and the machine keeps running while a menu or sheet is open.

- The bar has back (saves and leaves), the machine's name and engine, then Applications, Storage, Sound, Power and the ⋮ menu. Storage shows the card's state (in, out, ejected or none) on devices with a slot. Power is there on every machine (not on the de-NVFS E2 firmware, which ignores it) and presses the machine's power key. The keyboard button shows when the infrared keyboard is attached.
- ⋮ lists Hold (TG50, NX60, NX70V, NX73V, NX80V, NZ90, TJ25, TJ27, TJ35 and TJ37, greyed out on the LifeDrive), Press the rotate button (LifeDrive), Infrared keyboard, Microphone and Network with their state, then Display…, Connections… and Screenshot, then Hide bar, Save a copy… and Emulator log, then Reset and Hard reset…. Rows the device doesn't have are left out, and ones it has but Frond doesn't run yet are greyed out with the reason. Screenshot saves a PNG of the Palm to Pictures/Frond.
- Applications, Storage, Display and Connections open as a sheet over the bottom of the screen, or at the side in landscape, so the screen stays in view. Tap outside it or press back to close it. Files… opens full screen.
- Display is one list with Display, Audio, Game controller, Battery and Speed headings (Rotate is in Display). Engine in Speed is greyed: it applies at the next start. Connections has infrared, Bluetooth, serial, USB HotSync, the Dana's USB port and Wi-Fi, the debugger and HotSync.
- Hide bar leaves a small handle at the top edge. Tap it or swipe down on it to bring the bar back. Whether the bar shows is remembered for each machine. In landscape the bar is shorter.
- ⋮ → Touch controls hides or shows the bar, its handle, the keyboard button, the jog panels and the drawn keyboards for this machine. With them hidden, Back shows the bar and Back again hides it.
- Top bar (in Edit settings and the Display sheet) is Auto-hide or Own space. Auto-hide puts the bar over the screen and hides it after a few seconds without a touch. Own space moves the screen down to leave room for it, in portrait and landscape. With little room left, the bar goes over the Palm instead.

### Linux bar and panels

On Linux the bar sits at the top of Frond's window while a machine runs, above a Machine menu with the same rows as ⋮ on Android plus Full screen, Save and Save and stop (Hard reset… is red). The device is inside Frond's window under the bar (on X11, and on Wayland through XWayland). The Machine menu lists them with their keys: Applications, Storage, Settings and Connections open as a panel at the right of the Palm and the window grows to the right, so the Palm keeps its size. Size is in the same units as the rest of the window, so it follows the screen's scale. Hide bar leaves a thin strip with a tab at the top, and the choice is remembered for each machine. The Machine menu shows each row's keys. Settings has Size (the same list as in Edit settings), Smooth pixels, Show keyboard and Jog controls (where available) and Speed, which change while the device runs. Engine shows beside Speed and is chosen when the machine starts. Rumble or Vibrate is there too where the device has it, and changes while the device runs. Model (Revo Plus) and Low-latency audio are there as well and apply at the next start. A click on the device gives it the keys and a click in a panel takes them back, wherever the pointer is when you type; switching to another window and back keeps the choice. If the device's window can't be embedded, it stays in its own window, with the bar and the panels in Frond's window. Ctrl+1 to Ctrl+4 open and close them, and so does the bar button or the panel's ✕.

F11 or the Full screen row in the Machine menu fills the screen. The bar hides after 3 seconds and comes back when the pointer touches the top edge. Panels open over the device instead of widening the window.

Shortcuts work in the device window and in Frond's: Ctrl+S Save, Ctrl+Shift+S Save a copy, Ctrl+W Save and stop, Ctrl+I Install, Ctrl+M Sound, Ctrl+B Hide bar, Ctrl+L Emulator log, Ctrl+R Reset, F12 Screenshot, Ctrl+Q Quit. With the infrared keyboard attached, and on a Dana while it has the keys, the Ctrl keys go to the device and only F11 and F12 still come back to Frond.

- Applications lists the installed apps, each with Launch, Export and Delete. Double-click launches. Dropping PRC and PDB files on the window installs them.
- Storage has the card controls below. Settings also has Contrast (the grey 68k Palms and Dana), Sound, Microphone and Rotate (not on the 68k Palms, Dana and Revo, which leave out the rows they don't have). Connections has infrared beaming, Bluetooth, serial, USB HotSync, the Dana's USB port and Wi-Fi, HotSync and Pair with another Frond…, which opens Connections.

### Apps

Under Applications (the Linux panel or the Android sheet):

- **Install…** takes PRC and PDB files (several on Linux and Android), once Palm OS has started. As after a HotSync, an app installed while the launcher shows appears in it at once, and the app in front stays.
- **Launch** and **Export** on an app's row start it or write its database as a ZIP. **Delete** asks first, then removes the app and the databases with its creator. Palm OS refuses the app that is open or one in ROM, and leaves its data.
- **Other…** takes any database name, to launch or export it. Use it for an open system database, like `Shim Logs`, that stops the full export.
- **Export all…** writes a ZIP of everything in RAM, other apps and your data included.
- **Back up…** and **Restore…** under Storage → Internal are in [Files](#files).

Close Palm dialogs first if an install or export can't get through.

On the iPAQs, **Install…** copies files to the top folder of a FAT16 SD card. With one CAB selected, Windows Mobile opens its installer when the card goes back in. Accept the publisher prompt on the emulated screen and finish the install there. If the installer does not open, or you picked several files, open Storage Card in File Explorer and tap the CAB. On the rx1950, rx5915 and iPAQ 210, **Refresh** in Applications reads the installed programs over ActiveSync. Use Files under Storage to copy files off the card.

### FrondBench

FrondBench times four tests on a Palm OS device and shows the numbers, so Frond's speed can be checked against real devices. On the desktop, Help > FrondBench has **Install on this device**, which puts it on the running device like any other app, and **Save FrondBench.prc…**, which writes the file for a real Palm. On Android, Save FrondBench.prc… is in About. To put it on a running machine, save it and use Install… in the Applications sheet. The results go to a Memo (Memos on the T|X, T5, LifeDrive and Treo), so a HotSync brings them to your computer.

On a real device:

1. Install FrondBench.prc with HotSync, by beaming it or from a card, like any other app.
2. Open FrondBench and tap Run. Leave the device alone until it's done. Don't run it from a card on a device that is also syncing or beaming.
3. The results are on screen and in a new Memo. A HotSync brings the Memo to your computer.

Detailed times each part of the device by itself, for matching Frond to it. It takes 2 to 4 minutes, longer with a slow card, and a tap stops it. The results go to the card, or to numbered Memos without one.

To report, open a Real device benchmark issue on GitHub and paste the Memo text. Without HotSync, type in the device, the OS version, how it was run (stock, overclocked, with hacks like UDMH) and the four numbers from the screen.

## Settings

<img src="images/desktop-edit-settings.png" width="200" alt="Edit settings with the Speed list open">

Set these when you add a machine, or in Edit settings while it's stopped. On Android most are in the Display sheet while it runs too.

| Setting | What it does |
|---|---|
| Size | Fit, Whole steps, 1×, 1.5×, 2× or 3× on both. Fit is the largest size that fits, keeping the device's shape, and Whole steps the largest whole multiple that fits. On Linux they size the window to the screen when the machine starts and again when its layout changes (Show keyboard, Jog controls, Screen only), and the others set the window's size. On Android a fixed size is drawn that big in the middle of the view, and Fit takes over when it doesn't fit. Android also has Fill, which stretches the device to the whole view. A 160-pixel Palm screen is drawn at twice its pixel size at 1×. A Linux machine saved at 1.25× or 1.75× takes 1.5× or 2×. New Linux machines start at the largest of 1×, 1.5× and 2× that fits the screen, and Android machines on Fit. On Android 1× is one dp per device pixel (the screen density to the nearest whole number). |
| Top bar | Auto-hide or Own space. See above. On Linux it is there when the device is inside Frond's window: Auto-hide puts the bar over the device, it comes back when the pointer touches its strip. New machines start on Auto-hide. |
| Smooth pixels | Softens the LCD. Pixels are sharp by default. |
| Show CPU speed | Not on the 68k Palms and Dana. Shows the clock in MHz the emulated device is running at (the Zodiac shows million instructions a second), in a small box at the bottom right of the screen, updated every second. Where the device can't be embedded in the window (Wayland, Windows, macOS) it follows the engine under the machine name instead, like "Fast · 312 MHz". Off by default. It is in the Display panel too and is saved with the machine. |
| Screen only | Every device. Hides the frame, the button bar and its controls and scales the LCD into the available space. The Palm OS devices keep the Graffiti area when it is open. |
| Touch controls | Show, Hide or Hide with a controller (the default), set in the app settings and overridden per machine. Hidden takes away the on-screen buttons, jog panels and drawn keyboards, and on Android the bar and the keyboard button. Touch controls in the Machine menu (⋮ on Android) switches it for the machine. |
| Open slider | Tungsten T, T2 and T3. Opens the Graffiti area below the screen. On the Zire 71 it uncovers the camera. |
| Show keyboard | Treo 600, 650, 680, 700p and 755p, Centro, CLIÉ TG50, NX60, NX70V, NX73V, NX80V, NZ90, UX50 and UX40, iPAQ h4350, HP 360LX, Device Emulator and the Psions. It draws the keyboard under the screen. Off while Screen only is on. |
| Jog controls, Jog in landscape | On the TH55, choose Hidden or Left of screen. On the NX60, NX70V, NX73V, NX80V and NZ90, choose Hidden, Left of screen or Left of keyboard. On the TG50, Jog controls are Hidden, Left of screen or Left of keyboard; with the game controller in, Left of keyboard puts them left of the controller. Jog in landscape is where they go once the game controller's grips are either side of the screen: Hidden, Left of controller, Under screen or Over screen. Under and over turn them on their side, with jog up on the left. |
| Sound | Turns Palm sound on or off. It can also be switched in the Display panel or the bar. |
| Low-latency audio | Less delay between a tap and the sound. See below. |
| Music output | Zodiac only. Where the games' music goes. See [Music output](#music-output). |
| Contrast | The grey 68k Palms and Dana only. 0 to 100, default 50, lower fades the ink and higher darkens the panel. It's in the Display panel too and is saved with the machine. |
| Battery | Maximum (the default, with Charging off), Set level (a 0 to 100 slider) or Computer battery, which follows this computer's level and charging, read about once a minute (a computer with no battery reads 100% on external power). On Android it is Battery of the phone or tablet and follows that. Charging says whether the device sits on its charger, for Maximum and Set level. Low levels bring up the device's own warnings and auto-off. It applies at once, is in the Settings panel (Display on Android) too, and is saved with the machine. Greyed in that panel on devices that don't have it yet, and Charging is greyed there where the charger isn't modelled (the saved choice is kept). |
| Speed | Original, 1.5×, 2×, 3×, 4×, 8× or Uncapped (the 68k Palms stop at 4×); the multiples run that many times faster than Original. On the 68k Palms and Dana, Original runs at the real clock (16.58 MHz on the Pilots, PalmPilots, Palm III, IIIx, IIIe, IIIxe, V, m100 and m105, 20.25 MHz on the Vx and IIIc, 33.16 MHz on the m125, m130, m500, c500, m505, m515, m520 and CLIÉ T415) and Uncapped lets the host run it as fast as it can (timers stay real time); it's in the Display panel or sheet too and applies at once. On the other devices Original follows the clock the OS sets (416 MHz on the Tungsten T5 and LifeDrive, 312 MHz turbo on the T|X, Treo 650 and Zire 72, about 199 MHz on the E2, E3, Zire 31 and TG50, 200 MHz on the Z22 and up to 123 MHz on the CLIÉ Handheld Engine models, lower when the OS slows the chip down) and Uncapped passes `--mips 3000`; both apply at the next start. The rx1950 runs at 296 MHz, the SL-A300 at about 199 MHz, the SL-C1000 to SL-C3200 at 416 MHz, the SL-6000L at 398 MHz, the HP 360LX at 60 MHz, the Revo and Series 5mx family at 36.86 MHz and the Series 5, Osaris and Geofox One at 18.43 MHz. |
| Engine | Exact or Fast. See [Engines](#engines). New machines start on Fast. The 68k Palms, the Danas and the HP 360LX only run Exact, so it never shows there. |

Android also has Settings in the home menu: Orientation (follow the phone, portrait or landscape), Touch controls, the controller keys, and under Advanced the gdb server and its port. On Linux Touch controls is in Settings.

The button bars and silkscreens are drawn at the chosen size. The E3 uses the E2 button bar, with its input area drawn by Palm OS.

### Engines

Each machine runs on the Exact engine (the interpreter) or the Fast engine (the Dynarmic JIT, built in on x86-64 and arm64 unless `FROND_FAST=0`). `--engine exact|fast` picks one, default exact. `FROND_JIT=1` or `0` in the environment overrides both. A debugger attached to a machine runs it on Exact. On the Tapwave Zodiac 2, Fast runs the JIT and skips some of Exact's cache and bus timing, so its frames and sound can differ a little from Exact's; new Zodiac machines start on it. New T|X and Zire 72 machines start on Fast too, as they fall behind Original speed on Exact. The Palm IIIx, Dana and Dana Wireless (`frond-68k`) only have the Exact engine, there is no JIT for 68k and the setting is hidden for them.

Fast interprets code until a block has been reached a few times, then compiles it on a background thread. Tuning variables, for measuring and tests only:

| Variable | Meaning |
| --- | --- |
| `FROND_JIT` | `1` Fast, `0` Exact. Overrides `--engine`. |
| `FROND_JIT_HOT` | Times a block is reached before it is compiled. Default 4, `1` compiles everything at once. |
| `FROND_JIT_THREAD` | `0` compiles in place instead of on the thread. |
| `FROND_JIT_AHEAD` | How many links ahead of a requested block the thread also compiles. `0` is off, the default. |
| `FROND_JIT_MAX_UNCHECKED` | Longest run of guest instructions between checks of the cycle budget. Default 64, `0` no limit. |
| `FROND_JIT_STATS` | `1` prints compile and exit counters when the process ends. |

### Music output

Zodiac only. Zodiac games play their music as MIDI, which the Zodiac's own FM chip plays. Music output picks what plays it instead:

- **Built-in FM Synth**: the FM chip, as on a real Zodiac. This is the default.
- **SoundFont**: a SoundFont (`.sf2`) file you pick plays the music. Frond doesn't come with one, so use any General MIDI SoundFont you have. On Linux, click **Choose…** and pick the file; Frond reads it from where it is. On Android, tap the SoundFont row and pick the file; Frond copies it into the app, so you can delete the original.
- **MIDI device**: the music goes to a MIDI device, like a hardware synthesizer or a synth app. On Linux, pick a port from the list, which shows what ALSA has, or Frond's own port, which other programs can connect to. On Android, pick a USB MIDI device or a Bluetooth MIDI device that's already paired; plug it in before opening Edit settings so it's in the list.

With SoundFont or MIDI device, the FM chip is left out of the sound, and sound effects still play as before. The MIDI is held back by the same delay as the sound, so the music lines up with the effects. If the SoundFont can't be read or the MIDI device isn't there when the machine starts, the game's own sound plays. Music output applies at the next start and is saved with the machine.

Anything else the FM chip plays outside the games' MIDI music isn't heard with SoundFont or MIDI device.

### Low-latency audio

Off by default. On the T|X, E2, E3 and Zire 72 with their qualified firmware, it plays one open 44.1 kHz stereo stream with less delay, for music apps like SunVox, and goes back to normal audio when your computer or phone can't keep up, which can pause the sound for a moment. Anything else, like several streams or other formats, uses normal audio.

On the Zire 31, Tungsten C, T3 and T5, LifeDrive, Treo 650, TG50, NX60, NX70V, NX73V, NX80V, NZ90, iPAQs and Zaurus, and on a T|X, E2, E3 or Zire 72 with other firmware, it keeps a shorter audio queue while sound is playing, about 35 ms less delay. Set it before starting the machine.

## Buttons, keys and controllers

In a machine's Controls, **Copy from…** takes the controls of another machine of the same device.

Click or tap the buttons under the screen and the silkscreen areas. Click and hold to hold a button, and chords of different buttons work. Holds are released when the window loses focus.

Keys, with the infrared keyboard detached (attached, they go to the Palm's keyboard driver instead, see [Infrared keyboard](#infrared-keyboard)):

| Key | T\|X | E2 / E3 | Zire 72 | TG50 | Zodiac | 68k Palms |
|---|---|---|---|---|---|---|
| Arrows, Enter | five-way, select | five-way, select | five-way, select | scroll rocker | pushes the stick, Enter presses its centre | scroll rocker (up and down) |
| F1 | Home | Calendar | Calendar | Date Book | Action 1 (bottom) | Date Book |
| F2 | Calendar | Contacts | Contacts | Address | Action 2 (right) | Address |
| F3 | Contacts | Tasks | Music | To Do | Action 3 (left) | To Do List |
| F4 | Web | Note Pad | Camera | Memo Pad | Action 4 (top) | Memo Pad |
| F5 | | | Voice button (hold to record) | Voice button | | |
| F6 | | | | Home | Home | |
| F7 | | | | | Function | |
| F8, F9 | | | | | Left and right triggers | |
| F10 | | | | | Stick centre | |
| Escape | Power | E2: Power | Power | Power | | Power |

The Dana, Zaurus, HP 360LX and Psion keys are in their own sections. On the Tungsten C, F1 to F4 are Date Book, Contacts, VersaMail and Web. On the Tungsten E and T3, F1 to F4 are Calendar, Contacts, Tasks and Note Pad, and F5 is the T3's voice button. On the Zire 21, F1 and F2 are Date Book and Address. On the Zire 71, F1 to F4 are Date Book, Address, Photos and Note Pad, and F5 is the shutter with the slider open. On the Treo 600, F1 to F3 are Phone, Date Book and Messages, F6 is Home, Escape is the screen button, Page Up and Page Down are the volume keys and the keyboard types letters, digits and the symbols on its keys. On the Tungsten T5, F1 to F4 are Home, Calendar, Contacts and Files. On the LifeDrive, F1 to F4 are Home, Media, Files and Favorites, F5 is the voice button and F6 the rotate button. The CLIÉ TJ25's, TJ27's, TJ35's and TJ37's are under [Sony CLIÉ TJ25, TJ27, TJ35 and TJ37](#sony-clié-tj25-tj27-tj35-and-tj37), and the NX60's, NX70V's, NX73V's, NX80V's and NZ90's under [Sony CLIÉ NX60, NX70V, NX73V, NX80V and NZ90](#sony-clié-nx60-nx70v-nx73v-nx80v-and-nz90). On the Zire 31 and Palm Z22, F1 is Calendar, F2 is Contacts, the arrows and Enter work the five-way and Escape is Power.

On the Zodiac, F1 to F4 are the Action buttons and Enter and F10 press the stick's centre. On the TG50 type with the computer keyboard, left Alt is Blue and right Alt is Red. Its jog wheel, jog press and Back are on the side tab. Help → Hardware Keyboard Controls lists the same keys.

**Game controller** (TG50, in the Machine menu on Linux and the corner menu on Android) plugs Sony's CLIÉ game controller into the connector or takes it out while the machine runs. It's drawn in place of the keyboard, and after Rotate its grips sit either side of the upright screen. The TG50's own driver runs it. It's saved for each machine; a session loaded later brings its own state. It's greyed while serial, infrared or USB has the connector. While it's in, the arrows are its arrows, Z and X are A and B, A and S are X and Y, Q is Home, W is Menu and H moves the Hold slide, and these keys no longer type. A game controller works it too: the d-pad or left stick, A, B, X and Y, Start for Home, Back for Menu and the right shoulder button for Hold. On Android, a game controller's d-pad, A, B, X, Y, Start (Home), Select (Menu) and R3 (Hold) press the CLIÉ controller's buttons while it's in, and the CLIÉ's own Home and Menu while it's out, and Settings → Controller → Set controls lists them for a TG50 machine.

The 68k Palms have the four app buttons, the scroll rocker and power under the screen, and the Applications, Menu, Calculator, Find and Graffiti areas on the silkscreen, each drawn after its own device. The m520's screen is 320×320. Typed text from the computer keyboard goes into the Palm. Hold power for about two seconds to turn the backlight on or off. The cradle's HotSync button is HotSync in the Connections panel (Linux) or in the Connections sheet (Android). On the CLIÉ T415, F1 to F4 are the app buttons and, while its jog controls are shown, Page Up and Page Down turn the Jog Dial, End presses it and Home is Back.

The CLIÉ T415 plays FM MIDI and sampled audio through its Sony Sound Library. Sound controls in the app cover that audio and the Palm OS beeper.

**Hold** (TG50, NX60, NX70V, NX73V, NX80V, NZ90, TJ25, TJ27, TJ35 and TJ37) latches the device's Hold switch, which turns off the screen and controls. On the TG50, NX60, NX70V, NX73V, NX80V and NZ90 audio keeps playing. It's saved with the machine.

On Android a game controller presses the device's buttons. The d-pad and left stick are the five-way, A is select, L1, X, Y and R1 are the four app buttons and Select is Menu. To change them go to Settings → Controller, pick the machine's Set controls (or Game controller → Set controls in the running Settings sheet), tap a device button, then press the controller key. Each machine keeps its own map, as on the desktop. A machine set up before this version starts with the map its device had. Reset to defaults puts them back.

### Dana screen and keyboard

Dana keeps its wide screen in both phone orientations. Screen zoom and the
onscreen keyboard have separate sizes. Choose Fit to see the whole screen, or
a larger zoom for reading. Select Pan to drag the view; select Touch to use the
device's pen. On desktop, the middle mouse button pans and the wheel zooms while
panning. The machine keeps your zoom and position when the window changes size.

The keyboard choices are Automatic, Compact, Full Dana and Hidden. Automatic
uses the compact keyboard in a narrow window, the full keyboard when it fits,
and hides it when a physical keyboard is detected. New machines start on Automatic
and Fit on both apps. Full Dana remains available as a manual choice.

On the compact keyboard, use the symbols page for punctuation and Fn for Dana's
app and function keys. Tap a modifier once for the next key, again to hold it,
then once more to release it. The full keyboard uses held keys, including
multi-finger chords. Connecting a physical keyboard does not override an explicit
onscreen keyboard choice.

On desktop a host keyboard has these for the Dana keys it lacks. Ctrl is the
Dana's ctrl, Alt is function and the Windows or Command key is command; either
Ctrl works.

| Host keys | Dana key |
|---|---|
| Ctrl+F1 | Calendar |
| Ctrl+F2 | Address |
| Ctrl+F3 | To Do |
| Ctrl+F4 | Memo |
| Ctrl+F5 | Find |
| Ctrl+F6 | Menu |
| Ctrl+F7 | Apps |
| Ctrl+F8 | Send |
| Ctrl+Esc | Power |
| Ctrl+Shift+F1 to F8 | Function with that key: New, Cancel, Done, Note, Contrast, Calc, the Apps function key and Sync |
| PgUp, PgDn | Function+Up, Function+Down |

F1 to F8 and Esc on their own press the Dana's F1 to F8 and Esc. F11 and F12 stay
Frond's. In full screen on X11 Frond takes the desktop's shortcuts, so these reach the
Dana; Ctrl+Alt+F1 to F7 may still switch consoles.

These choices are saved with the machine. Android's Orientation setting chooses
portrait, landscape or following the phone; it does not rotate the guest image.
Panning is manual.

## Storage cards

The T|X, LifeDrive, Treo 600, 650, 680, 700p and 755p, Centro, Tungsten T, T2, T3, T5, C and E, E2, E3, Zire 31, 71 and 72, h4350, rx1950 and rx5915 take an SD card, the Zaurus a CompactFlash and an SD card, the HP 360LX a CompactFlash or PC Card, the Series 5, 5mx family and Osaris a CompactFlash card, the Geofox One a PC Card, the TG50, NX60, NX70V, NZ90, TJ25, TJ27, TJ35, TJ37 and CLIÉ T415 a Memory Stick, the NX73V and NX80V a Memory Stick and a CompactFlash card. The Z22, Zire 21, the Revos and the Pilots and PalmPilots take no card. The rx1950 takes cards from 32 MB to 2 GB. Format a new one as FAT16 on your computer first. The m125, m130, m500, c500, m505, m515 and m520 take one SD or MMC card, handled like the Zodiac and Dana cards in [Two-slot cards](#zodiac-and-68k-palm-cards). A card is its own thing, kept in the Cards drawer, and sits in one machine at a time. Delete a machine and its card stays in the drawer.

The iPAQ 210 takes SD, SDHC and CompactFlash. Its 4, 8, 16 and 32 GB SDHC choices make FAT32 cards. Use the guest to work with files on FAT32. A Socket Low Power Ethernet adapter can go in the CompactFlash slot when it is empty.

While a machine runs, Storage (the bar button, Ctrl+2 on Linux) lists its card slot, where the device has one, and Internal, the device's own databases on Palm OS. Each has Files…, the same file manager, see [Files](#files).

| | T\|X | E2 / E3 / Zire 31 | Zire 72 | TG50 |
|---|---|---|---|---|
| Card | SD | SD | SD | Memory Stick, Memory Stick Pro |
| New card sizes | 32 MB to 2 GB | 32 MB to 1 GB | 32 MB to 2 GB | 4 to 128 MB, Pro 256 MB to 2 GB |
| Images it takes | up to 2 GB | up to 1 GB | up to 2 GB | `.frondms`, Pro as raw `.img` |
| Import folder as card | yes | yes | yes | Pro only |

On the TG50 Sony Launcher runs apps from the card's Card category.

For the Palm OS devices in this table, 2 GB is the top. A new 2 GB card is 1886 MB, like a real one, and Palm OS formats it. New cards are blank, so let Palm OS format them. On the TG50 a blank stick gets Palm OS's Unrecognized Format prompt, and a Pro stick needs a saved machine.

### Zodiac and 68k Palm cards

The Zodiac and the Dana have two card slots, and the VZ Palms (m125, m130, m500, c500, m505, m515, m520) and the CLIÉ T415 have one. While the machine runs, Storage shows a Card 1 and a Card 2 row on the two-slot devices. Each row is the same as the one-slot card's: click or tap the name to pick a card from the drawer or make a new one, then Insert, Files…, Eject and Export image. The Zodiac takes SD cards. The Dana and the VZ Palms take SD or MMC cards, and New card offers MMC after SD. The T415 takes its Memory Stick the same way.

Each slot links its own card, so a machine holds at most one card per slot, and a card sits in one slot of one machine at a time. The Cards screen lists a card in a two-slot machine as "In Zodiac · Card 2", and Link to machines lists each slot. Take a card out of one slot and it can go in the other slot or another machine.

Add machine has a Card 1 and a Card 2 choice for the Zodiac and the Dana: No card, or a free card from the drawer. They go in after the first start.

The write-protect switch is only on the TG50's Memory Stick. On the Dana, the VZ Palms and the T415 set protection in Cards before the card goes in.

Duplicate asks about the cards as for one card: Link, Copy or No card, for all of the machine's cards together. A machine's Export packs its cards, and importing makes a new card in the drawer for each, except on the Dana, the VZ Palms and the T415, where a machine saved with cards can't be exported or imported yet. Export each card on its own, or on the desktop use Export portable folder. A session saved before this update that has `sd2.frondsd` in it moves into Card 2 when it opens, and cards the older Dana, VZ and T415 saves kept in `dana-cards` move into the drawer.

On the Dana, the VZ Palms and the T415, Files… takes the card out, saves, and puts it back when you close it. Export portable folder… (desktop, while the machine runs) writes the machine with its cards as one folder. Keep it together: moving it to another filesystem or copying its files one by one isn't supported. Android has no portable folder. Save a Copy there asks you to take the cards out first, and a session saved by an older version with independent cards can't be duplicated, exported or imported. Export each card on its own instead.

### Visor Springboard modules

While a Visor is running, open **Storage** in the running machine. Its Springboard section is the same on Linux and Android. Choose **Attach image…** and pick the module’s ROM or a previously exported image. The Visor sees it as inserted. Use **Eject** to remove the module, or **Reinsert** to put it back. To swap modules, export the ejected module and any mounted MiniJam MMC images you want to keep, then choose **Replace image…**. **Export image…** saves a copy with any changes the guest made to the module.

| Module | What you can do |
|---|---|
| 8 MB Flash Module | Copy Palm databases in and out with the stock File Mover app. |
| Xircom GlobalACCESS Modem56 | Use the stock modem software and a PPP service in Palm OS. |
| Magellan GPS Companion | Supply manual coordinates or use the host GPS. |
| IDEO Eyemodule2 | Use Frond’s Camera settings to pick an image or a host camera while the module is fitted. |
| MiniJam | Use **Insert MMC A…**, **Eject MMC A** and **Export MMC A…**, and the same for B. Use the stock player to play MP3s. |
| InnoPak 2/V | Use the module’s flash and stock vibration controls. |
| VisorPhone and Xircom SpringPort Wireless | Use the Frond-built card images for a virtual phone line or PPP network. The images use Frond’s own card software. |

With the Magellan inserted, the GPS rows show under the module's rows. Choose **Manual position…** and enter latitude and longitude in decimal degrees. To use a receiver, choose **Host GPS**. On Linux it reads gpsd running on the same computer, and on Android allow precise location while the machine is open. The line under Host GPS says whether it is waiting for a fix, the host GPS is off or the fix is in use. Host mode waits for a current fix, including after you reopen the machine.

### Dana USB port

<img src="images/desktop-dana-wifi.png" width="400" alt="The Dana's Network Log pinging the virtual router over its USB Wi-Fi adapter">

The Dana has one external USB port, and USB port in Connections (desktop panel, Android sheet) picks what is plugged into it: Off, Printer or Wi-Fi adapter. The choice is kept for the machine and applied at every start. Changing it while the Dana runs unplugs one and plugs in the other. The Dana Wireless offers Off and Printer only, as its Wi-Fi is built in, see [Dana Wireless](#dana-wireless).

With Printer, a print from the Dana is collected and "Print received" shows when it stops. Choose Save as PDF (desktop), Print, Save raw file or Discard. Only the Generic printer profile can be shown as pages.

The Dana can also print over infrared, see [Printing over infrared](#printing-over-infrared). With both on, "Print received" says which printer it came from. On Android, when both printers have a print waiting, one notice says "2 prints ready" and Show opens Connections, where each has its own choices.

With Wi-Fi adapter, the Dana sees a USB 802.11b adapter (a Microsoft MN-510) and the readout shows the link, for example "Connected, 10.0.2.15". To set it up, open Network in the Dana's Preferences:

- Make a new service, choose 802.11b and open its settings.
- Network Type is Access Point, and Access Point is "Use first available" or "Use specific AP" with the SSID `Frond`.
- Leave WEP off, or turn it on with any key, as Frond connects either way.
- In the IP settings keep DHCP.
- Connect. The Dana gets 10.0.2.15, the router is 10.0.2.2 and DNS is 10.0.2.3. Use 10.0.2.2 for a service on your computer.

Peer to Peer (ad hoc) can be chosen but finds nobody, so DHCP times out.

### Dana Wireless

The AlphaSmart Dana Wireless is its own device in the device list, with 16 MB of RAM and the Dana's built-in 802.11b module. It uses the same ROM file as the Dana (AlphaSmart-Dana-1.5.rom), the same screen, keyboard, buttons and two card slots, and the same import steps. Choose AlphaSmart Dana Wireless when you add the device, as the ROM itself says Dana. A ROM without the serial number token the Wireless needs is refused when it starts, with the reason shown.

Connections has a Wi-Fi row with On and Off for the built-in module, and a readout like "Connected, 10.0.2.15". It's kept for the machine and sent at every start. The USB port row offers Off and Printer. Set up Network in the Dana's Preferences as in Dana USB port above, using the built-in module; the network, address and limits are the same.

A session belongs to the device it was saved with, so a Dana session opens as a Dana and a Wireless session as a Wireless. Frond doesn't turn one into the other.

### Dana IR phone

Both Danas can dial out through a mobile phone over infrared. Set Infrared to **Mobile phone** in Connections (see [Mobile phone over infrared](#mobile-phone-over-infrared)), then in the Dana's Preferences:

1. Connection: tap New, set Connect to **Modem** and Via **Infrared**, then OK. The Dana's own Infrared connection is for a PC, so make this one. You can rename it from Custom.
2. Network: pick a service such as Windows RAS, set Connection to the new one and tap Phone to enter any number, for example `5551234`.
3. In Details keep PPP, Query DNS on and IP address automatic.
4. Tap Connect. The state line goes from "Mobile phone: idle" to "linked", "dialling" and "online at 33600", and the button turns into Disconnect.

The Dana gets 10.0.2.15, the router is 10.0.2.2 and DNS is 10.0.2.3, as with Wi-Fi. Use 10.0.2.2 for a service on your computer. Network apps dial by themselves when the service isn't connected yet.

### Cards

Open Cards from the main menu on Linux, or from the home menu on Android. SD cards and Memory Sticks are listed by name with their size, and the marker lights while a card is in a machine. A linked card lists its machines.

- **New card** asks for a name, a type and a size. Cards over 128 MB need room for the whole card, with progress and Cancel.
- **Import card image** takes a raw `.img` (SD or Pro) or a `.frondms`. The type comes from the file, and you're asked when SD and Pro both fit.
- **Import folder as card** (Linux: a button in the Cards window, Android: the top menu) copies a folder from your computer onto a new card once, with its folders and long names. Pick the folder, then a name, type and size. The smallest size it fits is chosen, and smaller ones show Too small. A folder that is too big for any card, or has names a card can't hold, is refused. Classic Memory Sticks aren't offered. Later changes to the folder don't reach the card.
- The card's menu has Files, Rename, Duplicate, Export image, Link to machines, Take out and Delete. Export image writes `.img`, or `.frondms` for a classic stick. Delete asks first and the card's files are lost. Files, Duplicate, Export image, Take out and Delete wait while the card's machine runs. If Files finds an unfinished change that doesn't match the card, it offers **Discard unfinished change**, which drops that change and leaves the card as it was before it.
- **Link to machines** lets several machines share one card. Only one of them holds it at a time: the others show "Games is in Palm TX". Take it out of one machine and another can take it with Insert.
- **Take out** puts a card back in the drawer.

In a machine, the SD card or Memory Stick row shows the card's name. With no card, it reads **Insert card…**, beside **Import image…** (on Android, the Storage sheet has both as rows). Insert card… opens the picker: choose a card from the drawer, greyed when it is in another machine or too big for the device, or make or bring in a new one with **New card**, **Import image…** (a raw image or a `.frondms`) or **Import folder…**. The new card is chosen when the picker comes back, and OK inserts it. On Android, **Cards…** in the Storage sheet opens the Cards screen while the machine runs, and Back returns to the machine. Changing the card ejects the old one first (close files on the device first, as Frond can't flush them), and the old card goes back to the drawer. A picked card is inserted at once.

Duplicating a machine with a card asks what to do with it: Link (the copy shares the card), Copy (a copy of the card) or No card. A machine's Export packs its card, and importing it makes a new card in the drawer.

Card controls in the Storage panel (Linux) or the Storage sheet (Android) (only the ones that fit the state show):

- **Eject** and **Insert** take the card out and put it back.
- **Export image** (once ejected) writes the card as an image.
- **Write protected** (Memory Stick) is set while ejected, and goes with the card.
- **Files** opens the card's files, see [Files](#files).

Don't eject or sleep the device while an app is writing quickly, as the SD driver can get stuck until you reset. FAT32 cards imported from `mkfs.fat` can be read but not written by the T|X.

### Files

<img src="images/android-internal-files.png" width="200" alt="The T|X's internal databases listed in Files on Android">

SD cards and Memory Sticks: Files opens the card in a file manager and changes it in place. In Cards it's on the card's menu, for a card in the drawer or in a machine that isn't running, and a card in a running machine shows Files… · In use. For the card of a running machine use Files in the Storage panel or sheet: it ejects the card (close files on the device first), and closing Files puts it back in, ejected again if it was out before.

- Open a folder by double-clicking it (tap on Android), go back with Up or the path bar, and jump to `/PALM/Launcher` or `/DCIM`. The top line shows the free space and the card's size.
- Sort by name, size or date. Select several with Ctrl or Shift, or Select all.
- **Add files** and **Add folder** copy from your computer, folders with everything in them. On Linux you can also drop files and folders on the list, and drag them out of it.
- **Export…** copies the selected files and folders to a folder on your computer. A name already there gets " (2)", nothing is overwritten.
- **Cut**, **Copy** and **Paste** move or copy on the card. **Rename**, **New folder** and **Delete** (it asks first) work as usual.
- When a name is already there you pick Replace, Skip or Keep both, with For all for the rest. Long jobs show progress with Cancel.
- Each change is written as you make it, and only what it touches. If Frond is stopped part way, the card is fixed the next time it's opened, with the change done or not.
- A write protected card can be browsed and exported only. While a card is open in Files it can't be moved, taken out or deleted. Files reads and writes FAT12 and FAT16, and refuses a FAT32 card.

On the T415, Files is beside Memory Stick… in the Storage panel and on the Memory Stick row on Android. It ejects the stick, takes it out of the machine and saves the session, so if Frond stops while Files is open the stick is still under Attach saved. Closing Files puts it back in, ejected again if it was out before.

A classic Memory Stick opens in Files only when its last write is finished; if not, put it in the TG50 once. A blank stick, new or put in a TG50 but never formatted, is formatted the way the TG50 does it the first time Files opens it.

Internal lists the databases in the device's RAM by file name, with their type and creator, while the machine runs. Add files installs PRC and PDB files (on Linux a dropped folder installs the files in it), Export… writes the selected databases to a folder as PRC and PDB files, and Delete removes them. There are no folders, so Add folder, Cut, Copy, Paste, Rename and New folder aren't there. On Android a tap on a file selects it, and **Export** in the bottom bar saves one file under a name you choose or several into a folder. As in Applications, the Palm refuses a database that is open or in ROM.

On a Palm, **Back up…** under Internal (next to Files…) writes every database in RAM as a PRC or PDB file into a new folder named "Palm backup" and the time, inside the folder you pick (on Android, named after the machine), with a `frond-palm-backup.txt` that lists them. Databases the Palm won't give up, like an open one, are listed afterwards. It leaves out the music, photos and documents on the LifeDrive's 4 GB drive, which are saved with the machine and only take the space they use. **Restore…** installs the PRC, PDB and PQA files in a folder you pick. If some are on the machine already, it asks whether to replace them or skip them, and it lists what it left alone and what the Palm refused, like a ROM or open database. On a DragonBall Palm, a failed Restore rolls back the selected batch. Both are hidden where the device has no Internal storage to read.

On an ARM Psion, Files opens its C: drive, headed **C: drive**, over the PLP link, see [Psion Revo](#psion-revo). It lists, adds files, exports, makes folders, renames and deletes, but has no Cut, Copy, Paste or Add folder. Delete takes files and empty folders.

## Connections

Each device only gets the connections it really has. A control it has but Frond doesn't run yet is greyed out on both apps and every device, with "Not emulated yet" next to it. A part missing from the device is "Not on this device", one missing from the firmware image is "Not in this image", and a Frond feature that isn't there yet (Save a copy on the Zaurus and LifeDrive) is "Not supported yet". Low-latency audio is left out where it can't apply (68k, Psion, Zodiac, Z22, Tungsten T and T2, CLIÉ TJs). The Zire 72 has no serial port, so that row isn't shown.

### Messaging Centre

Open **Messaging Centre…** from the Linux File menu or the Android Home menu. It works with all machines stopped. In a supported running machine, **Connections → Messages** opens its conversation.

Choose a machine under **To**, type your message and tap **Send**. **Attach** adds a JPEG under 300 KB on machines with picture messaging. Messages stay queued while the machine is stopped or its radio is off. Replies to the Centre's number, **+15550100000**, appear in the same conversation. To send between machines in the same Frond installation, use the destination number shown in the Centre. A renamed machine keeps its number and a copy gets its own. Frond uses virtual numbers for this feature.

The **Faxes** tab shows completed Series 3a and Nokia Communicator fax pages by machine. Select a page to save the TIFF. These pages are stored with the machine and travel with its portable copies.

For pictures on a Treo 650 with GSM 1.20, set up the [GPRS service](#palm-treo-650) first. In stock Messaging, open **Options → Preferences → Network**, select **Manual** and tap **Edit**. Enter `10.0.2.5` as **Gateway Address** and `http://10.0.2.5:8080/mms` as **MMS URL**, then select the GPRS service with APN `frond`. The gateway is inside the emulated connection.

Clear **Automatically collect MMS messages** in the same Network preferences. When the incoming alert appears, tap **Fetch**, then **Go To Msg** when the picture arrives.

### Connections between Fronds

<img src="images/android-tx-connections.png" width="200" alt="T|X Connections on Android, infrared joined to a Tungsten E2 on a computer">

A connection is a link between two Frond installs on the same network, paired once. A machine's Infrared, Serial or Bluetooth setting can name a connection, and then the two Palms talk to each other through it, for example beaming a memo from a Tungsten E2 on a phone to a T|X on your computer. One link carries all the channels between two installs, and it only runs while a machine wants it.

Open Paired Fronds… from the File menu on Linux or the Home ⋮ menu on Android. At the top, This Frond is the name other installs see, with Rename. Each install picks a name the first time. Under Paired Fronds are the paired installs, each with a status:

- Connected, with the round trip time and what it carries, for example "Connected · 4 ms · Infrared: Palm TX – Tungsten E2".
- Seen at 192.168.1.20, which means it's on the network but nothing is using the link.
- Not seen. When network connections are off it says "Not seen, network connections are off".
- Key changed, pair again, see below.
- Not paired on <name>, pair again, which means that install forgot you.

On Linux "This computer" is the first row. It joins machines running in different windows on the same computer, needs no pairing and is always there.

A row's menu (right-click on Linux, ⋮ on Android) has Rename, Address…, Bluetooth radio and Forget; on Linux the same buttons are under the list and Delete forgets the selected one. Rename is only your name for it. Address… sets an address to try when the install isn't found by itself, and Forget removes the pairing, after which the other install shows "pair again".

Connections only takes links from this computer or phone unless you allow the network. To accept incoming links and use Nearby across the network, turn on **Allow incoming Frond links over the network**, in Settings on Android or at the top of Connections on Linux. On Android it applies when the link service next starts, so close Connections and stop any machines using it before reopening. On Linux it applies at once. Connections shows the listening addresses. Installs that already had paired connections before this setting existed keep it on, and new installs start with it off. On Linux `FROND_LINK_ALLOW_NETWORK=1` (or `0`) overrides the setting.

To pair, open Paired Fronds on both. The other install shows up under Nearby, and Pair (or Add by address… if it isn't listed, with an address like `192.168.1.20`) asks it for a code. It shows a 6-digit code, for example "laptop wants to pair. Code 482 913", and you type that code in on the first one ("Enter the code shown on Pixel 8"). The code lasts 2 minutes. After 3 wrong tries, or once the code runs out, that install won't take a new pairing for a minute. Pairing swaps keys, and every later link checks them. If an install's key doesn't match, the row says "Key changed, pair again" and Frond doesn't link until you pair again. That happens after a reinstall, and it can also mean someone else is using that address.

Frond links over TCP and UDP port 5035. It only takes links from private, link-local and ULA addresses (`192.168.x.x`, `10.x.x.x`, `fe80::`, `fd..::` and the like), so a VPN works if it gives out addresses like those. A firewall that blocks 5035 on either computer shows the other as "Not seen". Allow both TCP and UDP on 5035.

Android asks for the local network permission when Connections opens and when a machine first starts with a connection set. Without it the status line says "local network access is off".

#### Using a connection

In a machine's settings (Edit settings… on Linux, Edit settings on Android) and in the Connections panel while it runs, the Infrared, Serial and Bluetooth rows list Off, the local choices, then the connections by name:

- Infrared and Serial: on Linux Off, Terminal (PTY), Wait for a peer, then This computer and the paired installs. On Android Off, Wait for a peer, then the paired installs.
- Bluetooth: Off, This Frond, then the paired installs. On Linux there is also Controller socket. This computer isn't listed, as machines on one computer share This Frond's radio.

Pick the same kind on both sides, for example Infrared on the E2 set to your phone's name and Infrared on the phone's machine set to the computer's name. A machine whose connection has been forgotten shows "Unknown connection" and acts as Off. The choice is saved with each machine and applied every time it starts.

The status line says what is happening:

- "Infrared: Pixel 8, joined to Tungsten E2", the other machine is there.
- "waiting for a machine on Pixel 8", the link is up or coming up but nothing on that install is set to you. It joins when the other machine starts.
- "Infrared on Pixel 8 is in use by Palm TX", only one machine per install can use a kind for a connection, and the first one has it. This is "busy".
- "Pixel 8 not found", and "device asleep", "device paused" or "port closed" when the far side is asleep, in the background or has closed its serial port.
- "key changed, pair again" and "pair again with Pixel 8" as in the list above.

Infrared is byte for byte, so Palm OS's normal Beam works, with the receiver on in both. Serial passes bytes with flow control, and the far Palm's port counts as open only once both ends are joined. Baud rate and the separate RTS and DTR lines aren't carried. A link that drops loses the bytes in flight. Changing the choice on a running machine takes effect at once.

Bluetooth over a connection uses one radio for the pair. Bluetooth radio in the row menu says whose it is, This Frond's or the other's, and Palms on both installs find each other through it. Moving the radio disconnects the controllers and they reconnect on their own. This Frond's radio is `btvirt`, which the Debian package and the Android app include. A source build looks in its build tree, see [Bluetooth](#bluetooth).

### Endpoints

Without a connection, serial, USB HotSync and infrared beaming have an endpoint setting:

- Off (the default).
- Terminal (PTY), where Frond prints a `/dev/pts/N` path for a terminal program or pilot-link (Linux only).
- Wait for a peer listens on a port on 127.0.0.1 and takes one client at a time.

The choice is saved with each machine. A status line shows the endpoint and whether a peer is connected. Changing the choice while the machine runs closes the old connection. Nothing from the host is saved in a session, and reset, true sleep and loading a session close the connection.

On Android, infrared, Bluetooth, serial, USB HotSync and the gdb server all go over the network, to another Frond or to the link tools below on a computer. Wait for a peer on Android has an Allow network peers switch. Without it the port only takes connections from the device itself, and the status line says "network connections are off". A Wait for a peer saved before the switch existed keeps taking network peers.

Android has no PTYs. Its USB HotSync row has Off, Wait for a peer (all addresses, port 5034, and it shows the phone's address) and Connect to an address, to reach a link tool on a computer. Serial and infrared have Wait for a peer too, on port 5023 and 5030 to start with, with the same switch, for pilot-link or a script on a computer (`link-pty.py PHONE:5023` gives it a PTY). Bluetooth on Android uses connections only.

The link tools stay for scripts and for USB HotSync from a phone:

- `tools/link-irda.py` joins two TCP endpoints. Each is a local port, `HOST:PORT`, or `listen:PORT`.
- `tools/link-pty.py` puts a PTY in front of a port for pilot-link and terminals.
- `tools/link-bluetooth.py` shares one `btvirt`.

A relay waits again after its peer goes, and Connect again retries.

### Network

The T|X, Tungsten C and CLIÉ TJ37 have built-in Wi-Fi. On desktop and Android, the Tungsten E2 and Zire 72 can use the Palm Wi-Fi Card. In Storage, eject any memory card and choose **Insert Palm Wi-Fi Card**. Install the original Palm Wi-Fi Card driver in Palm OS. In Network, choose **Virtual Wi-Fi (Frond)**, then open Wi-Fi in Palm OS Preferences to join Frond. The card stays in the slot when you reopen the machine.

Tungsten E3 with the CloudPilot E3 v2 ROM uses the same card. Prepare its driver files with `python3 tools/prepare-e3-wifi.py WiFi_Installer1.2.prc e3-wifi-driver`. Install all the numbered PRCs from that folder, then soft reset Palm OS. Insert the card and join Frond as on the E2.

**Virtual Wi-Fi (Frond)** defaults to Open. The iPAQ 210 also supports WPA2 and WPA. Developer choices let you test drivers on any Wi-Fi machine. Older Prism and Hermes cards use Frond’s experimental records in `PrismDriver.h`.
After correcting the password on the iPAQ 210, switch WLAN off and on.
To go back to Open, hold Frond in **View WLAN Networks**, choose **Remove Settings** and reconnect.

The 68k Palms connect over PPP on their serial port, see [68k Palm serial and PPP](#68k-palm-serial-and-ppp). Choose a mode before opening a network app:

- Virtual Wi-Fi (Frond): turn on Wi-Fi in Palm OS, scan and connect to the **Frond** network. A virtual router gives it an address, DNS and IPv4 through the computer's or phone's connection, with no root, bridge or Wi-Fi adapter needed. The router is 10.0.2.2, so use that for a service on your computer. Blazer loads HTTP pages, but its old HTTPS is refused by most sites. For Network HotSync run `pilot-xfer -p net:127.0.0.1 -l` and enter 10.0.2.2 as the PC address in the Palm's HotSync setup.
- Internet via host: forwards some 68k NetLib calls to host sockets. Blazer's Wi-Fi workflow doesn't work this way, use Virtual Wi-Fi.
- Simulated echo server, Simulated connection timeout and Simulated disconnection are fixtures for testing apps. The echo server answers on `frond.test` port 7.

The mode is saved. Live connections close when the machine resumes, so reload or reconnect in the app.

### Web pages

The Treo 180, 180g, 270 and 300 browse with Blazer, which fetched every page through Handspring's own proxy server. That server is long gone, so Frond answers in its place: Blazer's requests go to Frond, your computer or phone fetches the page and Frond turns it into what Blazer shows, with HTML, forms, tables and images made to fit. **Home** opens Frond's start page. HTTPS sites are checked with the computer's or phone's own certificates; a site with a bad certificate isn't loaded.

Two settings per machine, in Connections:

- **Web pages**, on by default. Off gives Blazer no proxy, like a real Treo without a data service, and leaves the ROM untouched. It applies at the next start.
- **Block sites on this computer and home network** (on this phone on Android), off by default. On, Frond refuses pages on your computer's loopback, private, link-local and similar addresses, including names that look up to one and redirects to one, and Blazer shows an error page. A proxy on your home network is refused too while this is on.

Privacy: pages are fetched by your computer or phone, from its own connection, and nothing goes through anyone else's server. Frond doesn't log the addresses you open. Cookies are kept per machine in `web-cookies.txt` in the machine's folder (cookies with no expiry date last until the machine stops and aren't written there); Blazer's **Clear Cookies** empties it, and deleting the machine deletes it. Forms and passwords go to the site as you typed them.

| | Treo 180 and 180g | Treo 270 | Treo 300 |
|---|---|---|---|
| Blazer | 2.0.1 | 2.1.3 | 2.1.4 |
| Web pages | GSM circuit data, tested, the 180g with the updater ROM | GPRS, tested | 1x, tested |

### Serial port

The serial port (the T|X, LifeDrive, Tungsten C, T3 and T5, E2 and E3 connector, the TG50, the NX60, NX70V, NX73V, NX80V and NZ90 and the 68k Palms' cradle) goes to a PTY or a TCP port. Open the path with `screen` or `minicom`, or connect to the port, for example `nc 127.0.0.1 5023`. Peers get CTS, DSR and DCD while connected, RTS flow control is honoured, and bytes sent with no peer are dropped. On Android the serial port goes to another Frond through a connection.

Serial HotSync works on the E2 with pilot-link (`pilot-xfer -p /dev/pts/N -l`): put the serial port on a PTY, press HotSync in the Connections panel (Linux) or in the Connections sheet (Android) on the T|X, E2 or E3, which pulls the connector's HotSync line low for half a second like the cradle button. The Palm starts HotSync and pilot-link answers. The T|X's and E3's serial HotSync isn't tested.

### 68k Palm serial and PPP

On the CLIÉ T415, set USB to Off in Connections to use Serial for HotSync. Use the HotSync button in Connections to start it.

A 68k Palm's serial port is the cradle connector, set to Off, a PTY or a TCP port like the other serial ports. Serial HotSync works with pilot-link on that path (`pilot-xfer -p /dev/pts/N -l`): press HotSync in the Connections panel, then start HotSync on the Palm. Infrared beaming works as on the other devices.

A 68k Palm reaches the network with PPP over its serial port. On Android set **Serial port** to **Direct PPP** in **Edit settings** or **Connections**, then set up Palm OS as described below. The built-in router gives the guest 10.0.2.15, with DNS at 10.0.2.3.

On desktop the Serial list has **Direct PPP** too (or `--serial ppp`), or connect a host PPP server to a PTY or TCP port:

```sh
out/frond-68k iiix.frond --serial pty     # prints: serial: pty /dev/pts/N connected
out/frond-68k iiix.frond --serial tcp:5000
```

Host with slirp (no root). Install Debian's `slirp` package (and `socat` for a TCP serial port), then run slirp on the port:

```sh
tools/palm-pppd.sh /dev/pts/N
tools/palm-pppd.sh tcp:5000
```

slirp gives the guest 10.0.2.15 and DNS through 10.0.2.3, and makes the guest's connections from the host as an ordinary user, so nothing else needs setting up. Add `--log DIR` to keep slirp's debug log and its packet and connection counts in `DIR/slirp_debug`. The script needs a C compiler: Debian's 64-bit slirp exits on its first idle wait, and `tools/slirp-select-fix.c` is preloaded to fix that. The second argument is the speed, 57600 by default.

Host with pppd (root). pppd needs root, or the `dip` group and `/dev/ppp` (the `ppp_generic` module):

```sh
sudo tools/palm-pppd.sh --pppd /dev/pts/N
```

The guest gets 10.68.0.2, the host is 10.68.0.1 and the DNS server is the host's first one from `/etc/resolv.conf`. For the guest to reach past the host, turn on IP forwarding and NAT, for example:

```sh
sudo sysctl net.ipv4.ip_forward=1
sudo iptables -t nat -A POSTROUTING -s 10.68.0.2 -j MASQUERADE
```

On the Palm, on OS 3.5 and later:

1. In Prefs, Network, pick a service (or make a new one) and set Connection to Direct Serial. Leave the user name empty.
2. In Details, connection type PPP, Query DNS on, IP address automatic, and an empty login script.
3. Tap Connect. The panel shows the connection come up and the button turns into Disconnect.

On 3.1 set the modem to Direct Connect if it's offered and the phone to `00`.

On the PalmPilot Professional with OS 2.0, choose the **Windows RAS** service in **Prefs → Network** and enter `00` as the phone number. Set Frond's serial port to **Direct PPP**.

Programs that use NetLib, like a web clipping app or a telnet client, then work until you tap Disconnect or the machine sleeps. They also dial by themselves when the service isn't connected yet.

### Dial-up modem

<img src="images/desktop-iiix-modem-hotsync.png" width="300" alt="The Palm IIIx doing a Modem HotSync, online at 33600">

Set **Serial port** to **Modem** in **Edit settings** or **Connections** on a machine that offers it. Configure the connection in Palm OS as you would for the snap-on modem. The Pilot and PalmPilot modem runs at 14,400 bps. The Palm IIIx modem runs at 33,600 bps. The line driver has to be on, so the modem only works while a program has the serial port open.

1. Palm OS 3.1: the Modem panel's defaults (Standard, 57,600 bps) work. In Prefs, Network set the service's phone number to anything, for example `5551234`.
2. Palm OS 3.5 and 4.1: open Prefs, Network, pick a service and set its Connection to the built-in Palm Modem US/Canada (the Modem settings it comes with work). Set the phone number to anything.
3. In Network details set PPP, Query DNS on, IP address automatic. With the Unix template the user name and password can be anything, with Windows RAS leave the script empty.
4. Tap Connect. The state line under Serial port goes from "Modem: idle" to "Modem: dialling" to "Modem: online at 33600".

On the PalmPilot Professional, choose **Windows RAS** in **Prefs → Network**, give the service a phone number such as `5551234`, and tap **Connect**. A network app can also dial the service when it opens the connection.

Disconnect hangs up. Loading a session saved while online gives NO CARRIER, as if the line dropped, but Palm OS keeps thinking the link is up until you tap Disconnect and Connect in Network. The guest is 10.0.2.15, the router 10.0.2.2 and DNS 10.0.2.3.

### HotSync by modem

On Linux and Android, assign the machine a Sync Manager profile and set **Serial port** to **Modem**. In the HotSync app select **Modem** and dial 4687962 to sync straight to that profile. For Network HotSync, set **Connection** to **Network** in **Sync settings**, then tap Frond's HotSync button or reopen the machine. Use 10.0.2.2 as the Primary PC Address in the guest and select the dial-up service in **Modem Sync Prefs**.

On Linux a machine without a profile can HotSync with pilot-link two ways. The state line shows the PTY for the first, for example "Modem: idle, HotSync on /dev/pts/5".

- Modem Sync to a number: dial 4687962 (HOTSYNC on a keypad) and the call goes straight to that PTY. Run `pilot-xfer -p /dev/pts/5 -l` (or another pilot-link command), then in the HotSync app tap Modem, enter 4687962 as the phone number, keep Palm Modem US/Canada and tap the HotSync button. With a dial prefix like `9,` it still works.
- Network HotSync: set up a dial-up connection as above. In the HotSync app open Menu, Primary PC Setup and enter 10.0.2.2 as the Primary PC Address and any name (a Modem Sync with `pilot-install-netsync -p /dev/pts/5 -e -n frond -a 10.0.2.2` sets the same). Then tap Modem, Menu, Modem Sync Prefs, Network, then Select Service and pick your Network service. Run `pilot-xfer -p net:127.0.0.1 -l` and tap the HotSync button: the Palm dials the service and reaches pilot-link through 10.0.2.2.

### Mobile phone over infrared

Devices with an infrared phone can use Mobile phone in the Infrared list (Linux, and Android in Edit settings and the Connections sheet) instead of Off or a connection. Frond then plays a phone with a modem, reached over IrCOMM, and the Palm gets the same internet as with the dial-up modem. Detach the infrared keyboard first, as they share the port. Mobile phone needs Palm OS 3.3 or later.

1. Palm OS 3.5: in Prefs, Connection, make a new connection with Via IrCOMM to Modem. Use it from Network as above.
2. Palm OS 4.1: use the built-in IR to Phone connection. The Danas have none, see [Dana IR phone](#dana-ir-phone).
3. Dial any number or leave it empty, with PPP and Query DNS as above, and Connect. The user name and password can be anything or empty.

On a Zodiac, make a new connection in Prefs → Connection. Set **Connect to** to **Modem** and **Via** to **Infrared**, then select that connection in the Network panel.

The state line reads "Mobile phone: idle", "linked" once the Palm has found the phone, "dialling", then "online at 33600". It takes about 5 to 20 seconds to come up. Infrared beaming to another Frond is off while Mobile phone is on.

### Mobile phone over Bluetooth

Devices with Bluetooth can use **Mobile phone** in the Bluetooth list on Android and Linux. Look for "Frond Phone", which offers Dial-up Networking and has the same modem and internet as the infrared phone. With a Sync Manager profile assigned, the phone uses a radio private to the running machine. Without one, on Linux, the phone shares This Frond's radio.

1. In Prefs, Connection, make a connection to a phone via Bluetooth, and find Frond Phone with Device. Pair with the passkey 1234.
2. Dial any number, with PPP and Query DNS as above, and Connect.

The phone status shows "idle", then "dialling" and "online at 33600" during a call. The Android app and Debian package include the phone. A Linux source checkout builds it with `make bluetooth-opp-peer` once `btvirt` is built.

For Zodiac Network HotSync over Bluetooth dial-up on Android and Linux, assign a profile in **Sync settings** and select **Mobile phone**. To use the phone with something else on Linux, start the phone peer with a Sync Manager folder:

```sh
build/bluetooth-opp-peer/bluetooth-opp-peer RADIO-SOCKET --dun --sync-folder PROFILE-FOLDER
```

Add `--sync-profile NAME` to choose a profile. On the Zodiac, set the Primary PC address to `10.0.2.2` in HotSync. Select **Modem**, then **Network** in **Modem Sync Prefs**, choose the Bluetooth dial-up service and start HotSync. A large database can hit the reply timeout during backup.

Modem and phone by device:

| | Modem on serial | Mobile phone on infrared | Mobile phone on Bluetooth |
|---|---|---|---|
| 68k Palms | yes, Palm OS 3.1, 3.5, 4.1, not the m100 and m105 | yes, Palm OS 3.5 and 4.1 | no |
| T\|X, TG50, E2, Zire 72 | no | yes | yes, Android and Linux |
| Zodiac 1 and 2 | no | yes | yes, Android and Linux |
| Tungsten T, T2, Treo 650, CLIÉ NX60, NX70V, NX73V, NX80V, NZ90, TJ25, TJ27, TJ35, TJ37, UX50, UX40, TH55, VZ90 | no | yes | no |
| Handspring Visor Platinum, Edge, Prism, Neo, Pro, Treos | no | yes, Palm OS 3.5H | no |
| Treo 600, Tungsten C and E, Zire 21 and 71 | no | no | no |
| Tungsten T3 and T5, LifeDrive | no | no | yes, Android and Linux |
| Tungsten E3 | no | no | no |
| Dana, Dana Wireless | no | yes | no |

### USB HotSync

Plugs the device's USB port into the computer. On Android use Wait for a peer, turn on **Allow network peers**, then `link-pty.py PHONE:5034 --link /tmp/palm-usb` on a computer. Start HotSync on the Palm (Local, Cradle/Cable), then run pilot-link, for example `pilot-xfer -p /dev/pts/7 -l`. The status line shows the bus step, and "enumerated" means it's ready. HotSync takes 15 to 20 seconds to start. pilot-link only opens serial devices, so for a TCP port or a Unix socket put a PTY in front with `tools/link-pty.py PORT` or `tools/link-pty.py unix:PATH` (a plain `socat` PTY doesn't work). pilot-link can also start a few seconds after HotSync. Changing the setting or loading a session unplugs the cable and plugs it back in.

### Sync Manager

Open a Palm OS machine that has a **HotSync** button in the top bar. Click it to sync to its assigned profile. Frond asks for a profile the first time. In a stopped machine's **Edit settings**, or in **Connections** while it runs, open **Sync settings** to change the profile or choose a direction for each kind of data. An overwrite applies on the next successful sync of that kind.

Open **Sync Manager** from **…** on Android or from **…** or **File** on the desktop. Select a profile to view or edit its contacts, calendar, tasks and memos, manage queued installs and see which databases were backed up. Profiles can be shared by several machines. Each HotSync backs up every database on the device, apps included. To restore after a hard reset, choose the backup device, queue a restore to the reset machine and HotSync again, then tap Reset when the device asks. A queued restore can replace databases on the target device.

Use Frond CSV to keep all fields and data when exporting records. Contacts also support vCard, calendar and tasks support iCalendar, and you can import or export a memo as a UTF-8 text file. iCalendar supports single-day appointments and tasks without repeats or alarms. Records with repeats or alarms can be exported as CSV.

**Connections** can route a Palm OS serial, USB or infrared link to **Sync Manager** so you can start HotSync from the handheld. USB and serial HotSync can still go to a PTY or TCP port for external tools.

#### Queue applications from an installer

In Sync Manager, open **Install queue** and choose **Queue files…** on desktop or **Queue install** on Android. Pick a Palm database, a Windows Mobile CAB, a ZIP or a Windows installer with an embedded CAB. For an archive or installer, choose the files for your device. Some Windows installers contain CABs for several processors. Both iPAQs use ARM. ZIP files can contain other ZIP files or Windows installers. On desktop, install 7-Zip to open 7z and RAR archives and unpack installers it supports. On Linux and macOS, unshield adds InstallShield cabinets and msiinfo from msitools lets Frond read the file names inside MSI cabinets. Keep external MSI cabinets beside the MSI. Install innoextract to unpack supported Inno Setup installers on desktop. On Linux, 7-Zip also prepares the InstallShield setup bundled in older WinZip installers before running it through Wine.

On desktop, **Run Windows installer…** opens an EXE or MSI that expects Palm Desktop or ActiveSync. Choose which one it expects and finish its setup, then pick the files it hands over. If a Palm installer leaves a background app running, close any remaining installer windows and click **Finish** in Frond. On Linux this needs Wine and the Windows shims beside Frond. `make desktop` builds the shims into `out/installer-shims` when the MinGW-w64 C++ compiler is installed, and the deb and AppImage carry them. When something is missing, the button stays grey and its tooltip and a line under the Install queue say what (Wine, wineserver or the helpers). **Queue files…** on a setup program with no install files inside points you to this button. If a Palm installer registers a conduit, Frond keeps it with the selected sync profile and runs it during HotSync. On Linux, that profile keeps the Wine files the conduit needs. If several Palm users sync to the profile, choose one for the installer’s desktop files. Clear **Run Palm conduits** in **Install queue** to skip them for the profile. Retry an interrupted Palm installer in the same profile. Frond pauses that profile’s conduits on Linux and all profiles in that sync folder on Windows until the installer finishes. If Frond offers **Finish**, close the installer’s remaining windows before choosing it. On Windows, some installers, such as Documents To Go and SimCity 2000, only finish when Frond runs as administrator. Otherwise choose **Extract files**.

Documents To Go needs a first desktop run for the handheld’s Palm user. HotSync once to record the user. If setup opens the desktop and shows a missing-component warning, dismiss the warning and close the app. After setup, select the same sync profile and use **Run Windows installer…** to open the installed `DocsToGo.exe`. On Linux, look for it in the profile’s `conduits/wine/drive_c/Program Files/Documents To Go` folder. Some Wine prefixes use `Program Files (x86)`. Choose **Palm Desktop** and select the same Palm user if asked. Dismiss the vendor’s optional handheld-app window, close Documents To Go and HotSync again. Use Frond’s install queue for the handheld apps.

### ActiveSync

#### HP iPAQ h4350

On Linux, start the native core with `--serial tcp:CORE_PORT`. In Windows Mobile,
choose **115200 Default** in **ActiveSync → Tools → Options → Options**, under
**When cradled**. The TCP endpoint needs `socat`.

```sh
make out/frond-legacy-ppp
tools/palm-pppd.sh --activesync --rapi-port RAPI_PORT tcp:CORE_PORT 115200
```

The helper sends the handheld's desktop connection to `127.0.0.1:5679` and
forwards `127.0.0.1:RAPI_PORT` to the handheld's port 990. Run a legacy RAPI 1
`dccm` on loopback. Point the RAPI 1 client at the forwarded port and use
`synce-matchmaker` for partnerships and `pcp` for files.

For USB, start the native core with `--usb tcp:CORE_PORT`, choose
**USB** under **When cradled** and use
`tools/palm-pppd.sh --activesync-usb --rapi-port RAPI_PORT tcp:CORE_PORT 115200`.
SynCE 0.9.1 passed partnership and file copying over both cables. Restart
the core with the same USB setting if you need to reattach the virtual
cradle. The desktop and Android apps leave their built-in USB ActiveSync
control disabled for the h4350.

#### HP iPAQ rx1950

On the rx1950, click **ActiveSync** in the top bar to connect to the assigned profile. It uses USB by default. Choose **Serial** under **Connection** in the machine’s sync settings to use the serial cable. Use **Sync Manager** to queue a Windows Mobile CAB. ActiveSync sends one CAB at a time to the installer on the device, where you can finish the installation. Contacts, calendar, tasks and contact pictures sync. The first time a device connects, Frond asks whether to set up a partnership, like desktop ActiveSync. **Set up** pairs it in that sync, so its ActiveSync app shows the last sync. **Connect as guest** skips the partnership and Pocket Outlook, while queued CABs and Files still go, and isn't asked again. Use **Pair on next sync** or **Cancel request** next to **Partnership** in the sync settings to change it later. ActiveSync is available on Windows, Linux, macOS and Android.

Enable **Files** in the sync settings, or run `frond-sync files PROFILE` to make and print the profile’s Files folder. ActiveSync exchanges files in it with `My Documents\Frond Sync` on the device, or `Frond Sync` in its own documents folder if that has another name, as on a French one. It exchanges files up to 16 MB with portable ASCII names. Once both copies match, edits and deletions go both ways. If the `Frond Sync` folder on the device is new or older than the last sync, as after a hard reset or when you go back to an older saved session, missing files are sent again and files deleted since come back. A hidden `.frond-folder` file marks the folder, leave it there. If both sides change before the next sync, Frond keeps both versions and reports the difference in the sync log. Make the two copies match to resolve the difference. Previous copies of files Frond replaces or removes are kept in the `.frond-recovery` subfolder on the side that received the change.

To sync a Windows Mobile note, save or move its `.pwi` file to `My Documents\Frond Sync`. Supported notes appear in the profile’s **Memos** under **WM5 Notes**. To send a new memo to the rx1950, give it the **WM5 Notes** category. Use a file name with plain ASCII characters. Frond syncs typed notes at any zoom, with line breaks, printable ASCII, Latin-1 characters and the euro sign. A memo edit saves the note at 100% typing zoom. Ink, recordings, blank space added by tapping below the text and other layouts stay as files. Private and archived memos stay out of this exchange. If a linked memo and its file have different edits, make them match and sync again.

For external file tools on Linux, you can use SynCE (`synce-core`: `dccm` and tools like `pls`, `pcp` and `pstatus`). With the built-in ActiveSync idle, use **Connections** to switch USB off and on for SynCE. `dccm` runs as root, as SynCE installs it, since it listens on port 990. Frond doesn't make the udev event SynCE waits for, so tell `dccm` about the device yourself:

```
dbus-send --system --print-reply --dest=org.synce.dccm /org/synce/dccm/DeviceManagerControl \
  org.synce.dccm.DeviceManager.Control.DeviceConnected string:/frond0 string:DEVICE_IP string:LOCAL_IP boolean:RNDIS
```

- **USB.** Set USB to On. Windows Mobile's USB is a network link (RNDIS), and its connections to the computer come out on 127.0.0.1. Once it has its address (a few seconds after the cable goes in), send the call above with `127.0.0.1`, `127.0.0.1` and `true`. `dccm` then sends its connect request to 127.0.0.1:5679, which Frond passes to the handheld, and ActiveSync connects. Only one Frond can take port 5679 at a time; another one says so in the log and connects without it.
- **Serial.** Set Serial to a PTY and run `tools/palm-pppd.sh --activesync /dev/pts/N 115200` on it. The handheld's connections go to 10.0.0.233, so give the computer that address first (`sudo ip addr add 10.0.0.233/32 dev lo`). Send the call above with `10.0.2.15`, `10.0.0.233` and `false`, then put the cable in.

Once connected, `pls` lists the handheld's files and `pstatus` shows its version, memory and power. With the USB cable in, Windows Mobile shows the battery charging, as the rx1950 charges from USB. Only RAPI is tried: a partnership with Outlook data needs a sync engine, which isn't part of `synce-core`.

The common USB host submits the next request in a direction 1 ms after completing
the previous request. This limits transfers to roughly 8–64 kB/s per
endpoint direction, depending on packet size, across all common-host devices.

### Psion sync

On an ARM Psion the top bar has a **Sync** button. Click it to sync the Psion’s Contacts and Agenda with a Sync Manager profile, the same one a Palm or Windows Mobile device can use, so they share records. Frond asks for a profile the first time. Open **Sync settings**, in **Edit settings** or **Connections**, to change the profile or pick a direction for **Contacts**, **Calendar** and **Tasks**. The Agenda gives the Calendar and Tasks, and there are no Memos. A Psion has no connection choice and Sync Manager hides its Backups and Install queue.

- Open Contacts on the Revo once first, so its file exists. Frond reads the document selected by Agenda on C: and uses C:\Documents\Agenda when there are no Agenda settings. A byte-for-byte move keeps its sync links. If you switch to a different document, only Contacts syncs.
- Frond closes Contacts, Agenda and the other programs during sync and starts them again afterwards. If an alarm changes, Frond briefly opens and closes the updated Agenda so EPOC registers it.
- The profile only keeps its changes once the whole sync has worked. If it fails or you cancel, the Revo and the profile both go back to how they were. Cancel is in the busy dialog on Android and on Linux. Backup, restore and file copies have the same Cancel.
- The result line says how many went each way, for example "Contacts synced: 2 to the Psion, 5 from it, 1 deleted." A change made on both sides is kept as a copy. The Agenda line also says what it left alone.
- Contacts map title, names, company, job title, web page, notes, birthday, both addresses and the phone and e-mail fields. The display name and fields Frond doesn't know stay on the Revo as they are.
- The Agenda maps timed and untimed entries, events, anniversaries, repeats a Palm can hold (with their exceptions), alarms on timed entries, titles and notes, and private entries as secret. To-dos become tasks, with the to-do list as the category. Repeating entries a Palm can't express, events over several days, repeating to-dos and alarms over 99 minutes, hours or days stay on the Revo, and the result line counts them.
- Titles and notes with formatting are read as plain text. They are kept as they are until you change the text on the Palm side, then they're written plain.
- When updating Contacts, Frond removes obsolete copies of store data if it can verify the compacted file.

### Infrared

Infrared beaming links two Frond machines through a connection, see Connections between Fronds above. Detach the infrared keyboard first, as they share the port. Set Infrared on each machine to the other install (or This computer for two windows on one computer) and use Palm OS's normal Beam command. Both Palms must be awake and the receiver needs Beam Receive on.

### Printing over infrared

<img src="images/desktop-dana-print.png" width="400" alt="A PrintBoy test page received from the Dana over infrared">

Where the Infrared list offers Printer, pick it to print to Frond as an IrDA printer (Linux: the Infrared beaming row, and Edit settings…; Android: Infrared beaming in Connections, and Edit settings). The choice is kept for the machine and applied at every start. Detach the infrared keyboard first, as they share the port.

A print app that finds IrDA printers sees "Frond Printer". On the Dana, PrintBoy does: in its setup choose the IrDA port for your printer, then print as usual. Other IrDA print apps work the same way, and so do apps that print to the infrared serial port (IrCOMM).

Each print is collected and "Print received" shows when it stops, with the same choices as the Dana's USB printer: Save as PDF (desktop), Print, Save raw file or Discard. On Android a notification shows if Frond is in the background. More printing adds to the same job until you choose one. Only the Generic printer profile can be shown as pages, so for a printer's own language (PCL, ESC/P) use Save raw file. Changing the Infrared choice while a print is waiting or still coming in asks first, as it throws the print away. Nothing waiting is saved with the machine.

On Linux you can still put each machine on Wait for a peer with a different port and join them yourself, for scripts:

```sh
python3 tools/link-irda.py 5030 5031
```

`link-irda.py` reconnects when a device wakes.

### IR HotSync

Every Palm OS device with infrared can HotSync over infrared to its Sync Manager profile, the Zire 72, TG50 and Danas included, which have no other HotSync in Frond. Assign the profile in **Sync settings** first, then pick **Sync Manager** in the Infrared list (Linux: the Infrared beaming row; Android: Infrared beaming in Connections, or the machine's settings). In the HotSync app choose **Local**, set the list under the icon to **IR to a PC/Handheld** (**Infrared** on the Dana) and tap the icon. The Palm finds "Frond" and syncs as it would in the cradle, only slower, so a full backup of a T|X takes a while. IR HotSync is always started from the Palm; Frond's Sync button uses the cradle, so a device without one has no Sync button. It needs Palm OS 3.3 or later; the Palm III's 3.0 ROM has no IR HotSync, so Frond leaves Sync Manager out there once the machine has run. Detach the infrared keyboard first, as they share the port.

### Infrared keyboard

Infrared keyboard (Attached) makes your keyboard a Palm Universal Wireless Keyboard, on the T|X, E2, E3, Zire 72, Tungsten E and T5, Zire 21 and 71, LifeDrive, TG50, NX60, NX70V, NX73V, NX80V and NZ90. It needs Palm's Universal Wireless Keyboard driver 1.13 in the Palm (the infrared one, not the Bluetooth Palm Wireless Keyboard driver), which Frond doesn't include. Install it, reset when it asks, open Keyboard in Palm OS and set Status to ON. Then attach the keyboard (the Machine menu on Linux, the corner menu on Android) and type in the device window. If the driver isn't in the Palm when you attach the keyboard, Frond says so. While it's attached every key goes to the driver, arrows included, so with the driver off nothing you type reaches the Palm. Left Alt is Fn and right Alt is AltGr, and the layout follows physical US keys, so pick the matching one in the driver. F1 to F4 and Escape keep their button and power uses. The attachment is saved with the machine.

### Palm Portable Keyboard

Serial port set to Palm Portable Keyboard plugs Palm's folding cradle keyboard into the PalmPilot Personal and Professional, the Pilot and PalmPilot with 2 MB Upgrade, Palm III, IIIx, IIIe, IIIxe and IIIc, on Linux and Android. It needs Palm's Keyboard.prc driver in the Palm. Use version 1.5 on Palm OS 2.0. Install the driver, enable it in the Keyboard app and reset. The keyboard pulses the HotSync line when it's plugged in or a key wakes it, and the driver opens the port and takes it, so no HotSync starts. Type in the device window on Linux, or on a hardware or the on-screen keyboard on Android. Left Alt is Fn, right Alt is Alt and the Windows key is Cmd. F5 to F8 are the four application keys, F9 is Done, Page Up and Page Down scroll. F1 to F4 and Escape keep their button and power uses. The state line under Serial port says "Keyboard: ready" while the driver listens and "Keyboard: low power" between keys, as the driver closes the port when idle. "Keyboard: no driver answered" means the driver isn't there or is off.

### Bluetooth

Bluetooth is off by default, and uses the original Palm Bluetooth stack against a virtual controller from `btvirt`. Set Bluetooth to This Frond and Frond runs `btvirt` for you, then turn Bluetooth off and on again in Palm OS (Sony Preferences on the TG50). Do that again after any change to the Bluetooth setting or its connection, or the Palm won't find anything. Set Discoverable to Yes on the receiving Palm. The status shows the radio and the link state. Each machine gets its own virtual controller, with an address saved in the machine so pairings and trusted devices stay. Only machines on the same radio can see each other, so two machines on one computer set to This Frond find each other. To reach another install, pick a connection, see Connections between Fronds above. Frond never touches a real Bluetooth adapter.

The Debian package and the Android app include `btvirt`. A source checkout builds it once (needs Git, a C toolchain, autotools, pkg-config and the GLib, D-Bus and readline headers):

```sh
python3 tools/build-bluetooth-provider.py --fetch
```

On Linux, Controller socket takes the absolute path of the `bt-server-bredr` socket of a `btvirt` you run yourself, for example `build/bluetooth-sockets/bt-server-bredr` after `install -d -m 700 build/bluetooth-sockets` and `build/bluetooth-provider/emulator/btvirt -s"$PWD/build/bluetooth-sockets"`. Keep that socket private to your user.

Identities: the T|X's address comes from its image, so two clones of one T|X image look like the same device. Use images with different addresses, or mix models. The E2, Zire 72 and TG50 are given a new address each time they connect, so trusted devices don't carry over. The Zire 72 makes one up the first time and keeps it in the session, so don't copy a session to run two.

Tested: discovery, sending a Memo or file by Bluetooth (OPP), PIN and Trusted Devices on all four, and serial (SPP) on the T|X, E2 and TG50. TG50 payload transfers aren't checked on Android. Other Bluetooth networking (LAN access, PAN) and other profiles aren't supported.


### Replay GPS over Bluetooth

On the Linux desktop, start a machine with Bluetooth and open **Connections**. Set **Bluetooth** to **GPS receiver…** and choose an NMEA replay file. When the status says the receiver is ready, turn Bluetooth on in the guest and pair with **Frond GPS** using PIN 1234. In Windows Mobile, set your map app to use the outgoing Bluetooth serial port.

The replay starts when the guest opens that port. Change the Bluetooth choice to detach the receiver. Closing the machine also detaches it. See the [NMEA replay format](developer-reference.md#bluetooth-gps-replay) if you're making your own file.

## Windows and macOS

The Windows installer (`Frond-*-setup.exe`) and zip are for 64-bit Windows, and the dmg is for Apple silicon and Intel Macs with macOS 15 or newer. They're made as is and I haven't tried them. They aren't signed, so Windows asks before running the installer, and on a Mac you right-click Frond and pick Open the first time. Host serial ports, the NetLib redirect, Bluetooth between machines on one computer, 68k HostLink and the debugger aren't in these builds yet.

## Availability and limits

What each device has, beyond the [Devices](#devices) table. The additional CLIÉs, Acer s11, HandEra, Legend and Palm wireless models have their own [68k Palm table](#additional-68k-palm-devices). The Zodiac and the Danas are under [Device notes](#device-notes). See [Sharp Zaurus SL-C3000](#sharp-zaurus-sl-c3000) for the Zaurus and [Apple Newton](#apple-newton-and-compatible-machines) for the Newtons. The SIBO models are in their own table below. Blank means the device doesn't have it, or Frond doesn't offer it yet.

| | T\|X | E2 | E3 | Zire 31 | Z22 | Zire 72 | TG50 | CLIÉ NX60, NX70V, NX73V, NX80V and NZ90 | Zodiac 1 and 2 | 68k Palms | CLIÉ T415 | Dana, Dana Wireless | Treo 600 | Treo 650 | Tungsten T and T2 | Tungsten E | Zire 21 | Zire 71 | Tungsten C | Tungsten T3 | Tungsten T5 | LifeDrive | CLIÉ TJ25, TJ27, TJ35 and TJ37 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Sound | yes | yes | yes | yes | speaker tones | yes | yes, see below | yes | yes | yes, piezo | yes | yes | yes | yes | yes | yes | buzzer tones | yes | yes | yes | yes | yes | yes on the TJ35 and TJ37, tones and alarms on the others |
| Low-latency audio | yes | yes | yes | shorter queue | | yes | shorter queue | shorter queue | | | | | | shorter queue |  | | | | shorter queue | shorter queue | shorter queue | shorter queue | |
| Microphone | | | | | | yes | yes | yes | | | | | not emulated yet | yes | yes | | | | yes, for installed apps | yes | | yes | |
| Network | Virtual Wi-Fi, IR and Bluetooth dial-up | Virtual Wi-Fi card, IR and Bluetooth dial-up | | IR dial-up | | Virtual Wi-Fi card, IR and Bluetooth dial-up | IR and Bluetooth dial-up | IR dial-up, CF Wi-Fi card on the NX73V and NX80V | IR and Bluetooth dial-up | Direct PPP, modem and IR dial-up where supported | Direct PPP, IR dial-up | USB Wi-Fi adapter (Dana), built in (Dana Wireless), IR dial-up | | GSM GPRS or Sprint 1x |  | | | | Virtual Wi-Fi | | Bluetooth dial-up | Virtual Wi-Fi, Bluetooth dial-up | Virtual Wi-Fi on the TJ37, IR dial-up |
| Serial port | yes | yes | yes | not offered | not offered | not offered | yes | yes | yes | yes | yes | not offered | not emulated yet | yes | yes | | | yes | yes | yes | yes | yes | not emulated yet |
| USB HotSync | yes | yes | yes | yes | yes | yes | yes | yes | yes | m125, m130, m500, c500, m505, m515, m520 | yes | | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes |
| Infrared beaming | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes, not the Pilots and PalmPilots without the 2 MB Upgrade | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes |
| Infrared keyboard | yes | yes | yes | yes | yes | yes | yes | yes | | | | | | |  | yes | yes | yes | | | yes | yes | |
| Mobile phone (infrared) | yes | yes | | yes | | yes | yes | yes | yes | yes | yes | yes | | yes | yes | | | | | | | | yes |
| Dial-up modem | | | | | | | |  | | yes, not m100, m105 | | | | |  | | | | | | | | |
| Bluetooth | yes | yes | | | | yes | yes |  | yes | | | | | yes | yes | | | | | yes | yes | yes | |
| Camera | | | | | | yes | | yes, not the NX60 | | | | | yes, still pictures | yes |  | | | yes, still pictures | | | | | TJ27 and TJ37 |
| Hold | | | | | | | yes | yes | | | | | Silent switch | Silent switch |  | | | | | | | not emulated yet | yes |
| Card | SD | SD | SD | SD | none | SD | Memory Stick, Pro | Memory Stick, CompactFlash on the NX73V and NX80V | two SD | SD or MMC on the m125, m130, m500, c500, m505, m515, m520, else none | Memory Stick | two SD or MMC | SD, up to 1 GB | SD | SD (SDSC) | SD, up to 1 GB | none | SD, up to 1 GB | SD, up to 2 GB | SD, up to 1 GB | SD, up to 2 GB | SD, up to 2 GB, and a 4 GB drive inside | Memory Stick, Pro |

| | Visor family | Treo 90 | Treo 180, 180g and 270 | Treo 300 |
|---|---|---|---|---|
| USB / serial | USB HotSync except Solo, serial | USB HotSync, serial | USB, serial | USB, serial |
| Infrared | yes | yes | yes | yes |
| Mobile phone (infrared) | Platinum, Edge, Prism, Neo and Pro | yes | yes | yes |
| Card | Springboard | SD or MMC | | |
| Network | PPP and supported Springboard modules | PPP | PPP, GSM circuit data on 180 and 180g, GPRS on 270 | PPP, virtual CDMA 1xRTT |
| Web pages in Blazer | | | yes | yes |
| Input | Graffiti | QWERTY | QWERTY, Graffiti on 180g | QWERTY |

| | X51v | h4350 | rx1950 | rx5915 | iPAQ 210 | Microsoft Device Emulator | Zaurus SL-C series | SL-5500 | SL-6000L | HP 360LX | Psion Revo family | Psion 5mx family | Series 5 | Osaris | Geofox One | Nokia 770 | Nokia N800 | Nokia N810 | Nokia N900 |
|---|---|---|---|---|---|---|---|---| --- |---|---|---|---|---|---| --- | --- | --- | --- |
| Sound | yes | yes | yes | yes | yes | yes | yes | buzzer and headphones | yes | yes | yes | yes | yes | buzzer | yes | yes | yes | yes | yes |
| Low-latency audio | | shorter queue | shorter queue | shorter queue | shorter queue | | shorter queue |  | shorter queue | | | | | | |  |  |  |  |
| Microphone | yes | yes | yes | yes | yes | yes | SL-C700 to SL-C860 | external | yes | | | yes | yes | | yes | yes | yes | yes | yes |
| Network | Virtual Wi-Fi | Virtual Wi-Fi | Virtual Wi-Fi | Virtual Wi-Fi | Virtual Wi-Fi, CF Ethernet | CS8900, NE2000, GSM on supported images | CF network card, IR dial-up |  | Virtual Wi-Fi | Serial and PC Card dial-up, PC Card Ethernet | IR and dial-up modem | IR and dial-up modem | IR and dial-up modem | IR and dial-up modem | IR, serial and PC Card dial-up | Virtual Wi-Fi | Virtual Wi-Fi | Virtual Wi-Fi | Virtual Wi-Fi |
| Serial port | ActiveSync, RAPI 1 | ActiveSync, RAPI 1 | ActiveSync | | | COM1–3, ActiveSync on COM1 | SL-C700 to SL-C860 |  | yes | yes | yes, the dock | yes | yes | yes | yes |  |  |  |  |
| USB HotSync | ActiveSync | not offered | ActiveSync | ActiveSync | ActiveSync, USB serial route | | PC Link | PC Link on 3.10 | PC Link | | | | | | |  |  |  |  |
| ActiveSync over DMA | | | | | | yes | |  |  | | | | | | |  |  |  |  |
| Infrared beaming | yes | yes | yes | | | UART2 with guest driver | yes |  | SIR | yes | yes | yes | yes | yes | yes |  |  |  |  |
| Mobile phone (infrared) | | | | | | | yes |  |  | | yes | yes | yes | yes | yes |  |  |  |  |
| Dial-up modem | | | | | | | |  |  | yes | yes | yes | yes | yes | yes |  |  |  |  |
| Card | SD and CompactFlash | SD | SD | SD | SD, SDHC and CompactFlash | Folder share | CompactFlash and SD | CompactFlash and SD | SD, main CF and jacket CF | CompactFlash, PC Card | none | CompactFlash | CompactFlash | CompactFlash | PC Card | RS-MMC | SD and SD | miniSD and iNAND | microSD and eMMC |
| Bluetooth | yes | yes | | yes | OPP | | |  |  | | | | | | | yes | yes | yes | yes |
| USB dock | | | | | flash drive, keyboard, mouse, printer | | |  | read-only flash drive | | | | | | |  |  |  |  |

The Psion Revo family is the Revo, Revo Plus and 618c. The Psion 5mx family is the Series 5mx, Ericsson MC218 and Series 5mx Pro.

| SL-A300 | Availability |
|---|---|
| Storage | SD and optional CF backpack |
| USB | PC Link file transfers with stock 1.50. |
| Infrared | Stock driver and local infrared endpoint. Stock beaming remains unverified. |
| Audio | Speaker and headphone playback in stock Sound Settings. Microphone input is emulated. |
| Sessions | Saves and reopens the calibrated Qtopia launcher. |

| SL-B500 and SL-5600 | Availability |
|---|---|
| Storage | SD and CompactFlash |
| USB | PC Link file transfers in USB (TCP/IP) mode |
| Audio | Speaker and headphones. The SL-5600 also records to SD in Voice Recorder. |
| Serial and infrared | Serial and infrared endpoints |
| Sessions | Saves the stock Qtopia session and its NAND. |

| Jornada | Screen and input | RAM | Engine | Sessions |
|---|---|---|---|---|
| 720 | 640×240 colour touchscreen and keyboard | 32 MiB | Exact | Windows CE 3.0 |
| 728 | 640×240 colour touchscreen and keyboard | 64 MiB | Exact | Windows CE 3.0 |
| 820 | 640×480 colour display, keyboard and touchpad | 16 MiB | Exact | Windows CE 2.11 |

| | Series 7 | netBook | netPad |
|---|---|---|---|
| Sound and microphone | yes | yes | yes |
| Serial and slow infrared | PLP, beaming and printing | PLP, beaming and printing | PLP, beaming and printing |
| Network | PC Card modem | PC Card modem, Dacom Ethernet or WaveLAN, one at a time | WaveLAN tested on German 174, GSM/GPRS on English 247, one at a time |
| Storage | CompactFlash and ATA PC Card | CompactFlash and ATA PC Card | MMC, 8 to 64 MiB |
| Power controls | Lid, On/Off and Notify | Lid, On/Off and Notify | On/Off |
| Barcode scanner | | | Symbol SSI |
| Fast IR dock | | | greyed out |

| SIBO model | Storage | Sound | Infrared | Serial |
|---|---|---|---|---|
| Series 3 and Pocket Book | two SSD slots | buzzer and dial tones | | 3-Link |
| Series 3a and Pocket Book II | two SSD slots | speaker and microphone | | 3-Link |
| Series 3c and Series 3mx | two SSD slots | speaker and microphone | beaming and printing | Honda cable |
| Siena | one slot in the external SSD drive | buzzer | beaming and printing | Honda cable |
| Workabout | two SSD slots | buzzer | | LIF dock and expansion connectors |
| Workabout MX | two SSD slots | buzzer | beaming and printing | LIF dock and expansion connectors, modem with PPP |

| | PIC-2000 | Envoy |
|---|---|---|
| Sound and microphone | yes | |
| Infrared beaming | yes | |
| Dial-up modem | yes, PPP | |
| Radio modem | | not offered |
| Serial | Magic Bus, Frond Link | Magic Bus, Frond Link |
| Card | PC Card, SRAM | PC Card, SRAM |
| Sync Manager | Sync, needs the Frond Link package | Sync, needs the Frond Link package |

| | Sony Ericsson P800 | Sony Ericsson P900 | Sony Ericsson P910i |
|---|---|---|---|
| Organiser | Flight mode | Flight mode | Flight mode |
| Input | touch, jog dial, flip keypad | touch, jog dial, flip keypad | touch, jog dial, flip keypad, thumb keyboard |
| Card | Memory Stick | Memory Stick | Memory Stick and Pro |
| App audio | MP3, MIDI and ring tones | MP3, MIDI and ring tones | MP3, MIDI and ring tones |
| Infrared beaming | contacts | contacts | contacts |
| Bluetooth | discovery, pairing and contact beaming | discovery, pairing and contact beaming | discovery, pairing and contact beaming |
| PC Link files | cable | cable | cable |
| Install, backup and restore | cable | cable | cable |
| Sync Manager | Contacts, Calendar and Tasks | Contacts, Calendar and Tasks | Contacts, Calendar and Tasks |
| Calls, texts and picture messages | on Frond's own network | on Frond's own network | on Frond's own network |
| Mobile data | GPRS on Frond's own network | GPRS on Frond's own network | GPRS on Frond's own network |
| Printer | unavailable | unavailable | unavailable |
| Camera capture and Java | unavailable | unavailable | unavailable |

### Device notes

#### Handspring Visor and Treo

The Handsprings use the Exact engine. The Treo 90 takes [SD or MMC](#zodiac-and-68k-palm-cards). The Treo 180g has a Graffiti area, and the other Treos have a keyboard strip. On the GSM Treos, call or text **202-555-0102** from the stock apps. Frond’s simulated test line answers the call or sends back a confirmation text. The 180 and 180g make data calls the way a real one did after "Configure your Treo": Frond puts in carrier settings for its network at each reset if they are missing, so the stock **Wireless Internet** service in Prefs > Network and Blazer work as they come. A machine saved before this gets them at its next reset. A service with any phone number you type, for example 555-0100, and Connection **Wireless Modem** works too. On the 180g, use the updater ROM: Blazer crashes on the 3.3H1 pack's 180g image. The CDMA Treo 300 can make a simulated outgoing call and run virtual IOTA activation. On the 180, 180g, 270 and 300, **Display → Open lid** or **Close lid** moves the flip lid, and the 270's keyboard lights up with its backlight. Call audio isn't emulated yet. For the Visor's Springboard slot see [Visor Springboard modules](#visor-springboard-modules).

For 1x data on the Treo 300, hold **Power** for about three seconds to turn wireless on. The phone comes already activated on Frond's virtual Sprint network, so it goes straight back to the Launcher. Open **Prefs → Network**, keep the **Sprint PCS** service and tap **Connect**. It dials `#777` and signs on, and **Disconnect** ends the call. Network apps then reach the internet, and services listening on the host loopback address as `10.0.2.2`. Blazer loads pages through Frond, see [Web pages](#web-pages).

#### Pilot and PalmPilot

Choose **Pilot 1000** for 128 KiB of RAM or **Pilot 5000** for 512 KiB. Both use the same Palm OS 1.0 ROM. The PalmPilot Personal has 512 KiB and the Professional has 1 MiB. Each uses its own Palm OS 2.0 ROM.

All four have serial cradle HotSync, piezo sound and a greyscale screen with contrast. Hold the power button to toggle the backlight on the Personal or Professional. The Professional has the Palm OS Network panel for PPP.

On the Pilot 1000 and 5000, tap the Menu silkscreen button and choose **Edit → Keyboard** to open the onscreen keyboard.

On Linux, set the serial port to PTY and use `PILOTRATE=57600 pilot-xfer -p /dev/pts/N -l`, then press the cradle HotSync button in Connections. For modem HotSync, assign a Sync Manager profile and set the serial port to **Modem**. On the Pilot 1000 and 5000, open **Modem Setup** in **HotSync**, select **Megahertz** and enter 4687962 in the phone number field. On the PalmPilot Personal or Professional, tap **Enter phone #** in **HotSync** and enter 4687962. Tap **Modem Sync** to start the backup.

For the Palm 2 MB Upgrade, choose **Pilot 1000/5000 with 2 MB Upgrade** or **PalmPilot with 2 MB Upgrade** and use the Palm OS 3.0 ROM from the card's updater. Both have 2 MiB of RAM, infrared beaming and writable flash. Flash changes are kept in the session. The original Pilot has no backlight.

#### Other Palm OS devices

The T|X plays videos in Media. On a slower computer use the Fast engine for it. HotSync over its serial port isn't tested.

The Zire 72 has no serial port, same as the real one. Its Camera shows a test pattern, a picture or the phone's front or back camera on Android, or a webcam on Linux desktop: pick it in the Camera row of the Display panel or sheet (Webcam is greyed when there is no /dev/video device you can open). It goes back to the test pattern on a save, sleep, or when the webcam goes away or the app is left, and the row says why. Video isn't tested with a picture or camera. Its microphone is the built-in one that Voice Memo uses, with no choice of input.

The TG50 plays beeps, alarms and Sony Voice Recorder audio. Its early Palm OS 5 has no standard Palm SndStream, same as the real one, so SunVox needs Modern Clie Audio 2 installed first. The remote control, MagicGate and Memory Stick audio aren't there yet. Serial works at 9600, 57600 and 115200 baud. HotSync over the serial port isn't tested on it.

The Tapwave Zodiac plays sound and takes two SD cards, see [Zodiac and 68k Palm cards](#zodiac-and-68k-palm-cards). It has infrared beaming, Bluetooth (tested with sending files and InkStorm multiplayer) and HotSync over USB or the serial cradle, each to a PTY or TCP port. In Connections, turn on **Cradle attached** to dock the Zodiac, then use **HotSync** to press the cradle button. A connected virtual USB cable also docks the Zodiac. Bluetooth dial-up and Network HotSync use the [virtual mobile phone](#mobile-phone-over-bluetooth).

The 68k Palms, from the Palm III to the m520, the Dana and the CLIÉ T415, run in their own runner, `frond-68k`, on Linux and Android. They have a backlight, serial with the cradle's HotSync button, infrared and, on the grey ones, the screen contrast. Serial HotSync is tested with pilot-link on a 68k Palm (install, fetch, backup). Networking is PPP over the serial port or the dial-up modem, see [68k Palm serial and PPP](#68k-palm-serial-and-ppp). They have no Fast engine and no Bluetooth or Wi-Fi, as on the real ones. The m125, m130, m500, m505, m515, m520, WorkPad c500 and CLIÉ T415 also support USB HotSync. The m520 can time out on writes larger than its 8 KiB HotSync queue. The m125, m130, m500, c500, m505, m515 and m520 have an SD or MMC slot, the others have no card. The IIIc, m130, m505, m515 and m520 have colour screens, the rest are grey. The grey ones show the backlight as a green panel. The debugger works with prc-tools' gdb, see [68k Palms](developer-reference.md#68k-palms-frond-68k).

The AlphaSmart Dana has the wide screen, the built-in keyboard, sound, infrared beaming and the IR phone, two SD or MMC slots and a USB port for a printer or a USB Wi-Fi adapter, on Linux and Android. The Dana Wireless has the same, with Wi-Fi built in instead of the adapter. See [Dana screen and keyboard](#dana-screen-and-keyboard), [Dana USB port](#dana-usb-port), [Dana Wireless](#dana-wireless) and [Dana IR phone](#dana-ir-phone). Its USB computer link is there through the native localhost debug path, and the app's USB computer controls stay greyed out. Peer to Peer (ad hoc) Wi-Fi finds nobody. On Android a Dana session with cards in it can't be copied or imported yet, but each card can still be exported.

The HP iPAQ rx1950 runs Windows Mobile 5, with sound, the microphone and an SD card. Its Wi-Fi joins Frond's access point in the Virtual Wi-Fi network mode, and infrared beams files to another rx1950 or a Palm OS device. It connects to Sync Manager over USB or the serial cable. On Linux, it can also use SynCE. See [ActiveSync](#activesync). It has no Bluetooth, same as the real one. The installed program list isn't done yet.

Microphone (Zire 72, TG50, NX60, NX70V, NX73V, NX80V, NZ90 and the iPAQs) is off each time it starts. Turn it on under Microphone in the ⋮ menu (Android) or the Machine menu (Linux) while the machine runs. Android asks for permission the first time and arms it when you return to the device. Saving, file work, stopping, reset, sleep and leaving the app turn it off again. On Linux, hiding the device window does too.

### Psion SIBO

In **Add machine → Psion**, choose a model and its stock ROM. The importer also identifies the model from the image. It checks the exact ROM contents.

| Model | Stock ROM | RAM choices |
|---|---|---|
| Psion Series 3 | 512 KiB English 1.91F (14 June 1994) | 128 or 256 KiB |
| Acorn Pocket Book | 512 KiB Acorn 1.91F | 256 KiB |
| Psion Series 3a | 2 MiB English 3.40F | 256 or 512 KiB, 1 or 2 MiB |
| Acorn Pocket Book II | 2 MiB Acorn 1.30F | 256 or 512 KiB, 1 or 2 MiB |
| Psion Series 3c | 2 MiB English 5.20F | 1 or 2 MiB |
| Psion Series 3mx | 2 MiB English 6.16F | 1 or 2 MiB |
| Psion Siena | 1 MiB English 4.20F | 512 KiB or 1 MiB |
| Psion Workabout | 2 MiB English 2.40F | 256 or 512 KiB, or 1 MiB |
| Psion Workabout MX | 2 MiB English 7.20F | 2 MiB |

- Pick **3-Link ROM (optional)** when adding a Series 3, Series 3a or either Pocket Book. Supply the raw 128 KiB pod ROM for the original Series 3's stock Remote Link. The original Pocket Book also accepts the stock 512 KiB **Acorn Spell SSD**. It stays protected in slot A.
- Use **Display → Show keyboard** to show the case keys or **Screen only** for the LCD by itself. On the clamshells Alt is Psion or Acorn, and Esc is On/Esc. The Siena has On/Clear. The Workabouts have their own keypad and controls for typing or scanning a barcode. To use the original Workabout's laser keypad, choose **LIF dock and integrated laser** when adding it.
- **Original** runs at the board's clock rate. **Exact** uses the V30 interpreter. **Fast** reuses decoded ROM blocks and uses the same peripheral clock. A saved session keeps the ROM and the RAM that holds guest files and settings. Reopening it boots with that RAM. A soft reset keeps it and a hard reset clears it. Saved SSD packs are separate from RAM.
- In **Storage**, use **New SSD…** to make a named RAM, Flash I or Flash II pack. Open the SSD door, insert or eject a pack in its slot, then close the door so the guest sees the change. Format a blank pack in the guest before using it. The Siena has one slot in the external drive. Export keeps the packs and their slot assignments with the machine.

#### SIBO PC link

To install Comms and Script on a Series 3a or Pocket Book II, add the machine with a 3-Link ROM. From the guest's System screen, press Psion+I (Acorn+I on the Pocket Book), select disk C and choose `Comms.app` or `Script.als`.

Open Remote Link from the guest's System screen if it has that option. On the Series 3 and later clamshells, Psion+L opens its settings. Set Remote Link to On, set the baud rate and press Enter. On a Workabout, set the connector in Frond to match the port the guest uses. The original Workabout's LIF dock is port C.

On Linux, install plptools, then run `make frond-plp` once in the checkout. In Frond set **Connections → Serial port → Terminal (PTY)** and pass the path it shows to the helper. Set the same baud rate as in the guest. For example, for a Series 3a at 19200:

```sh
python3 tools/frond-plp.py /dev/pts/N --baud 19200
```

In another terminal run `plpftp dir M:/` to list the RAM drive. The original Series 3 uses 9600 baud and the RFSV16 file service. The 3c works at 57600, the Siena and original Workabout at 19200, and the 3mx at 115200. Some plptools clients report an owner-info error even when directory listing works. The original Series 3 uses an older protocol, so use a client with RFSV16 support.

For your own serial peer, choose a connection in **Serial port**. On Linux, the native runner also takes `--serial tcp:PORT` for a loopback listener or `--serial unix:PATH` for a local socket. The Serial port can also be used for a modem or a raw printer. Turn Remote Link off first to free the port. Frond's built-in C: Files, SIS installation and Sync Manager use the ARM Psion protocol.

#### 3Fax on the Series 3a

Add a Series 3a with at least 512 KiB of RAM and choose the raw 1 MiB **3Fax ROM** in Add machine. Leave the 3-Link ROM field empty. In the guest's System screen press Psion+I, choose disk C and install `Fax3.app`. Open Fax, make a message and queue it for sending.

Frond answers the call locally and saves each transmitted page as a TIFF. Open **Messaging Centre → Faxes** on desktop or Android to find and export the pages, including when the machine is stopped. On desktop, you can also open a page in your image viewer. The pages and ROM stay with a portable session. With the native runner, `--3fax-rom` attaches an image for that launch.

### Nokia 9300

| Feature | Availability |
|---|---|
| Inner and cover screens | Keyboard and cover keypad with lid switching. Backlight levels are unavailable |
| Battery and charging | Maximum, set level or host battery |
| Phone and mobile data | Calls, SMS, MMS and GPRS on Frond’s virtual network |
| 9300i and 9500 Wi-Fi | Connect to Frond from the phone’s wireless LAN settings |
| 9500 camera | Take still photos in Camera on the cover screen |
| Audio | Speaker and microphone. Headset and earpiece routing are unavailable |
| USB PC Link | Contacts, appointments, tasks and files in Sync Manager |
| Apps, phone storage and backup | The phone’s own installer and File manager. Frond’s application and backup controls are unavailable |

### Nokia E90

| Feature | Availability |
|---|---|
| Inner and cover screens | Keyboard, cover keypad and lid switching. Backlight levels are unavailable |
| Battery and charging | Maximum, set level or host battery |
| Phone | Calls, messages and mobile data are unavailable |
| Sound, microphone and headset | Unavailable |
| Cameras, GPS, infrared, Bluetooth, USB and Wi-Fi | Unavailable |
| microSD and sync | Unavailable |
| Apps, phone storage and backup | The phone’s own installer and File manager. Frond’s application, file and backup controls are unavailable |

### Psion Revo

The Revo, Revo Plus and 618c run EPOC R5 from the ROM file, with no NAND and no card. They have sound (the speaker and the buzzer, no microphone), infrared, the dock's serial port, a battery and a red charge light, and no backlight, Bluetooth, USB or Wi-Fi. Fast is the default engine, and Exact is there too. The speed setting works as on the other ARM devices. The screen doesn't rotate.

- Revo Plus: it has a Model setting, Revo Plus or Diamond Mako. The Mako has the US locale and key legends. A running machine takes a change at its next start; on the desktop it is in the Display panel too.
- 618c: it starts in Chinese. Switch input with Fn+R for English, Fn+H for Zhuyin, Fn+J for Cangjie or Fn+T for Pinyin. You can also tap the A icon at the bottom right. In Pinyin, type a syllable followed by its tone number. Type `ni3` for candidates including 你.
- Desktop: the window draws the Revo with its icon bar and keyboard. Click the screen, the icons round it and the keys, or type. Esc is On and wakes it, Backspace and Delete are Del, Alt is Fn and Menu or F1 is Menu. Ctrl shortcuts go to the Revo.
- Android: tap the screen and icons, or type on the phone's keyboard or an attached one. The letters, digits and the Revo's symbols are typed, with Shift or Fn for the ones on shifted keys. Characters the Revo has no key for are dropped. The Show keyboard row draws the Revo's keyboard, on Linux too (Display panel and Edit settings).
- Beam, on Android, and Infrared on Linux: Off, Mobile phone, Printer or a connection. See [Mobile phone over infrared](#mobile-phone-over-infrared) and [Printing over infrared](#printing-over-infrared).
- Serial is the dock port: Off, Modem, Printer, Printer via PC or a connection on Android, and on Linux also the endpoint choices.

Install, files and backup run over the PLP link on the dock port. Leave Frond's Serial setting on Off and the Revo running. In the Revo's System screen, open Tools > Remote link (Ctrl+L) and leave it set to Cable at 115200. A job that fails leaves C: as it was.

- Install: Install on Linux and **Applications** on Android take a `.sis` file up to 16 MB. They read EPOC R5 `.sis` files with simple file lists. Ones with options, conditions or Unicode, and EPOC 6 ones, are refused. Files go to C:, and programs the `.sis` runs on install go last.
- Files: see [Files](#files). On C: you work with paths like `/Documents/Notes`.
- Back up…: in the Storage panel on Linux and the **C: drive** part of the Storage sheet on Android. Pick a folder. Frond closes the programs that have files open, copies the files on C: to it with a `backup.txt` and starts the programs again. It lists files that were in use or disappeared during the backup. On Android the backup goes in a new folder, named after the machine and the time, inside the one you pick.
- Restore…: pick a folder with a `backup.txt`. It asks first, then writes the files back and restarts the programs.
- Sync: see [Psion sync](#psion-sync).
- PLP link: Frond answers the Revo's link on the dock port itself, for Files, Install, Backup and Sync. Frond's own jobs and Serial can't use the port together.
- External PLP on Linux: install plptools, then run `make frond-plp` in a Frond checkout. In Connections, set Serial to Terminal (PTY) and run `python3 tools/frond-plp.py /dev/pts/N` with the path Frond shows. The helper runs `ncpd` in the foreground and supplies the modem lines for that PTY. Use `plpftp` in another terminal. If port 7501 is in use, pick another port with `--port` and pass it to `plpftp -p` too.
- Online through an infrared phone: set Beam or Infrared to Mobile phone. In the Revo's Control panel turn smart dialling off in the dialling settings, dial any number from Email and Frond answers as a phone with a modem, with PPP to the network, as on the other devices.
- Online through the dock modem: turn the Revo's Remote link off first, since it uses the same port. In its Control panel, Modems, make a new modem with Connect via Serial and make it the current one, turn smart dialling off, set Serial to Modem, then dial any number. See [Dial-up modem](#dial-up-modem).
- Printing: use Printer over infrared, set Serial to Printer and print to the serial port from the Revo's print setup, or set Serial to Printer via PC and select Printer via PC in the Revo's print dialog. Frond offers Print, Save as PDF and Save raw file in the same print panel. Jobs with unsupported drawing commands can be saved as raw files. Changing Serial while a print is still coming in asks first, as it cuts the print off.
- Battery: the battery setting moves the Revo's level, which shows after about 16 seconds. Level 0 on battery switches it off, and On wakes it again.
- **Display → Close case** or **Open case** operates the case switch. Set the guest's switch-off and switch-on behaviour in the Control panel under Switch on/off.

### Psion Series 5mx family

Choose a model under **Add machine → Psion**. The Series 5mx takes the 16 MiB UK EPOC 1.05 (260) ROM or the 9.6 MiB OEM English 1.05 (254) ROM. The Ericsson MC218 takes the 12 MiB English 1.05 (259) ROM. Both start at their stock System or Desktop screen.

For the 32 MiB Series 5mx Pro, choose the 128 KiB v1.09 bootloader. Choose **OS image** and pick `SYS$ROM.BIN` to make a 32 MiB FAT16 boot card, or choose **CompactFlash boot card** and pick a raw card image with that file in its root. The qualified OS images are stock German 1.05 (319) and the community-patched English 319. German uses QWERTZ and English uses UK QWERTY. The v1.08 bootloader and other Series 5mx and MC218 ROM builds are outside the qualified set.

- **Storage → CompactFlash** has card creation, import, insert, eject, Files and raw image export. EPOC mounts the card as D:. Use Files when the card is out of the running device. New cards are FAT16. Guest transfers have been checked with 32 MiB cards.
- **Display → Screen only** gives the LCD the whole device area. Turn it off to use the printed app shortcuts and the three recorder buttons at the top. On an attached keyboard, Insert is Record, Home is Play and Page Up is Stop. Fn+Space toggles the backlight.
- **Display → Close case** or **Open case** operates the case switch. Set the guest's switch-off and switch-on behaviour in EPOC. Battery settings include External power. Turn on Microphone when you want to record: in the Display panel on Linux, or in the ⋮ menu on Android.
- The Psion Revo instructions for `.sis` installs, C: Files, backup, sync, modem and printing also apply. On German Pro firmware, open Extras → Kommunikation (Strg+T) to set the Cable link. [Psion Revo](#psion-revo)
- For a Pro recovery, keep the boot card or an exported copy. A soft reset can restart the OS already in RAM. A hard reset clears C: and starts the bootloader again. If the boot card is missing or unusable, insert a working one with Storage and let the loader retry. The v1.09 loader can also receive the OS by serial YMODEM at 115200 baud.

### Psion Series 5, Oregon Osaris and Geofox One

Choose the model under **Add machine → Psion**, then import its ROM.

| Device | Stock ROM | RAM |
|---|---|---|
| Psion Series 5 | 6 MiB EPOC 1.01 (145), English, German, Italian or Dutch | 4 or 8 MiB |
| Oregon Osaris | 8 MiB EPOC 1.02 (209), English or French | 4, 8 or 16 MiB |
| Geofox One | 8 MiB EPOC 1.01 (146), English | 4 or 16 MiB |

Frond also takes the known 6 MiB English Series 5 build 113 dump. It reconstructs two missing pieces of kernel and file loader code when opening the machine and keeps the original dump in the session. The Series 5 and Osaris choose their keyboard from the ROM. Geofox has a UK or US keyboard setting and starts with UK on a new machine.

- Sessions keep the ROM, C: drive, RAM size and card state. Save before changing engines. Soft reset keeps C:. Hard reset clears C:. Keep the card sidecar with the session when moving the machine.
- D: is CompactFlash on the Series 5 and Osaris, and an ATA PC Card on the Geofox. Use **Storage** to create, import, eject or export the card. Eject it before opening its Files.
- The Series 5 uses the same Screen only, case switch and recorder shortcuts as the 5mx. The Osaris has a buzzer, printed tap zones and a case switch. Press Esc/On if the Osaris stays asleep when the case opens.
- The Geofox uses a pointer. Move the mouse and left-click to select, or drag and tap on a touchscreen. Right-click sends the pointer's Menu action. The Geofox's Power and Backlight keys are on its keyboard.
- On the Geofox, switch off before simulating new main cells. Change the battery level from empty to charged while off external power, then press Power.
- Osaris backup and restore keep Time and Calculator open and reopen the documents in other apps after the job.
- The Psion Revo instructions cover Cable and Infrared Remote Link, SIS installs, C: Files, backup, printing and dial-up. Assign a machine in Sync settings to sync Agenda. On the Geofox, open Agenda after a sync that changes alarms. [Psion Revo](#psion-revo)
- To use a Geofox PC Card modem, eject the storage card and choose **Insert PC Card modem** in **Storage**. In EPOC Comms, open **Setup** and select **Serial port 1**. Use external power with the stock modem settings. For manual Hayes dialling, turn off **Add LF to outgoing CR** under **Tools → Translate codes**. Reopening a saved machine keeps the modem inserted and drops the call.
- To dial from Web, install Message Suite 1.50 and the Geofox-One Messaging Patch for v1.5. In **Control panel → Modems**, edit **Psion Travel Modem** and set **Connect via** to **Serial (port 1)**. Under **Handshaking**, turn off **Terminal detect (DSR/DTR)** and **Carrier detect (DCD)**. Set a location in **Dialling**. In **Internet**, add a dial-up service with smart dialling and manual login off. Use `12` for the number and `guest` for the username and password. Leave **Use login script** off. In Web, choose **File → Open location** to dial and **File → Disconnect from Internet** to hang up.

### Psion Series 7, netBook and netPad

Choose the model and its firmware under **Add machine → Psion**. The Series 7 takes 16 or 32 MiB of RAM, the netBook 32 or 64 MiB and the netPad 16, 32 or 64 MiB. Choose a reflective or transflective netPad panel and a landscape or portrait case. For an upright picture with the case in portrait, also turn the screen in EPOC.

- The Series 7 takes a full 754 or 756 ROM. `Rom_4mb.img` is the Series 7's update for build 754. Run its accompanying updater inside EPOC.
- For the netBook, select the boot flash and **OS image**. Frond puts `OS.IMG` in the root of a new 32 MiB FAT16 CompactFlash card, or on a copy of the raw card you choose. The stock loader installs EPOC in RAM. A soft reset can reuse the OS in RAM. A hard reset clears C: and loads EPOC from the card again, so keep the boot card or an exported copy.
- **Storage** shows CompactFlash as D: and an ATA PC Card as E: on the Series 7 and netBook. On the netPad it shows MMC as D:. Eject a card from the guest before opening its Files on the host.
- Use the Series 7 and netBook keyboards or your host keyboard. Tap the printed icons beside the LCD for EPOC shortcuts. On the netPad use the navigation disc and the icons next to the screen. Its On/Off button is in the running machine controls.
- See [Psion Revo](#psion-revo) for the PLP link, SIS installs, C: Files, backups and printers. Contacts and Agenda sync passed on the Series 7 and netBook. Contacts passed on the German netPad, where the available Agenda app exits on launch.
- For the Series 7 or netBook modem, eject the ATA card and turn on **PC Card modem** in **Connections**. On the netBook, **PC Card Ethernet** (Dacom) and **WaveLAN Wi-Fi** use the same slot. Series 7 WaveLAN is greyed out because the stock ROM has no WaveLAN driver.
- netPad **GSM/GPRS** uses the English 247 firmware. Turn it on in **Connections**, then connect using EPOC's Internet settings. It shares its internal slot with WaveLAN. Reopening a session keeps the modem inserted. Connect again in EPOC to start a new call.
- To send a barcode to a netPad scanner app, turn off Cable Remote Link in EPOC and choose **Scan barcode** in Frond.
- netPad WaveLAN was tested on German 174. In EPOC, use **Ethernet → New → Settings from file** and choose the `Lucent.ETH` preset to get the radio settings. The Fast IR dock stays greyed out. The normal infrared link uses SIR.

### Magic Cap

Import the 4 MiB PIC-2000 or Envoy 1.0 ROM as one firmware file. Envoy pt4 is a comparison build and needs Allow unsupported ROMs. Frond rejects the known damaged PIC-1000, HIX-300 and Envoy mc31-b10 dumps.

Frond Link requires an SDK-built Frond Link guest package, supplied separately. In Applications, insert the package, open Frond Link from the guest Hallway, then connect. Insert a package card to list and install its packages. The PIC-2000 also supports package deletion. Insert an SRAM image in Storage to make a backup. Use the guest Storeroom to restore a backup. Inserted images are mounted copies. Export the card to save its current contents, then suspend the machine before ejecting it. Disconnect Frond Link before routing the Magic Bus serial port to another host program. Sync in the running bar syncs with the assigned Sync Manager profile, and like the other Frond Link controls it needs the package.

## Troubleshooting

- Gaps in sound on a PipeWire desktop: check that PipeWire's real-time threads get priority. `systemctl status rtkit-daemon` and `ps -eLo pid,tid,cls,rtprio,comm | grep -E 'pipewire|data-loop|frond'` show it.
- If `journalctl --user -u pipewire -u xdg-desktop-portal` reports `Could not get pidns`, tell PipeWire to use RTKit directly. Put `module.rt.args = { rtportal.enabled = false }` in `~/.config/pipewire/pipewire.conf.d/90-direct-rtkit.conf`, `~/.config/pipewire/pipewire-pulse.conf.d/90-direct-rtkit.conf` and `~/.config/pipewire/client.conf.d/90-direct-rtkit.conf`, then run `systemctl --user restart pipewire pipewire-pulse wireplumber`, which briefly interrupts audio in other apps. Remove the files and restart to undo it.
- Low-latency audio drops back to normal on starvation until the next reset. Use normal audio for projects that need a bigger queue.
- A full disk or a machine folder that can't be written: on a device with NAND the machine keeps running, the OS sees its writes to internal storage fail (an install says out of memory) and the Emulator log says "NAND: a write to the machine's NAND file failed". Free some space, then reset the Palm.
- A card that stops responding after an eject or sleep during writes: reset the device. The card image is intact.
- "This machine is open in another Frond": close the other window, or it's still running.
- Diagnostics and logs for bug reports: the Emulator log (Ctrl+L, or Emulator log in the running menu) has the core's messages.

