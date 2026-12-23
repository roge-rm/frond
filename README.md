<p align="center"><img src="doc/images/frond-icon.png" width="112" height="112" alt="Frond icon" /></p>

<h1 align="center">Frond</h1>

<p align="center">A PDA emulator for Linux and Android: Palm OS, Windows CE and Windows Mobile, Psion, Zaurus.</p>

<p align="center">
  <a href="https://github.com/roge-rm/frond/releases/latest"><img src="https://img.shields.io/github/v/release/roge-rm/frond?label=release" alt="Latest release" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/licence-GPL--3.0-blue" alt="Licence: GPL-3.0" /></a>
  <a href="https://hunke.ws/fdroid/repo?fingerprint=80438B253C257BCCE05CDCB9E3AC9B6174C2250659962B14FCBE7F32FD42D53E"><img src="https://img.shields.io/badge/F--Droid-my%20repo-1976d2?logo=fdroid&amp;logoColor=white" alt="F-Droid repo" /></a>
  <a href="https://discord.gg/9Wun47jGC6"><img src="https://img.shields.io/badge/Discord-%23frond-5865f2?logo=discord&amp;logoColor=white" alt="Discord" /></a>
</p>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="doc/images/readme-devices-dark.png" />
  <source media="(prefers-color-scheme: light)" srcset="doc/images/readme-devices-light.png" />
  <img src="doc/images/readme-devices-light.png" width="100%" alt="The Palm T|X, Tapwave Zodiac, iPAQ rx1950, Psion Revo and Sharp Zaurus SL-C3000 in Frond on Linux, side by side at about real relative size" />
</picture>

Frond runs old PDAs on your computer or phone, for their apps and games or for writing your own. It covers Palm OS from the Pilot 1000 to the T|X and Zodiac, Handspring and Sony CLIÉ included, Windows CE and Windows Mobile, Psion SIBO and EPOC, the Sharp Zaurus and Magic Cap, with sound, cards, infrared, Bluetooth, sync and networking depending on the model, and it saves sessions. You need your own firmware for each device, none is included.

Let me know what works, what doesn't, and what you'd like in #frond [on my discord](https://discord.gg/9Wun47jGC6), or open an issue here.

<details>
<summary>More screenshots</summary>

<table>
  <tr>
    <td align="center"><img src="doc/images/android-tx.png" height="390" alt="The Palm T|X favourites launcher with its button bar" /><br>Palm T|X</td>
    <td align="center"><img src="doc/images/android-e2.png" height="390" alt="Calculator on the Tungsten E2, with its silkscreen and buttons" /><br>Tungsten E2</td>
    <td align="center"><img src="doc/images/android-zire72.png" height="390" alt="The Zire 72 agenda view over its photo wallpaper" /><br>Zire 72</td>
    <td align="center"><img src="doc/images/android-tg50.png" height="390" alt="The CLIÉ TG50 launcher with its jog bar and keyboard" /><br>CLIÉ TG50</td>
  </tr>
  <tr>
    <td align="center"><img src="doc/images/android-iiix.png" height="390" alt="The Palm IIIx launcher with its silkscreen and buttons" /><br>Palm IIIx</td>
    <td align="center"><img src="doc/images/desktop-e3.png" height="390" alt="The Tungsten E3 launcher on Linux" /><br>Tungsten E3, on Linux</td>
    <td align="center"><img src="doc/images/desktop-tx.png" height="390" alt="The Palm T|X on Linux at 2x, with the running bar" /><br>Palm T|X, on Linux</td>
    <td align="center"><img src="doc/images/android-home.png" height="390" alt="The Frond home screen with a list of machines" /><br>Devices</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="doc/images/android-dana.png" height="180" alt="An AlphaWord document on the AlphaSmart Dana, in landscape" /><br>AlphaSmart Dana, on Android</td>
    <td align="center" colspan="2"><img src="doc/images/desktop-dana-wireless.png" height="180" alt="An AlphaWord document on the Dana Wireless, on Linux" /><br>Dana Wireless, on Linux</td>
  </tr>
  <tr>
    <td align="center" colspan="3"><img src="doc/images/desktop-zodiac.png" height="260" alt="The Tapwave Zodiac home screen on Linux" /><br>Tapwave Zodiac, on Linux</td>
    <td align="center"><img src="doc/images/desktop-rx1950.png" height="260" alt="The iPAQ rx1950's Windows Mobile 5 Start screen on Linux" /><br>iPAQ rx1950, on Linux</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="doc/images/desktop-revo.png" height="300" alt="The Psion Revo's System screen with its keyboard, on Linux" /><br>Psion Revo, on Linux</td>
    <td align="center"><img src="doc/images/desktop-zaurus.png" height="300" alt="The Qtopia Applications tab on the Sharp Zaurus SL-C3000, on Linux" /><br>Sharp Zaurus SL-C3000, on Linux</td>
    <td align="center"><img src="doc/images/desktop-palmpilot.png" height="300" alt="The Applications screen on the PalmPilot Professional, on Linux" /><br>PalmPilot Professional, on Linux</td>
  </tr>
  <tr>
    <td align="center"><img src="doc/images/desktop-visor.png" height="390" alt="The Handspring Visor launcher with its silkscreen and buttons, on Linux" /><br>Handspring Visor, on Linux</td>
    <td align="center" colspan="2"><img src="doc/images/desktop-ux50.png" height="390" alt="The Sony CLIÉ UX50 launcher with its keyboard, on Linux" /><br>Sony CLIÉ UX50, on Linux</td>
    <td align="center"><img src="doc/images/desktop-h4350.png" height="390" alt="The iPAQ h4350's Today screen with its keyboard, on Linux" /><br>HP iPAQ h4350, on Linux</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="doc/images/desktop-360lx.png" height="300" alt="The Windows CE desktop on the HP 360LX, with its keyboard, on Linux" /><br>HP 360LX, on Linux</td>
    <td align="center" colspan="2"><img src="doc/images/desktop-5mx.png" height="300" alt="The Psion Series 5mx's System screen with its keyboard, on Linux" /><br>Psion Series 5mx, on Linux</td>
  </tr>
</table>

</details>

## Devices

- **Palm OS 5:** Palm T|X, Treo 650, Tungsten T, T2, E2 and E3, Zire 31, Z22 and Zire 72, Sony CLIÉ TG50, UX50, UX40, TH55 and VZ90, Tapwave Zodiac 1 and 2.
- **Palm OS 1 to 4 and Dana:** Pilot 1000 and 5000, PalmPilot Personal and Professional, the Palm 2 MB Upgrade, Palm III, IIIx, IIIe, IIIxe, IIIc, V and Vx, m100, m105, m125, m130, m500, m505, m515 and m520, IBM WorkPad c500, Sony CLIÉ T415, AlphaSmart Dana and Dana Wireless.
- **More 68k Palm OS devices:** Sony CLIÉ S300, S320, S360, N600C, N610C, N700C, N710C, N770C, NR70, NR70V, T600C, T615C, T625C, T650C, T675C, SJ22, SJ33 and SL10, Acer s11, TRGpro, HandEra 330, Legend P168, Palm Tungsten W, Palm VII, VII EZ and VIIx, and Palm i705.
- **Handspring:** Visor, Visor Deluxe, Solo, Platinum, Edge, Prism, Neo and Pro, and Treo 90, 180, 180g, 270 and 300.
- **Windows CE and Windows Mobile:** Dell Axim X51v, HP iPAQ 210, h4350 and rx1950, Microsoft Device Emulator (Pocket PC 2003 SE to Windows Mobile 6.5.3), HP 360LX and HP Jornada 720, 728 and 820.
- **Psion SIBO:** Series 3, 3a, 3c and 3mx, Siena, Workabout and Workabout MX, Acorn Pocket Book and Pocket Book II.
- **Psion EPOC:** Revo, Revo Plus (Diamond Mako) and Revo 618c, Series 5, Series 5mx and 5mx Pro, Ericsson MC218, Oregon Osaris, Geofox One, Series 7, netBook and netPad.
- **Sony Ericsson P800:** Flight mode organiser, app audio, flip keypad and Memory Stick.
- **Sony Ericsson P900:** Flight mode organiser, app audio, flip keypad and Memory Stick.
- **Sony Ericsson P910i:** Flight mode organiser, app audio, flip keypad, thumb keyboard and Memory Stick or Memory Stick Pro.
- **Sharp Zaurus:** SL-C1000, SL-C3000, SL-C3100 and SL-C3200.
- **Nokia Maemo:** Nokia 770, N800 and N810 Internet Tablets and Nokia N900.
- **Magic Cap:** Sony Magic Link PIC-2000 and Motorola Envoy.

Infrared contact beaming works on all three phones. Bluetooth contact beaming works on the P910i and is greyed out on the P800 and P900. PC Link copies files over the cable through Sync Manager. Printing, calls, mobile data, camera capture and Java are unavailable. See [Sony Ericsson P-series](doc/using-frond.md#sony-ericsson-p-series).

Frond also runs the Apple Newton MessagePad, MessagePad 100 through 2100, eMate 300, Sharp ExpertPad PI-7000, Siemens NotePhone and Motorola Marco.

What each device supports is in [Devices](doc/using-frond.md#devices) and [Availability and limits](doc/using-frond.md#availability-and-limits).

## Features

- Sessions and saves: each machine has its own settings and speed, from the real device's up to Uncapped, and you can duplicate, export and import it. See [Running a machine](doc/using-frond.md#running-a-machine).
- Settings export and import: the app's settings and each machine's go to a JSON file that both apps read. See [Firmware and machines](doc/using-frond.md#firmware-and-machines).
- Engines: Exact runs the device exactly, and Fast, on the ARM devices and the SIBO Psions, runs quicker on slower computers and phones. See [Engines](doc/using-frond.md#engines).
- Buttons, keyboard and controllers: the device's own buttons and silkscreen, your keyboard or a game controller. See [Buttons, keys and controllers](doc/using-frond.md#buttons-keys-and-controllers).
- Apps: install PRC, PDB, CAB and SIS files, launch, export and delete apps, and time the device with FrondBench. See [Apps](doc/using-frond.md#apps).
- Storage: SD cards, Memory Sticks, CompactFlash and PC Cards, Psion SSD packs and Visor Springboard modules, with a file manager for cards and the device's own storage. See [Storage cards](doc/using-frond.md#storage-cards).
- Connections: infrared, Bluetooth, serial, a dial-up modem or mobile phone, and networking, between machines or Fronds on your network. See [Connections](doc/using-frond.md#connections).
- Messages: the Messaging Centre sends texts and pictures to machines with a phone and keeps Series 3a faxes. See [Messaging Centre](doc/using-frond.md#messaging-centre).
- Palm.Net: web clipping on the Palm VII, VII EZ, VIIx and i705, and mail on the VIIx and i705, over Frond's own Mobitex network. See [Palm.Net](doc/using-frond.md#palmnet-on-the-palm-vii-and-i705).
- Sync: [Sync Manager](doc/using-frond.md#sync-manager) and [HotSync](doc/using-frond.md#usb-hotsync) for Palm OS, [ActiveSync](doc/using-frond.md#activesync) for Windows Mobile and [Psion sync](doc/using-frond.md#psion-sync).
- Printing: over infrared, serial or USB, to a PDF or a raw file. See [Printing over infrared](doc/using-frond.md#printing-over-infrared).
- Zodiac music: play the games' music through a SoundFont or a MIDI device. See [Music output](doc/using-frond.md#music-output).
- Debugger: GDB for ARM, Thumb and PACE, and prc-tools gdb for the 68k Palms. See [GDB and PACE monitor](doc/developer-reference.md#gdb-and-pace-monitor).

The rest is in [Using Frond](doc/using-frond.md) and the [Developer reference](doc/developer-reference.md).

## Install

- Android 8 or newer: add [my F-Droid repo](https://hunke.ws/fdroid/repo?fingerprint=80438B253C257BCCE05CDCB9E3AC9B6174C2250659962B14FCBE7F32FD42D53E) and search for Frond, which then offers new versions as updates, or get the APK from [Releases](https://github.com/roge-rm/frond/releases).
- Linux: on Debian 13 (Trixie) and the 64-bit Raspberry Pi OS based on it, `sudo apt install frond` from my apt repo (set up below), or the amd64 or arm64 `.deb` from [Releases](https://github.com/roge-rm/frond/releases). On other distributions use the x86_64 or aarch64 AppImage.
- Windows and macOS: the installer or zip for 64-bit Windows and the dmg for Macs are in [Releases](https://github.com/roge-rm/frond/releases), made as is and untested. See [Windows and macOS](doc/using-frond.md#windows-and-macos).

<details>
<summary>Linux setup</summary>

Add my apt repo once, so Frond updates with the rest of the system:

```
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
```

Then `sudo apt install frond`. It shows up in the application menu. A `.deb` from Releases installs with `sudo apt install ./frond_*.deb`.

The AppImage needs a fairly recent distribution, Debian 12 or Ubuntu 22.10 or newer. Make it executable and run it. It needs FUSE, which most desktops have. If it won't start, install `fuse3`, or run it with `--appimage-extract-and-run`.

</details>

## Firmware

Which file each device takes, and how to add a machine from it, is in [Firmware files](doc/using-frond.md#firmware-files) and [Firmware and machines](doc/using-frond.md#firmware-and-machines). To try a ROM Frond doesn't recognise, turn on [Allow unsupported ROMs](doc/using-frond.md#allow-unsupported-roms).

## Building

On Debian 13 (Trixie):

```sh
sudo apt install git build-essential python3 cmake ninja-build libboost-dev qt6-base-dev qt6-wayland \
  libsdl2-dev libsdl2-image-dev libreadline-dev libcurl4-openssl-dev libslirp-dev libasound2-dev pkg-config mtools
git clone https://github.com/roge-rm/frond.git
cd frond
make -j4
./out/frond-desktop
```

`make deb` and the Android app are in [Building](doc/developer-reference.md#building).

## Licence

Frond is free software under the GNU General Public License, version 3 or later. See [LICENSE](LICENSE).

Frond started as a fork of [CloudpilotEmu](https://github.com/cloudpilot-emu/cloudpilot-emu) and [uARM](https://github.com/uARM-Palm/uARM) and has grown much larger in scope. It now emulates many devices beyond Palm OS, has its own version of the Dynarmic JIT, simulates a wide range of peripherals and attached devices, has one synchronization manager for PIM data and apps, and more. It's still built on CloudpilotEmu (its execution core, PACE support and SDL frontend) and Dmitry Grinberg's uARM TX board model. Thanks to their authors.

The source code of the libraries that come with the release packages is in `Frond-VERSION-library-sources.tar` on each [release's page](https://github.com/roge-rm/frond/releases).

The firmware and apps for these devices have their own licences and you need to supply them yourself.

## Special Thanks

Frond started as a solo project and turned into a small community project almost right away.

Thank you especially to [palmtoplover777](https://github.com/dyharlan), a constant source of ideas, inspiration, hints, clues and bug reports that have kept the project going. The Zodiac emulator wouldn't have happened without their contributions.

Thanks as well to the authors of [CERF](https://cerf.cx/) and [WindEmu](https://github.com/Treeki/WindEmu), and to [Gadgetoid](https://github.com/Gadgetoid), author of [sh3-emu](https://github.com/Gadgetoid/sh3-emu). Their work has been immensely helpful.
