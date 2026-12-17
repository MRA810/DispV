# DispV

[![Build](https://github.com/MRA810/DispV/actions/workflows/build.yml/badge.svg)](https://github.com/MRA810/DispV/actions/workflows/build.yml)

Use another computer on the same Wi-Fi as a second display, or copy your screen to it.
Works between Ubuntu and Windows in any combination. Written in C++20 with Qt 6 and FFmpeg.

## Install

Download the files from the [latest release](https://github.com/MRA810/DispV/releases/latest).

**Ubuntu 26.04**: `sudo apt install ./dispv_*_amd64.deb`, then open DispV from the app list.

**Windows 10/11 (64-bit)**: extract all of `DispV-*-windows-x64.zip` and run `DispV.exe`.
Choose *Allow* when the firewall asks, for private networks. The app is not code-signed, so
SmartScreen may warn the first time.

## Use

1. Open DispV on both computers, on the same Wi-Fi. They find each other.
2. On the computer whose desktop you want to extend, choose **Use as second display**
   (or **Copy my screen**).
3. The first time, check that both screens show the same 6-digit code and confirm on both.

The second display copies the other screen's resolution and refresh rate, for example
2560 × 1440 at 144 Hz. It uses the monitor that the DispV window is on. You can lower both
under *Picture quality*, also while sharing. Both computers need the same version of DispV.

On the computer acting as the display, Esc leaves full screen and F11 returns to it.
Closing the picture window ends the session.

The first time a Windows computer is extended, Windows asks for administrator permission and
whether to trust the display driver (publisher: SignPath Foundation). Later it asks only for
permission. The extra display goes away when you stop.

## If something does not work

- **The other device does not appear**: some routers block devices from seeing each other
  ("AP isolation", guest networks). Try *Connect by address*. With `ufw` enabled on Ubuntu:
  `sudo ufw allow 47800/udp && sudo ufw allow 47801`.
- **The status line says "TCP (UDP is blocked by a firewall)"**: it still works, but less
  smoothly on weak Wi-Fi. Allow UDP port 47801 on the computer acting as the display.
- **Choppy picture**: choose *Smooth*, a lower resolution, or 5 GHz Wi-Fi.
- **High processor use on an Ubuntu computer with Intel graphics**:
  `sudo apt install intel-media-va-driver-non-free` enables hardware encoding. The standard
  Intel driver cannot hold a target data rate, so DispV encodes in software with it.

## Limits

- High refresh rates need a fast sender. If it cannot keep up, it sends as many frames as it can.
- Sharing *from* Linux needs GNOME on Wayland (Ubuntu's default). Any desktop can be the display.
- *Copy my screen* on GNOME can run below 60 fps, because GNOME delivers fewer frames when a
  physical monitor is recorded. A second display is not affected.
- No sound, and the display computer's mouse and keyboard do not control the other computer.
- Rotated monitors are copied unrotated on Windows.

## How it works

| Part | Files |
|---|---|
| Finding devices (UDP 47800) | `Discovery` |
| Pairing and control (TCP 47801): X25519, XChaCha20-Poly1305, code comparison | `SecureChannel`, `Connection` |
| Video (UDP 47801): encrypted packets, lost ones re-sent, TCP as fallback | `MediaLink` |
| Linux: GNOME virtual monitor and PipeWire capture | `CaptureLinux` |
| Windows: virtual display driver and DXGI capture | `VirtualDisplayWindows`, `CaptureWindows` |
| Encoding, pacing, adapting to the network | `VideoCodec`, `SenderPipeline` |
| Decoding and display | `ReceiverPipeline`, `ViewerWindow` |
| Sessions and user interface | `AppController`, `MainWindow` |

## Build

- `scripts/build-linux.sh` creates the `.deb` (required packages are listed in the script).
- `scripts/build-windows.sh` cross-compiles the Windows zip on Linux.
- `build-linux/dispv_tests` runs the tests.
- `.github/workflows/build.yml` does all of this on GitHub, and publishes a release when a
  tag such as `v0.2.1` is pushed. Raise the version in `CMakeLists.txt` for every release, or
  apt will not replace an installed copy.

To try it on one computer, run two copies: `dispv --profile a` and `dispv --profile b`.

## Licence

DispV is under the [MIT licence](LICENSE). It includes or uses Qt 6 and FFmpeg (LGPL, dynamically
linked), Monocypher and Virtual Display Driver: see [THIRD-PARTY.md](THIRD-PARTY.md).

To report a security problem, see [SECURITY.md](SECURITY.md).
