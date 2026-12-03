# picofuse

## Motivation

Picofuse is a software system for hardware-independent development of small
event-driven applications. It provides a common interface for hardware
peripherals and a build system that abstracts away the details of the
underlying hardware. There are a variety of modules which define the abstraction.

<!-- DOXYGEN_EXCLUDE_START -->

```mermaid
block-beta
  columns 5

  net["<b>net</b><br/>Network"] fs["<b>fs</b><br/>Filesystem"] pix["<b>pix</b><br/>Graphics"] wav["<b>wav</b><br/>Audio"] hid["<b>hid</b><br/>Input devices"]

  block:middle:5
    columns 4
    hw["<b>hw</b><br/>Hardware"]
    dev["<b>dev</b><br/>Devices"]
  end

  block:bottom:5
    columns 1
    sys["<b>sys</b><br/>System"]
  end
```

<!-- DOXYGEN_EXCLUDE_END -->

<!-- DOXYGEN_MODULES_DIAGRAM -->

* `sys`: [System-level functions.](https://mutablelogic.github.io/picofuse/group__System.html)
* `hw` : [Hardware for peripherals such as GPIO, I2C, SPI, etc.](https://mutablelogic.github.io/picofuse/group__Hardware.html)
* `dev` : [Device implementation for specific components.](<https://mutablelogic.github.io/picofuse/group__Device.html>)
* `pix`: [Graphics library for drawing on displays.](https://mutablelogic.github.io/picofuse/group__Pixel.html)
* `fs` : [Filesystems: FAT and LittleFS volumes on block devices, such as SD cards, and their files.](https://mutablelogic.github.io/picofuse/group__Filesystem.html)
* `net`: [Network stack for TCP/IP communication.](https://mutablelogic.github.io/picofuse/group__Network.html)
* `wav`: Audio library for playing and recording sound.
* `hid`: [Human Interface Device library for handling input events from keyboards, buttons and mice, plus sensor readings.](https://mutablelogic.github.io/picofuse/group__HID.html)

A standalone, per-board "picofuse"
installation is built, together with its headers and `pkg-config` metadata,
installed under a plain directory prefix (e.g. `/opt/picofuse`).

## Use

(under development)

* Download the picofuse library, which contains some supported boards, platforms and architectures.
* Use the [API documentation](https://mutablelogic.github.io/picofuse/) for reference, and examine the samples.

You can then build a real `.elf` for that board using nothing but CMake, `pkg-config`
and the compiler toolchain, via the `picofuse_executable()` helper installed
alongside the prefix:

```cmake
cmake_minimum_required(VERSION 3.20)
project(myapp C)

include(/opt/picofuse/cmake/picofuse_executable.cmake)

picofuse_executable(
    NAME myapp
    LIBRARIES picofuse-sys picofuse-hw picofuse-hid
    SOURCES main.c
)
```

Then build it:

```sh
# Host
cmake -S . -B build && cmake --build build

# Pico: set the board, and cross-compile
cmake -S . -B build-pico \
    -D PICO_BOARD=pico \
    -D CMAKE_SYSTEM_NAME=Generic \
    -D CMAKE_C_COMPILER=arm-none-eabi-gcc \
    -D CMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
cmake --build build-pico
```

The aim is that prototyping can be performed on a host computer, while deployment to the target hardware (such as Raspberry Pi or Pico)
is seamless and requires minimal changes to the code. The executable (or `.elf` file) will be located in the corresponding build directory, for flashing to the embedded device or executable on the host system.

### LEDs on Linux

Linux's LEDs, in `/sys/class/leds` (such as a Raspberry Pi's `ACT`), are only
writable by root. To control them as a user in the `gpio` group, as
Raspberry Pi OS already allows for GPIO and PWM, add a udev rule in
`/etc/udev/rules.d/99-leds.rules`:

```
SUBSYSTEM=="leds", ACTION=="add", RUN+="/bin/sh -c 'chgrp gpio /sys%p/brightness /sys%p/trigger && chmod g+w /sys%p/brightness /sys%p/trigger'"
```

It takes effect at the next boot, or straight away with
`sudo udevadm trigger --subsystem-match=leds --action=add`. Anyone in `gpio`
can then change any LED, including the power LED.

### Wi-Fi on Linux

Wi-Fi on Linux goes through NetworkManager, built with libsystemd
(`sudo apt install libsystemd-dev`). NetworkManager asks polkit before it
scans or changes connections, which outside a desktop session, as a service
or over SSH, needs a person to allow. Without a rule, a scan reports what
NetworkManager last found, and joining a network fails. To allow it for users
in the `netdev` group, add `/etc/polkit-1/rules.d/50-netdev-networkmanager.rules`:

```js
polkit.addRule(function(action, subject) {
  var allowed = ["org.freedesktop.NetworkManager.wifi.scan",
                 "org.freedesktop.NetworkManager.network-control",
                 "org.freedesktop.NetworkManager.settings.modify.own"];
  if (allowed.indexOf(action.id) >= 0 && subject.isInGroup("netdev")) {
    return polkit.Result.YES;
  }
});
```

It takes effect straight away. Anyone in `netdev` can then scan, and join and
leave networks.

## Development

The following sections assume you are wishing to adapt or otherwise develop the picofuse library.

### Requirements

* The `third_party/pico-sdk` submodule (pinned to pico-sdk 2.3.0), which
  itself pulls in further submodules - tinyusb, btstack, cyw43-driver, lwip,
  mbedtls. `make` initializes it recursively as part of `configure`, with
  the `picotool` and `littlefs` submodules, so there's no need to run
  `git submodule update` manually.
* An ARM GNU Toolchain (`arm-none-eabi-gcc` and friends) on `PATH`.
* CMake 3.20+.
* Python 3 (used by pico-sdk's own build for code generation and
  `picotool`).

Pico targets are self-contained, thanks to the Pico SDK. For host builds
(Linux, Darwin), the following dependencies enable optional features -
required ones are needed for the build to succeed at all, optional ones
are only needed to enable the corresponding feature:

| Dependency | macOS (Homebrew) | Debian/Raspberry Pi OS |
| --- | --- | --- |
| OpenSSL (required) | `brew install openssl@3` | `sudo apt install libssl-dev` |
| WPA Supplicant (optional, for WiFi support) | N/A | `sudo apt install libwpa-client-dev` |
| Mosquitto (optional, for MQTT support) | `brew install mosquitto` | `sudo apt install libmosquitto-dev` |
| USB (optional, for USB support, and for `picotool` to access devices) | `brew install libusb pkgconf` | `sudo apt install libusb-1.0-0-dev` |

### Build & Install

Use `make` to configure and build:

```sh
make
```

By default this builds for the host (`CMAKE_BUILD_TYPE=Release`) into `build/`.
Set `PICO_BOARD` to cross-compile for a specific board/chip combination, and
`CMAKE_BUILD_TYPE` to change the build type (e.g. `Debug`):

```sh
# Pico (RP2040)
make PICO_BOARD=pico BUILD_DIR=build-pico

# Pico W (RP2040 + CYW43 Wi-Fi/Bluetooth)
make PICO_BOARD=pico_w BUILD_DIR=build-pico_w

# Pico 2 (RP2350)
make PICO_BOARD=pico2 BUILD_DIR=build-pico2

# Pico 2 W (RP2350 + CYW43)
make PICO_BOARD=pico2_w BUILD_DIR=build-pico2_w

# Debug build
make CMAKE_BUILD_TYPE=Debug
```

`BUILD_DIR` defaults to `build` - set it to keep per-board build trees
separate, as above.

Features which need a library warn when they're on and it isn't found, and are
left out, as when they're off:

| Option | Default | Needs |
| --- | --- | --- |
| `PICOFUSE_SDL` | on | SDL3, for a window on a Mac or Linux: `sdl3` (Homebrew), `libsdl3-dev` or `SDL3-devel` |
| `PICOFUSE_DRM` | on | the kernel's DRM headers on Linux: `linux-libc-dev` |
| `PICOFUSE_WIFI` | on | libsystemd on Linux, for NetworkManager: `libsystemd-dev`. A Pico needs a CYW43 |
| `PICOFUSE_USB` | off | libusb on a Mac or Linux: `libusb` (Homebrew) or `libusb-1.0-0-dev` |
| `PICOFUSE_FATFS` | on | nothing: FatFs is in `third_party/fatfs` |
| `PICOFUSE_LITTLEFS` | on | nothing: LittleFS is the `third_party/littlefs` submodule |

Turn off one which isn't wanted:

```sh
# A Raspberry Pi without a window system: DRM, but no SDL
make PICOFUSE_SDL=OFF
```

Install with:

```sh
make install
```

This builds and installs into `PREFIX` (defaults to `/opt/picofuse`). The host
and any number of boards can be installed into the same prefix:

```sh
# Host, and the tools
make install

# Pico (RP2040)
make PICO_BOARD=pico BUILD_DIR=build-pico install
```

Installing produces, under the prefix:

* `bin/` - `testrunner` and `picotool`, from the host build
* `include/picofuse/` - the public headers
* `cmake/picofuse_executable.cmake`
* `lib/<target>/` - the libraries, with a `pkg-config` file for each in
  `lib/<target>/pkgconfig/`

`<target>` is the board (e.g. `pico2_w`) or the host (e.g. `darwin-arm64`,
`linux-x86_64`). For a board, it also has:

* `libpicosdk.a` and `picosdk.pc`, which the other `.pc` files require - linking
  needs no pico-sdk checkout
* `picosdk/` - the linker scripts, boot2 object and SDK headers. The SDK
  headers are only visible to code which asks for `picosdk-headers`

A prefix can be moved once installed. On a Pico, compile with the flags from
`pkg-config --cflags`: they include `-fshort-enums`, which `clang` needs in order
to agree with the libraries about the layout of structures.

`picotool` is built from the `third_party/picotool` submodule. It needs
`libusb` in order to access devices: on a Mac a copy is installed with the
libraries, and on Linux the system's is used.

We'd like to provide pre-compiled per-board libraries (so consumers don't
need to build pico-sdk themselves) soon.

### Testing

Run the test suite on the host with:

```sh
cd picofuse
make test
```

If you are on a Mac and want to run the tests for different operating systems and architectures,
you can use the following commands to test on both gcc and clang compilers:

```sh
cd picofuse

# build
ARCH=$(uname -m) # Use arm64 or x86_64 to build for different architectures
docker buildx build -f docker/Dockerfile.trixie --build-arg PLATFORM=${ARCH} --tag trixie-builder .

# test with different compilers
docker run --rm -i -v $(pwd):/root trixie-builder bash -c "make clean && CC=gcc make test"
docker run --rm -i -v $(pwd):/root trixie-builder bash -c "make clean && CC=clang make test"
```

Tests also run when cross-compiling for a Pico board (i.e. with
`PICO_BOARD` set), on real hardware, via a debug probe:

```sh
make PICO_BOARD=pico2 BUILD_DIR=build-pico test
```

Tests for a display run only when `PICO_DISPLAY` names the one attached:

| Board | `PICO_DISPLAY` |
| --- | --- |
| A Pico | `inkypack`, `picodisplay114` or `picodisplay280`; `presto` on a Presto |
| A host | `pitft`, `waveshare750-mono`, `waveshare970-gray4` or `waveshare970-mono` (Linux), `sdl` or `drm` (Linux), ignored without the library |

```sh
make PICO_BOARD=pimoroni_picolipo_16mb BUILD_DIR=build-picolipo PICO_DISPLAY=picodisplay280 test
make PICO_DISPLAY=sdl test
```

Each test is flashed and run through [`testrunner`](src/testrunner/README.md),
which drives a debug probe via OpenOCD and reports pass/fail from the
device's own output - see its README for the required OpenOCD build, how
to write a test, and `testrunner`'s own flags.

## Examples

Small C examples are in the [`examples`](examples) folder: `blink`,
`echo/client`, `flags`, `pitft` and `stdin`. For applications, see
picofuse-objc, whose Application framework runs the system, hardware and
run loop for a program, and whose examples are built against an installed
prefix.

## Documentation

API documentation is generated in Doxygen format:

```sh
make doc
```

This requires Docker, and writes the generated documentation into the
`doc` folder.

## Licensing

This project is licensed under the [Apache License 2.0](LICENSE). It
builds against third-party components with their own licenses (BSD,
MIT, Apache-2.0/GPL) - see [NOTICE.md](NOTICE.md) for details. Issues and pull
requests are welcome.
