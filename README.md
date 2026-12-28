# gud-android

Turns an Android phone or tablet into an extra monitor for Windows and Linux, over a USB cable.
USB debugging is not needed.

This repository contains the app and the protocol. The app acts as a
[GUD](https://github.com/notro/gud) display and talks to the PC over Android Open Accessory
(AOA). The PC needs a driver or a bridge as well.

## Status (28 December 2026)

In development, no release yet. Only tested with a Datalogic Memor 20 (Android 9). Other devices
with Android 9 or later should work, but have not been tried.

| PC | What runs there | Status |
|---|---|---|
| Windows 11 | [gud-windows-driver](https://github.com/1linux/gud-windows-driver) with `GudPhone.exe` | Extended desktop and turning the device work. Phone support is in the branch `android-tunnel`, which is not published yet. |
| Linux | `gud-aoa-bridge` with the kernel driver `gud` | Extended desktop and turning the device work in GNOME, so far only tested in a virtual machine. The bridge is not published yet. |
| Linux without the bridge | Extension of the kernel driver `gud` | planned |

Known limits:

- Touch does not work yet.
- On Windows there is sometimes no picture right after a phone was set up for the first time.
  Unplug the cable and plug it in again.
- In GNOME it takes about 10 seconds until the monitor appears. Turning the device can also take
  up to 10 seconds to have an effect.

## Usage

1. [Build](docs/TESTING.md#app) the app and install it on the phone.
2. Prepare the PC. On Windows, install the driver. On Linux, add the phone to
   `/etc/gud-aoa-bridge.conf` and run `sudo gud-aoa-bridge`.
3. Plug in the phone. On Windows, `GudPhone.exe` asks once per phone whether it should be a
   display, and Windows then asks for administrator rights. From then on Windows no longer shows
   the files on this phone, until you uncheck it in the menu of the icon next to the clock.
4. If Android asks whether to open the app for the USB accessory, allow it. The app shows
   "Waiting for PC" until the picture appears.

Tap the picture to open the menu. It offers landscape, portrait and automatic. With automatic, the
desktop follows when you turn the phone. The menu can also minimize the app. The app speaks
German if the phone is set to German, otherwise English.

## Contents

| Path | Content |
|---|---|
| `android/` | App (Kotlin and C++) |
| `protocol/` | Tunnel protocol as a library, with tests and a fuzzer |
| `host/` | Test tools for the PC: switch a phone to accessory mode, send test pictures |
| [docs/PROTOCOL.md](docs/PROTOCOL.md) | Description of the protocol (German) |
| [docs/TESTING.md](docs/TESTING.md) | Building and testing (German) |

## License

[MIT](LICENSE). `third_party/lz4` and `protocol/gud.h` carry their own license notices.
