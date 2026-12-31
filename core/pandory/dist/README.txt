REICAST (DREAMCAST) FOR THE PANDORY DX
======================================
The Dreamcast emulator reicast r7, from its OpenPandora version, for one or two
players. Eight games were tried on the cabinet: Marvel vs. Capcom 2, Crazy Taxi 2,
Soulcalibur, Sonic Adventure 2, Jet Set Radio, Unreal Tournament, Shenmue
(disc 1) and Space Channel 5 (see SPEED).
No games or BIOS files are included.

INSTALL
1. Copy the folders "pandory" and "roms_pandory" to the root of your card.
2. BIOS: put your own Dreamcast files in  pandory/reicast/data/
      dc_boot.bin    2 MB (dc_bios.bin is the same file)
      dc_flash.bin   128 KB
   Without them a simple replacement is used. Many games then do not start,
   and there is no music from the disc. The console's clock is set by itself.
3. Games: put them in  pandory/reicast/games/  (folders in it are searched too)
      .chd    one file, the smallest; the usual version 5 works
      .cue    with its .bin files, each game in a folder of its own
      .gdi    with its track files, each game in a folder of its own
      .cdi    not tested
4. Start "reicast" from the scripts list and choose a game.

CONTROLS (both players)
  Stick           the pad and the analog stick together (see JOYSTICK IS)
  A B C D E F     A  B  X  Y  L  R        BUTTONS: NORMAL
                  X  Y  L  A  B  R                 FIGHTING
                  R  L  A  B  X  Y                 DRIVING (gas, brake)
  Start           Start
  1 + 2 together  the menu (Select does the same)
  Start + D       quit (hold Start, press button 4; player 2: Start + N)
In the list and the menu: stick to move, A or Start chooses, B goes back.
The Start keys act a tenth of a second late, so that pressing both opens the
menu without starting the game first.

THE MENU (1 + 2)
  VOLUME          the emulator's own level, 100 percent at first; the cabinet's
                  volume knob comes on top
  BUTTONS         the three layouts above
  JOYSTICK IS     PAD AND STICK, PAD, ANALOG STICK
  FRAME SKIP      AUTO leaves out a picture when the graphics cannot keep up,
                  never two in a row
  SHADOWS         OFF is faster in games that use them
  TRANSPARENCY    FAST sorts less exactly
  KEEP FULL SPEED ON: when a game is too heavy, the emulator lets the console's
                  processor wait less or do a little less, by itself, so that
                  the game and its music keep their speed. Games that run at
                  full speed anyway are left alone. OFF if a game acts up
  SHOW SPEED      percent of the real speed, pictures shown and left out
  DISC            only for games with several discs: choose the disc with left
                  and right, A puts it in. The game sees the lid open and close;
                  some go to the Dreamcast's own menu then: choose Play there.
                  Name the files alike: "Shenmue (Disc 1)", "Shenmue (Disc 2)"
  BACK TO THE GAME LIST, QUIT
These are kept for each game.

FILES IT MAKES IN pandory/reicast/
  reicast.log         the log of the last start. If something is wrong or slow,
                      send it. An empty file named "nolog" stops it.
  vmu_save_*.bin      the two memory cards: your saves. Cards of the first test
                      builds are repaired at the start
  data/dc_nvmem.bin   the console's settings
  settings/, emu.cfg  the menu's and the emulator's settings
Saves are written while you play. End with QUIT, not by switching off.

SPEED, on the cabinet (100 percent = as fast as the console)
  Marvel vs. Capcom 2   99 to 100 percent, 59 to 60 pictures a second in a fight
  Soulcalibur           99 to 100 percent, about 48 of 60 pictures in a fight
  Crazy Taxi 2          99 to 100 percent, 41 to 60 of 60 pictures
  Sonic Adventure 2     98 to 100 percent, 36 to 40 of 60 in the first level
  Jet Set Radio         99 to 100 percent, 30 pictures (the game has no more)
  Space Channel 5       99 to 100 percent, 30 pictures (the game has no more)
  Shenmue               97 to 100 percent in the house, 24 to 30 pictures
  Unreal Tournament     95 to 100 percent in most of a match, 80 to 90 in the
                        heaviest places
Other games may be slower. FRAME SKIP leaves out the missing pictures. The log
says every two seconds how fast the game ran and what each of the four cores
did ("profile:" lines).

NOT EMULATED
Pictures a game draws for its own use, not for the screen: Crazy Taxi 2's pause
menu, for example, stands on black instead of on the stopped game.

SWITCHES, to compare (add in front of ./"$BIN_NAME" in
roms_pandory/scripts/reicast.sh; everything is on unless switched off)
  PANDORY_REC=0             the processor translator without the new steps
  PANDORY_TA_THREAD=0       no thread of its own for lists and textures
  PANDORY_SOUND_THREAD=0    no thread of its own for sound
  PANDORY_DISC_THREAD=0     no reading ahead on the disc
  PANDORY_MERGE=0           no joining of draws
  PANDORY_PIN=0             the system chooses the cores
  PANDORY_GAMES=<folder>    another folder with games

LICENCE
reicast is free software under the GNU GPL version 2 (LICENSE.txt). Source:
https://github.com/reicast/reicast-emulator tag r7, with the changes of
reicast-pandory.patch, which belongs to this package: keep them together when
you pass it on. Third parties: licenses/. Dreamcast is Sega's; this is not.
Built with Linaro GCC 6.3.1 for ARMv7 against the cabinet's SDL 2.0.7.
