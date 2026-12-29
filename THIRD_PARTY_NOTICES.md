# Third-party notices

isère is licensed under [Apache-2.0](LICENSE). A firmware or binary built from it also contains third-party code, listed below. **If you distribute one, include this file and the `licenses/` folder with it.** isère and your app keep their own licences.

Everything here is permissively licensed except dqlite, which is [LGPL-3.0 with a static-linking exception](#dqlite) and only built in with `ISERE_WITH_RAFT`, and [libgcc](#newlib-and-libgcc), whose exception covers ordinary use.

| Component | In builds | Licence | Text |
|---|---|---|---|
| [FreeRTOS](#freertos) | all | MIT | [FreeRTOS-MIT](licenses/FreeRTOS-MIT.txt) |
| [QuickJS-ng](#quickjs-ng) | `JS_RUNTIME=quickjs` | MIT, Unicode-3.0 | [quickjs-MIT](licenses/quickjs-MIT.txt), [quickjs-Unicode-3.0](licenses/quickjs-Unicode-3.0.txt) |
| [JerryScript](#jerryscript) | `JS_RUNTIME=jerryscript` | Apache-2.0, MIT | [Apache-2.0](licenses/Apache-2.0.txt), [jerryscript-errol-MIT](licenses/jerryscript-errol-MIT.txt) |
| [Mbed TLS](#mbed-tls) | all | Apache-2.0 | [Apache-2.0](licenses/Apache-2.0.txt) |
| [libuv](#libuv) | all | MIT, ISC | [libuv-MIT](licenses/libuv-MIT.txt), [libuv-queue-ISC](licenses/libuv-queue-ISC.txt) |
| [lwIP](#lwip) | boards | BSD-3-Clause | [lwip-BSD-3-Clause](licenses/lwip-BSD-3-Clause.txt) |
| [newlib and libgcc](#newlib-and-libgcc) | boards | BSD-style; GPL-3.0 with the GCC Runtime Library Exception | [newlib](licenses/newlib.txt) |
| [NXP MCUXpresso SDK](#nxp-mcuxpresso-sdk) | FRDM-K64F | BSD-3-Clause | [nxp-BSD-3-Clause](licenses/nxp-BSD-3-Clause.txt) |
| [Arm CMSIS](#arm-cmsis) | FRDM-K64F, Pico 2 | Apache-2.0 | [Apache-2.0](licenses/Apache-2.0.txt) |
| [Raspberry Pi Pico SDK](#raspberry-pi-pico-sdk) | Pico 2 | BSD-3-Clause, MIT | [pico-sdk-BSD-3-Clause](licenses/pico-sdk-BSD-3-Clause.txt), [pico-printf-MIT](licenses/pico-printf-MIT.txt) |
| [TinyUSB](#tinyusb) | Pico 2 | MIT | [tinyusb-MIT](licenses/tinyusb-MIT.txt) |
| [nanopb](#opentelemetry-export) | `ISERE_WITH_OTEL` | Zlib | [nanopb-Zlib](licenses/nanopb-Zlib.txt) |
| [opentelemetry-proto](#opentelemetry-export) | `ISERE_WITH_OTEL` | Apache-2.0 | [Apache-2.0](licenses/Apache-2.0.txt) |
| [librdkafka](#opentelemetry-export) | `ISERE_WITH_OTEL` | BSD-2-Clause | [librdkafka-BSD-2-Clause](licenses/librdkafka-BSD-2-Clause.txt) |
| [dqlite](#dqlite) (its Raft core) | `ISERE_WITH_RAFT` | LGPL-3.0 with a static-linking exception | [dqlite-LGPL-3.0](licenses/dqlite-LGPL-3.0.txt), [GPL-3.0](licenses/GPL-3.0.txt) |
| [littlefs](#littlefs) | `ISERE_WITH_RAFT` | BSD-3-Clause | [littlefs-BSD-3-Clause](licenses/littlefs-BSD-3-Clause.txt) |

Versions are those of the submodules in `3rdparty/`. A Linux binary also uses the system's C library, which isère doesn't include.

## FreeRTOS

<https://github.com/raspberrypi/FreeRTOS-Kernel>, Raspberry Pi's fork of <https://github.com/FreeRTOS/FreeRTOS-Kernel>.

- Copyright (C) 2021 Amazon.com, Inc. or its affiliates. All Rights Reserved.
- Linux port: Copyright (C) 2020 Cambridge Consultants Ltd.
- RP2350 port: Copyright (c) 2021, 2024 Raspberry Pi (Trading) Ltd., partly under BSD-3-Clause ([text](licenses/pico-sdk-BSD-3-Clause.txt))

## QuickJS-ng

<https://github.com/quickjs-ng/quickjs>

- Copyright (c) 2017-2026 Fabrice Bellard
- Copyright (c) 2017-2025 Charlie Gordon
- Copyright (c) 2023-2026 Ben Noordhuis
- Copyright (c) 2023-2026 Saúl Ibarra Corretgé
- Unicode tables (`libunicode-table.h`): Copyright © 1991-2026 Unicode, Inc., under the Unicode License v3

## JerryScript

<https://github.com/jerryscript-project/jerryscript>, with isère's changes in `patches/jerryscript/`.

- Copyright JS Foundation and other contributors, http://js.foundation
- Number printing (`ecma-helpers-errol.c`): Copyright (c) 2016 Marc Andrysco, under MIT

## Mbed TLS

<https://github.com/Mbed-TLS/mbedtls>. Copyright The Mbed TLS Contributors. Offered under Apache-2.0 or GPL-2.0-or-later; isère uses it under Apache-2.0.

## libuv

<https://github.com/libuv/libuv>. isère's `src/internals/uv_poll.c` and `include/libuv/` come from it.

- Copyright (c) 2015-present libuv project contributors
- Copyright Joyent, Inc. and other Node contributors. All rights reserved.
- `queue.h`: Copyright (c) 2013, Ben Noordhuis, under ISC

## lwIP

<https://github.com/lwip-tcpip/lwip> (the Pico 2 uses the Pico SDK's copy). All under the same BSD-3-Clause text:

- Copyright (c) 2001-2004 Swedish Institute of Computer Science
- Copyright (c) 2001-2004 Leon Woestenberg and Axon Digital Design B.V., The Netherlands
- Copyright (c) 2002-2003 Adam Dunkels
- Copyright (c) 2007 Dominik Spies
- Copyright (c) 2007-2009 Frédéric Bernon, Simon Goldschmidt
- Copyright (c) 2010 Inico Technologies Ltd.
- Copyright (c) 2017-2018 Simon Goldschmidt
- Copyright (c) 2018 Jasper Verschueren

## newlib and libgcc

The Arm GNU toolchain links its C library, [newlib](https://sourceware.org/newlib/), into a board's firmware. [`licenses/newlib.txt`](licenses/newlib.txt) is newlib 4.4.0's full list of notices; its LGPL parts are for `*-linux` targets only. Another toolchain may come with another version.

libgcc, the compiler's support library, is GPL-3.0 with the GCC Runtime Library Exception, which puts no conditions on firmware built with GCC in the ordinary way.

## NXP MCUXpresso SDK

<https://github.com/nxp-mcuxpresso/mcux-sdk> and <https://github.com/nxp-mcuxpresso/mcux-sdk-examples>, vendored in `portable/frdm-k64f/sdk/`. Copyright 1997-2016 Freescale Semiconductor, Inc.; Copyright 2016-2024 NXP. The first repository as a whole is under NXP's own agreement, but each file vendored here is marked BSD-3-Clause.

## Arm CMSIS

<https://github.com/ARM-software/CMSIS_5>, vendored in `portable/frdm-k64f/sdk/CMSIS/`; the Pico 2 uses the Pico SDK's copy. Copyright (c) 2009-2023 Arm Limited. All rights reserved.

## Raspberry Pi Pico SDK

<https://github.com/raspberrypi/pico-sdk>. Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd. Its `printf` is Copyright (c) 2014-2019 Marco Paland, PALANDesign Hannover, Germany, under MIT.

## TinyUSB

<https://github.com/hathach/tinyusb>, through the Pico SDK. isère's USB descriptors and configuration for the Pico 2 come from its examples. All under the same MIT text:

- Copyright (c) 2018-2019 hathach, Ha Thach (tinyusb.org)
- USB networking (`dhserver.c`, `rndis_reports.c`): Copyright (c) 2015 Sergey Fetisov
- `portable/pico2/src/tusb_lwip_glue.c`: Copyright (c) 2020 Peter Lawrence, modified for the Pico by Floris Bos

## OpenTelemetry export

- [nanopb](https://github.com/nanopb/nanopb): Copyright (c) 2011 Petteri Aimonen
- [opentelemetry-proto](https://github.com/open-telemetry/opentelemetry-proto): Copyright The OpenTelemetry Authors
- The metrics encoding in `src/otel.c` follows [librdkafka](https://github.com/confluentinc/librdkafka)'s: Copyright (c) 2012-2022, Magnus Edenhill; 2023, Confluent Inc.

## dqlite

<https://github.com/canonical/dqlite>, unmodified. Copyright (C) 2017-2025 Canonical Ltd.

A product built with `ISERE_WITH_RAFT` uses the Raft implementation of dqlite, which is covered by the GNU Lesser General Public License version 3 with an exception. The exception allows linking it statically without providing the application's source or object code. The rest of the LGPL still applies: changes to dqlite's own files must be published under it, and an application's terms may not forbid modifying the dqlite part, or reverse engineering to debug such modifications.

## littlefs

<https://github.com/littlefs-project/littlefs>, unmodified. Copyright (c) 2022, The littlefs authors. Copyright (c) 2017, Arm Limited. All rights reserved.
