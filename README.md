<p align="center"><img src="icons/galaxy_c.jpg" width="192" alt="SporeNX: a spiral galaxy"></p>

# SporeNX

Spore for Nintendo Switch, as a native port. The original Windows program is translated to C, compiled for the Switch's
processor, and linked with new code in place of Windows, Direct3D 9, DirectSound and DirectInput.

**Bring your own game.** There are no game files here and no finished `.nro` to download. `setup.sh` builds `SporeNX.nro` on
your PC from your own copy of Spore. The result contains the translated game, so please do not share it or ask for one.

This is an unofficial fan project, not affiliated with or endorsed by Electronic Arts.

> **No longer maintained.** This repository is archived: there will be no updates, and issues and pull requests are closed.
> You are welcome to fork it and carry on.

## Status: beta (0.2.0)

| Part | State |
| --- | --- |
| Start, menus, sound | work on the console |
| Cell stage | played through on the console |
| Creature stage | crashed on the console after the creature editor. A fix is in, but not confirmed on a console. It starts and runs on the PC |
| Creature, building, spaceship and adventure creators, Sporepedia | work on the PC |
| Space stage, adventures | the first minutes work on the PC |
| Tribe and civilisation stages | not tested |
| Online features | not supported |

On the console most scenes hold the game's limit of 30 pictures per second. Heavy scenes were at 20 to 27 and the intro film
was slower. The first picture took about 21 seconds.

Save often, and keep a copy of `/switch/sporeport/user` on your PC.

## What you need

- A Switch that runs homebrew (tested with Atmosphère), with about 6 GB free on the SD card
- **Spore Collection from GOG**, installed on the PC. Only one version of `SporebinEP1/SporeApp.exe` works, and the script
  checks it (SHA-256 `922af7c7908af2614b9caca2ffb1ec2353442022fd124866105724acaa24c26e`). Other versions, such as Steam or
  EA App, are refused unless their file is identical
- A Windows PC with about 5 GB free (1 GB for this project, the rest for devkitPro)
- [Git for Windows](https://git-scm.com/download/win), which includes Git Bash
- [Python](https://www.python.org/downloads/) 3.9 or later
- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the Switch tools, in a folder without spaces. Then run this in its MSYS2 window:

```bash
pacman -S switch-dev switch-mesa switch-libdrm_nouveau
```

## Build

In Git Bash, in the folder of this project:

```bash
bash setup.sh "C:/Games/SPORE"
```

Give the folder of your own installation. It is only read, never changed. The script checks the game and the tools, downloads
vkd3d (1.5 MB) and two Python packages, translates and compiles. That took 6 minutes on a PC with 12 threads;
slower PCs need longer. If it stops, fix what it names and run it again: finished work is kept. If memory runs short, use fewer
compilers: `JOBS=2 bash setup.sh ...`

On the first start the game reports that it cannot reach the Spore servers. That is expected: close the message and play.

Add `--pc` to also build a version for this PC (a further download of 190 MB). To play it:

```bash
SHOW=1 SPORE_DIR="C:/Games/SPORE" SPORE_USER=build/user_play build/spore.exe
```

## Install on the Switch

1. Copy the folder `build/sdcard/switch` to the SD card.
2. Copy `Data`, `DataEP1` and `bp1content` from the installed game to `/switch/sporeport/game/` on the card (5.9 GB). Keep
   `zz_switch.package`, which is already in `game/DataEP1`: it shows Switch buttons in the game's texts.
3. Hold R while starting any installed game to open the homebrew menu. From the album there is not enough memory.
4. Start SporeNX.

To update, replace `SporeNX.nro` and `image.bin` in `/switch/sporeport/`. Your saved games are in `/switch/sporeport/user`.

## Controls

The controls follow the stage being played; its name shows for a moment when it changes. While the game is paused by a dialog,
menu or conversation, the menu column applies. Tribe and civilisation keep their own column.

| Control | Menus, editors | Cell | Creature | Adventure | Tribe, civilisation | Space |
| --- | --- | --- | --- | --- | --- | --- |
| Left stick | pointer | swim | walk | walk | pointer | fly |
| Right stick | camera | pointer | camera | camera | move over the map | pointer |
| L + right stick | | camera | pointer | pointer | | camera |
| A | left click | left click | left click | left click | left click | left click |
| B | back (red cross), else right click | right click | jump | jump | right click | right click |
| X | Space | Space | nearest creature | nearest creature | Space | quick zoom out |
| Y | Enter | Tab | ability set | ability set | Tab | quick zoom in |
| L, R | Shift, Control | R: Shift | R: Shift (sprint in adventures) | R: sprint | turn the camera | R: Shift |
| ZL, ZR | zoom out, in | zoom | zoom | zoom | zoom | height |
| D-pad | next item in that direction | 1 2 3 4 | abilities 1 to 4 | abilities 1 to 4 | 1 2 3 4 | 1 2 3 4 |
| Right stick pressed | Tab | | reset the camera | reset the camera | | mission log |
| L + R held | | | | | Delete | |
| Minus held | Alt | | | | | |

Everywhere: touch points and clicks, plus is Escape, minus changes between the stage's controls and the menu controls,
pressing the left stick shows or hides the number of pictures per second. "Show FPS Counter" in the Graphic Settings does the same
and is remembered (it is the game's "Full Screen Mode", which has no other use here). "MAX" is the longest wait between two pictures
in the last half second. D-pad order: up 1, right 2, down 3, left 4.

In menus, dialogs and editors, and in a stage while the game is paused, the D-pad moves the pointer from one button,
text field, slider, Sporepedia card or creature part to the next, A chooses it and B goes back. On a slider the D-pad
moves the knob by a quarter. Lists scroll at their edge. When a message with a green check appears the pointer goes to
the check, and after a D-pad press or plus it goes to the first entry of a menu that opens. A question that can be
refused starts on the refusal, so pressing A twice deletes nothing. In an editor B stays the right click; it does not
press the cross that leaves the editor. The left stick still moves the pointer freely.

## Problems

- **"this SporeApp.exe is another version"**: the port uses fixed addresses in the program, so only the version above works.
- **"not enough memory"**: start the homebrew menu through a game (hold R), not through the album.
- **Crash**: `/switch/sporeport/log.txt` says what happened. Copy it before starting again. There is no support here, but the log
  and [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) are the place to start if you want to look for the cause.
- **Old icon on the console**: delete older `.nro` files of this port, and make a HOME menu shortcut again if you use one.

If you fork this, never publish game files, `image.bin`, a built `.nro` or anything else from `build/`.

## More

- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): how it works, the files, checks and known risks
- [THIRD_PARTY.md](THIRD_PARTY.md): credits and licences of what the build uses
- [LICENSE](LICENSE): MIT, for the files in this repository. It gives no rights to Spore, which belongs to Electronic Arts
