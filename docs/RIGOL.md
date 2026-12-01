# Rigol DS1000Z Ethernet extension

This fork branch adds a separate Rigol window to the same executable. The
default launch still opens the original ZOYI/OpenOSC interface. The Rigol
branch is independent of the Linux ARM64 packaging contribution upstream.

## ARM64 AppImage

The fork's [Releases](https://github.com/mchineboy/zoyi_gui/releases) page
provides `zoyi_gui-rigol-linux-aarch64.AppImage`. This build uses Debian 13
Trixie's Qt 6.8.2 and is intended for 64-bit Raspberry Pi OS / Debian 13.
It is not a build for 32-bit systems or Debian 12 / Bookworm.

```sh
chmod +x zoyi_gui-rigol-linux-aarch64.AppImage
./zoyi_gui-rigol-linux-aarch64.AppImage --rigol
```

Without `--rigol`, it opens the original ZOYI interface. If FUSE is unavailable,
add `--appimage-extract-and-run` before the application arguments. The release
also includes checksums and build/verification information.

## Build and launch

On Debian or Ubuntu, install the distribution's Qt development packages:

```sh
sudo apt install build-essential pkg-config qt6-base-dev qt6-base-dev-tools libqt6serialport6-dev
make -j4 -f Makefile.linux
./build/linux/zoyi_gui --rigol
```

Enter the scope's LAN address and TCP port (5555 by default), then click
Connect. The last successfully connected address is remembered locally;
a new profile has no preset address. To connect on launch:

```sh
./build/linux/zoyi_gui --rigol=scope-hostname --rigol-port=5555
```

The Windows and macOS makefiles also include the Rigol sources and Qt moc
headers. This branch has been built and tested on Linux ARM64; those other
platforms have not been validated for the extension.

## Supported controls and capture limits

- Four analog channels: visibility, V/div, offset, probe ratio, and coupling.
- Main timebase and horizontal offset; edge-trigger source, slope, and level;
  trigger sweep; Run, Stop, Single, Force, and Autoscale.
- CSV export of calibrated screen waveforms, the scope's PNG screenshot,
  local zoom/pan/time cursors, and screen-sample peak-to-peak/RMS readouts.

Connecting configures waveform transfer source, mode, format, and range. It
does not apply acquisition presets or send Run, Stop, or Autoscale. Operate
the corresponding controls to change acquisition settings. Non-edge trigger
modes are preserved with edge controls disabled. Choose MAIN timebase on
the scope; the app does not switch XY or Roll mode automatically.

Each enabled channel supplies 1,200 screen samples with its current waveform
preamble. Channels are read sequentially; a live four-channel update is not
an atomic acquisition. Stop the scope to inspect a held capture. This is not
a full-depth RAW-memory reader. The driver checks source identity before
accepting each waveform and discards incomplete or malformed updates.

Only Ethernet SCPI is implemented for the Rigol. OpenOSC's DMM, generator,
FFT/Bode, and MCP features are not available in Rigol mode. The ZOYI USB path
remains separate. Rigol mode rejects `--mcp`.

## Verification

Build and run the driver and GUI regression tests from the repository root:

```sh
make -j4 -f tests/Makefile.rigol check-rigol
```

Python 3 and the distribution's Qt offscreen platform plugin are required.
Sixteen localhost SCPI scenarios cover fragmented binary replies, dynamic
calibration, channel changes, source reuse and identity checks, malformed
replies, and timeouts. The GUI test exercises worker-thread signals,
four-channel rendering, Run/Stop controls, CSV availability, and shutdown.
These tests use a local simulator and do not contact a physical scope.

The optional real-scope benchmark uses the same worker-thread driver:

```sh
make -j4 -f tests/Makefile.rigol rigol-tests
./build/linux/rigol_benchmark scope-hostname 5555 20 build/linux/rigol-benchmark.json
```

It reads whichever channels are already enabled and reports completed
updates, point counts, timing, and errors. It adjusts waveform transfer
settings; it does not change channel enables or issue acquisition controls.
Avoid running it alongside another scope client. It requires a 5–120 second
window and validates 1,200 finite samples per enabled channel.

Earlier live testing on an unlocked DS1054Z (identifying as DS1104Z,
firmware 00.04.04.SP3) measured about 5.1 complete four-channel updates per
second at 1,200 samples per channel. This is a bench measurement, not a
guaranteed rate or evidence of testing every DS1000Z model. Source selection
was the dominant delay; the driver starts with the already-selected enabled
channel to avoid one selection per update, while retaining fresh calibration.
