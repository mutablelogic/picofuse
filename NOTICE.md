# NOTICE

<!-- @brief: Third-party notices and licenses for components picofuse builds against or links. -->

picofuse
Copyright the picofuse contributors

This product is licensed under the Apache License, Version 2.0 (see
[LICENSE](LICENSE)). It builds against, and for Pico targets statically
links, third-party components pulled in via the `third_party/pico-sdk`
and `third_party/littlefs` submodules, and FatFs, TJpgDec and the Android MP3 decoder, vendored in `third_party/fatfs`, `third_party/tjpgd` and `third_party/pvmp3`. Their licenses are reproduced in full alongside their source,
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

## FatFs

- Path: `third_party/fatfs`
- Copyright: Copyright (C) 2025, ChaN, all right reserved.
- License: FatFs license, a 1-clause BSD-style license (see `third_party/fatfs/LICENSE.txt`)

## TJpgDec

- Path: `third_party/tjpgd`
- Copyright: Copyright (C) 2021, ChaN, all right reserved.
- License: TJpgDec license, a 1-clause BSD-style license, in the header of
  `third_party/tjpgd/tjpgd.c`

## Android MP3 decoder (PacketVideo)

- Path: `third_party/pvmp3`, from the Android Open Source Project
  (<https://android.googlesource.com/platform/frameworks/av>,
  `media/module/codecs/mp3dec`, commit
  `e2f098935447ca4945946de5cb69db843fe3f003`): `src` and `include`, without
  the ARM-mode assembly, which the RP2040's Cortex-M0+ can't run
- Copyright: Copyright (C) 1998-2009 PacketVideo; Copyright (c) 2005-2008,
  The Android Open Source Project
- License: Apache-2.0 (see `third_party/pvmp3/NOTICE`), with Google's
  disclaimer of patent rights in `third_party/pvmp3/patent_disclaimer.txt`
- Changed for picofuse, each change marked "Changed for picofuse":
  - `src/pv_mp3dec_fxd_op_c_equivalent.h`: 32-bit multiplies use 16-bit
    products, as its header describes
  - `src/pvmp3_huffman_parsing.cpp`: region ends kept within their table,
    and no writes past a granule's 576 lines
  - `src/pvmp3_dequantize_sample.cpp`, `src/pvmp3_mpeg2_stereo_proc.cpp`
    and `src/pvmp3_reorder.cpp`: mixed blocks' long blocks end at line 72
    for MPEG-2.5 at 8 kHz, not 36
  - `src/pvmp3_dec_defs.h`: a 2 KB main data buffer, not 8 KB
  - `src/pvmp3_dequantize_sample.cpp`, `src/pvmp3_stereo_proc.cpp` and
    `src/pvmp3_mpeg2_stereo_proc.cpp`: mixed blocks' first long band has
    its scale factor, and their intensity stereo starts after the band with
    the last line, and covers short band 12 alone

## Pimoroni Presto ST7701 driver

- Path: `src/picofuse/dev/st7701`, adapted from <https://github.com/pimoroni/presto>
  (`drivers/st7701`): the init sequence, timing and PIO programs, for
  `pimoroni_presto` builds only
- Copyright: Copyright (c) 2024 Pimoroni Ltd
- License: MIT (see `src/picofuse/dev/st7701/LICENSE`, installed as
  `docs/LICENSE.pimoroni-presto`)

## Raspberry Pi pico-extras I2S program

- Path: `src/picofuse/hw/pico/i2s.pio`, adapted from
  <https://github.com/raspberrypi/pico-extras>
  (`src/rp2_common/pico_audio_i2s/audio_i2s.pio`): the I2S output PIO
  programs, with their initialization changed for `hw_i2s`
- Copyright: Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
- License: BSD-3-Clause, by its SPDX identifier in the header of
  `src/picofuse/hw/pico/i2s.pio`: the same license and holder as the Pico
  SDK's (see `third_party/pico-sdk/LICENSE.TXT`)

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

Not all of the above are linked into every build:

- the Pico SDK and mbedTLS (for hashing): every board
- TinyUSB: every board, as a device for standard input and output over USB,
  or as a host with `PICOFUSE_USB`
- cyw43-driver and lwIP: boards with a CYW43, such as `pico_w`, `pico2_w` and
  `pimoroni_presto`
- the ST7701 driver: `pimoroni_presto`
- the pico-extras I2S program: every board
- TJpgDec: programs which decode JPEGs (`pix/jpeg.h`)
- the Android MP3 decoder: programs which decode MP3s (`snd/mp3.h`)
- BTstack and LittleFS: not yet linked, vendored for planned use
