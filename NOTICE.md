# NOTICE

<!-- @brief: Third-party notices and licenses for components picofuse builds against or links. -->

picofuse
Copyright the picofuse contributors

This product is licensed under the Apache License, Version 2.0 (see
[LICENSE](LICENSE)). It builds against, and for Pico targets statically
links, third-party components pulled in via the `third_party/pico-sdk`
and `third_party/littlefs` submodules. Their licenses are reproduced in full alongside their source,
and summarized here:

## Raspberry Pi Pico SDK

- Path: `third_party/pico-sdk`
- Copyright: Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd.
- License: BSD-3-Clause (see `third_party/pico-sdk/LICENSE.TXT`)

## lwIP

- Path: `third_party/pico-sdk/lib/lwip`
- Copyright: Copyright (c) 2001, 2002 Swedish Institute of Computer Science.
- License: Modified BSD License (see `third_party/pico-sdk/lib/lwip/COPYING`)

## cyw43-driver

- Path: `third_party/pico-sdk/lib/cyw43-driver`
- Copyright: Copyright (C) 2019-2022 George Robotics Pty Ltd
- License: BSD-3-Clause, personal/non-commercial use only (see
  `third_party/pico-sdk/lib/cyw43-driver/LICENSE`); when built for
  RP2040/RP2350 targets (as this project does), the separate `LICENSE.RP`
  grant applies instead, permitting use with Raspberry Pi Ltd semiconductor
  devices (see `third_party/pico-sdk/lib/cyw43-driver/LICENSE.RP`)

## mbedTLS

- Path: `third_party/pico-sdk/lib/mbedtls`
- Copyright: Copyright The Mbed TLS Contributors
- License: Dual Apache-2.0 OR GPL-2.0-or-later (see
  `third_party/pico-sdk/lib/mbedtls/LICENSE`); picofuse uses it under
  Apache-2.0

## TinyUSB

- Path: `third_party/pico-sdk/lib/tinyusb`
- Copyright: Copyright (c) 2018, hathach (tinyusb.org)
- License: MIT (see `third_party/pico-sdk/lib/tinyusb/LICENSE`)

## BTstack

- Path: `third_party/pico-sdk/lib/btstack`
- Copyright: Copyright (C) 2009 BlueKitchen GmbH
- License: BSD-3-Clause, personal/non-commercial use only (see
  `third_party/pico-sdk/lib/btstack/LICENSE`); commercial licensing is
  available directly from BlueKitchen GmbH

## LittleFS

- Path: `third_party/littlefs`
- Copyright: Copyright (c) 2022, The littlefs authors. Copyright (c) 2017,
  Arm Limited
- License: BSD-3-Clause (see `third_party/littlefs/LICENSE.md`)

## Pimoroni Presto ST7701 driver

- Path: `src/picofuse/dev/st7701` - the init sequence, timing and PIO
  programs are adapted from <https://github.com/pimoroni/presto>
  (`drivers/st7701`), for `pimoroni_presto` builds only
- Copyright: Copyright (c) 2024 Pimoroni Ltd
- License: MIT, reproduced in full:

```
MIT License

Copyright (c) 2024 Pimoroni Ltd

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## picotool

- Path: `third_party/picotool`
- Copyright: Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd.
- License: BSD-3-Clause (see `third_party/picotool/LICENSE.TXT`)
- A separate program, installed alongside picofuse and not linked with it

## libusb

- Not included in this repository. On a Mac, a copy of the library which
  `picotool` was built with is installed, unmodified other than its install
  name and signature
- License: LGPL-2.1-or-later (see <https://github.com/libusb/libusb>)

---

Not all of the above are linked into every build - cyw43-driver and lwIP
are only pulled in for Wi-Fi-capable boards (`pico_w`, `pico2_w`), and
mbedTLS, TinyUSB, BTstack and LittleFS are vendored as submodules for
planned future use but are not yet linked by this project's build.
