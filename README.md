<p align="center"><img src="doc/images/frond-icon.png" width="112" height="112" alt="Frond icon" /></p>

<h1 align="center">Frond</h1>

<p align="center">A PDA emulator for Linux and Android: Palm OS, Windows CE and Windows Mobile, Psion, Zaurus, Newton and more.</p>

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

Frond runs old PDAs on your computer or phone, for their apps and games or for writing your own. You need your own firmware for each device, none is included.

Let me know what works, what doesn't and what you'd like in #frond [on my discord](https://discord.gg/9Wun47jGC6), or open an issue here.

[Quick start](#quick-start) · [Devices](#devices) · [What it does](#what-it-does) · [Install](#install) · [Build from source](#build-from-source) · [Licence](#licence)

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

## Quick start

1. [Install Frond](#install).
2. Find the [firmware file](doc/using-frond.md#firmware-files) for your device.
3. [Add a machine](doc/using-frond.md#firmware-and-machines) from it and start it. For a ROM Frond doesn't recognise, turn on [Allow unsupported ROMs](doc/using-frond.md#allow-unsupported-roms) first.

The full manual is [Using Frond](doc/using-frond.md).

## Devices

| Family | Models |
|---|---|
| Palm | Pilot 1000 and 5000, PalmPilot Personal and Professional, 2 MB Upgrade, III, IIIx, IIIe, IIIxe, IIIc, V, Vx, VII, VII EZ, VIIx, m100, m105, m125, m130, m500, m505, m515, m520, i705 |
| Palm Tungsten, Zire, Treo and T\|X | Tungsten T, T2, T3, T5, C, E, E2, E3 and W, Zire 21, 31, 71 and 72, Z22, Treo 600, 650, 680, 700p and 755p, Centro, T\|X, LifeDrive |
| Handspring | Visor, Visor Deluxe, Solo, Platinum, Edge, Prism, Neo and Pro, Treo 90, 180, 180g, 270 and 300 |
| Sony CLIÉ | S300, S320, S360, SJ22, SJ33, SL10, T415, T600C, T615C, T625C, T650C, T675C, N600C, N610C, N700C, N710C, N770C, NR70, NR70V, NX60, NX70V, NX73V, NX80V, NZ90, TG50, TH55, TJ25, TJ27, TJ35, TJ37, UX40, UX50, VZ90 |
| Other Palm OS | AlphaSmart Dana and Dana Wireless, Tapwave Zodiac 1 and 2, IBM WorkPad c500, HandEra 330, TRGpro, Acer s11, Legend P168 |
| Windows Mobile | Dell Axim X51v, HP iPAQ 210, h4350, rx1950 and rx5915, Microsoft Device Emulator (Pocket PC 2003 SE to Windows Mobile 6.5.3) |
| Windows CE | Casio Cassiopeia BE-300, HP 360LX, HP Jornada 720, 728 and 820 |
| Psion SIBO | Series 3, 3a, 3c and 3mx, Siena, Workabout and Workabout MX, Acorn Pocket Book and Pocket Book II |
| Psion EPOC | Series 5, 5mx, 5mx Pro and 7, Revo, Revo Plus (Diamond Mako), Revo 618c, netBook, netPad, Ericsson MC218, Oregon Osaris, Geofox One |
| Sony Ericsson | P800, P900 and P910i |
| Sharp Zaurus | SL-5500, SL-A300, SL-B500 (SL-5600), SL-6000L, SL-C700, SL-C750, SL-C760, SL-C860, SL-C1000, SL-C3000, SL-C3100 and SL-C3200 |
| Nokia Series 80 | 9210, 9210i, 9300, 9300i and 9500 |
| Nokia S60 | E90 Communicator (firmware 300.34.84 or 400.34.93) |
| Nokia Maemo | 770, N800, N810 and N900 |
| Nokia Communicator | 9000, 9000i, 9110 and 9110i, running GEOS |
| Apple Newton | MessagePad, MessagePad 100, 110, 120, 130, 2000 and 2100, eMate 300, Sharp ExpertPad PI-7000, Siemens NotePhone, Motorola Marco |
| Magic Cap | Sony Magic Link PIC-2000 and Motorola Envoy |

See [Devices](doc/using-frond.md#devices) for what each one supports and [Availability and limits](doc/using-frond.md#availability-and-limits) for what's missing.

## What it does

What you get depends on the device.

| | |
|---|---|
| [Machines](doc/using-frond.md#running-a-machine) | Saves where you left off. Each machine has its own settings, and you can duplicate, export and import it |
| [Engines](doc/using-frond.md#engines) | Exact runs the device exactly. Fast is for slower computers and phones, on the SIBO Psions, Nokia GEOS Communicators and most ARM devices |
| [Controls](doc/using-frond.md#buttons-keys-and-controllers) | The device's own buttons and silkscreen, your keyboard or a game controller |
| [Apps](doc/using-frond.md#apps) | Install PRC, PDB, CAB and SIS files, launch, export and delete apps |
| [Storage](doc/using-frond.md#storage-cards) | SD, Memory Stick, CompactFlash, PC Card, Psion SSD and Visor Springboard modules, with a file manager |
| [Connections](doc/using-frond.md#connections) | Infrared, Bluetooth, serial, dial-up and networking, between machines or Fronds on your network |
| [Sync](doc/using-frond.md#sync-manager) | Sync Manager, [HotSync](doc/using-frond.md#usb-hotsync), [ActiveSync](doc/using-frond.md#activesync) and [Psion sync](doc/using-frond.md#psion-sync) |
| [Messages](doc/using-frond.md#messaging-centre) | Send texts and pictures to machines with a phone, and keep Series 3a faxes |
| [Palm.Net](doc/using-frond.md#palmnet-on-the-palm-vii-and-i705) | Web clipping on the Palm VII, VII EZ, VIIx and i705, and mail on the VIIx and i705 |
| [Printing](doc/using-frond.md#printing-over-infrared) | Over infrared, serial or USB, to a PDF or a raw file |
| [Music](doc/using-frond.md#music-output) | Zodiac game music through a SoundFont or a MIDI device |
| [Settings files](doc/using-frond.md#firmware-and-machines) | Export and import settings as a JSON file that both apps read |
| [FrondBench](doc/using-frond.md#frondbench) | Time a Palm OS device |
| [Debugger](doc/developer-reference.md#gdb-and-pace-monitor) | GDB for ARM, Thumb and PACE, and prc-tools gdb for the 68k Palms |

## Install

### Android

For Android 8 or newer. Add [my F-Droid repo](https://hunke.ws/fdroid/repo?fingerprint=80438B253C257BCCE05CDCB9E3AC9B6174C2250659962B14FCBE7F32FD42D53E) and search for Frond, or get the APK from [Releases](https://github.com/roge-rm/frond/releases).

### Debian and Raspberry Pi OS

For Debian 13 (Trixie) and the 64-bit Raspberry Pi OS based on it. Add my apt repo and install Frond, it then updates with the rest of the system:

```sh
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
sudo apt install frond
```

You can also get the amd64 or arm64 `.deb` from [Releases](https://github.com/roge-rm/frond/releases) and install it with `sudo apt install ./frond_*.deb`.

### Other Linux

Get the x86_64 or aarch64 AppImage from [Releases](https://github.com/roge-rm/frond/releases), make it executable and run it. It needs Debian 12, Ubuntu 22.10 or something as recent, and FUSE. If it won't start, install `fuse3` or run it with `--appimage-extract-and-run`.

### Windows and macOS

The installer or zip for 64-bit Windows and the dmg for Macs are in [Releases](https://github.com/roge-rm/frond/releases), made as is and untested. See [Windows and macOS](doc/using-frond.md#windows-and-macos).

## Build from source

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

Frond started as a fork of [CloudpilotEmu](https://github.com/cloudpilot-emu/cloudpilot-emu) and [uARM](https://github.com/uARM-Palm/uARM). It's still built on CloudpilotEmu (its execution core, PACE support and SDL frontend) and Dmitry Grinberg's uARM TX board model, and has its own version of the Dynarmic JIT. Thanks to their authors.

The source code of the libraries that come with the release packages is in `Frond-VERSION-library-sources.tar` on each [release's page](https://github.com/roge-rm/frond/releases).

The firmware and apps for these devices have their own licences.

## Special Thanks

Frond started as a solo project and turned into a small community project almost right away.

Thank you especially to [palmtoplover777](https://github.com/dyharlan), a constant source of ideas, inspiration, hints, clues and bug reports that have kept the project going. The Zodiac emulator wouldn't have happened without their contributions.

Thanks as well to the authors of [CERF](https://cerf.cx/) and [WindEmu](https://github.com/Treeki/WindEmu), and to [Gadgetoid](https://github.com/Gadgetoid), author of [sh3-emu](https://github.com/Gadgetoid/sh3-emu). Their work has been immensely helpful.
