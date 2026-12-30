# reicast r7 for the Pandory DX

Branch `pandorydx`, based on tag `r7`. Everything for the device is in `core/pandory/` and `core/rend/mali/`; the rest of the
tree is changed only where `TARGET_PANDORY` needs it. The player's text is `dist/README.txt`.

## Build

Needed: the toolchain checkout (https://github.com/Poligraf/pandorydx-toolchain, here `/opt/pandorydx`) and the SDL 2.0.7 headers:
unpack `SDL2-2.0.7.tar.gz` and name the headers' folder `SDL2`, so that `<dir>/SDL2/SDL.h` exists.

    sh core/pandory/build.sh arm --sdk /opt/pandorydx --sdl-inc <dir>     # ../build/arm/reicast.elf
    sh core/pandory/package.sh --sdk /opt/pandorydx                       # ../dist/reicast.zip, for the root of the card
    sh core/pandory/build.sh pc                                           # ../build/pc/reicast.elf, for the tests

The build always starts from the beginning, because the Makefile does not see changed headers. ccache is used when installed.

## Tests (core/pandory/tests)

* `buttons_test.sh <pc reicast.elf> <a game> <work folder>`: every cabinet button in a running game, the menu and the way out.
  Needs a game of your own, and for some games your BIOS files in each work folder's `data/`. To see it fail, change one key in
  the table in `pandory.cpp` (B to `K_3`, or leave E out), build again and run it.
* `soulcalibur_test.sh <pc reicast.elf> <your Soulcalibur> <folder with the BIOS files> <work folder>`: the translator's text against the
  interpreter's, and memory cards over two starts.
* `library_test.py <games> <work folder> --bios DIR --pc ELF [--arm ELF]`: plays every game of a folder for four minutes with the same
  made-up button presses, unattended, and lists crashes, hangs, empty screens and scenes that look different from the interpreter's.
* `translator_test.py <arm reicast.elf built with -DREC_TEST> <BIOS folder> <any disc> <work folder>`: random SH4 code through the ARM translator under
  qemu and through the interpreter; every register and 1 MB of memory must agree. Run it after every change in `core/rec-ARM` and `core/hw/sh4/dyna`.
* `startkey_test.c`, `flash_test.c`, `cpu_test.c`, `yuv_test.cpp`, `cue_test.cpp`, `disc_test.cpp`, `texconv_test.cpp`: the first lines of each file say how to build
  it, and most also name the `-D` switch that must make it fail.

## Controls

| | Player 1 | Player 2 |
|---|---|---|
| Stick | arrows | PageUp PageDown Home End |
| Buttons 1-6 | A B C D E F | K L M N O P |
| Start | 1 | 2 |
| Menu | 1 + 2, or Select (I) | 1 + 2, or Select (9) |
| Quit | hold Start, press button 4 | the same |

No games, BIOS files or anything made from them belong in this repository or in the package.
