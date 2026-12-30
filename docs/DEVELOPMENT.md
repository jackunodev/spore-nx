# Development notes

How the port is built and checked. For building and playing it, see the [README](../README.md). Run all commands in the project's
main folder.

## Measurements

| Measurement | Result |
| --- | --- |
| Code section identified as instructions or jump tables | 95.3% (nearly all the rest is padding) |
| Functions translated | 93,544 of 93,545 |
| Static initialisers run before WinMain | 31,266 |
| Full compile, 9 workers, -O1 | about 3 minutes |
| `SporeNX.nro` | 65 MB |

The one entry not translated (`1209250`) is a data table mistaken for code. It stops with a message if ever
reached.

## Checks

- `tools/bootcmp.py` runs the original x86 start-up and the translated one with the same Windows
  layer and the same fake clock, then compares guest memory (image data and heap) at `WinMain`.
- `tools/difftest.py` compares single functions from random states. About a third of the functions
  cannot be compared because random input makes the original fault, loop or call elsewhere.
  Known harmless differences: the sign bit of a NaN, and `cpuid`, which reports a fixed CPU model.

- `tools/wintest.py` compares the runtime's C library, text and calendar functions with the ones of this
  PC's Windows.
- `runtime/test.c` tests threads, locks, events and files through the calls the game uses.

Latest results:

- Start-up comparison: 0 of 1.9 million non-zero words differ at `WinMain`. It does not cover anything after that.
- Windows comparison: 7,125 of 7,126 results equal. The exception is `swscanf` on empty text, where the
  port returns EOF as documented.
- Thread and file tests: pass with every thread switching pattern tried.
- 5,000 random functions, seed 5: 3,184 compared, 4 with harmless differences (NaN sign, `cpuid`, interrupt flag).

- `tools/d3dtest.py` compares pictures with Microsoft's Direct3D (3,446 results, 0 differ, with the PC build), `tools/hlsltest.py` the run-time shader
  compiler with Microsoft's, and `tools/soundtest.py` checks the mixer. All pass.

- The ARM64 code reaches the main menu in the emulator (about 8 minutes) with the same draws as the PC version. Pictures load in the
  background, so at that speed the menu shows the game's 8x8 placeholders for some minutes. Building with `EXTRA_CFLAGS=-DDRAW_TRACE`
  logs the draws of some menu frames and skips the films.

The emulator changes threads at runtime calls only and has a single CPU, so it cannot show every race
that three real cores can.

## Files

- `tools/pe.py`: executable reader
- `tools/analyze.py`: finds all code, functions and jump tables
- `tools/lift.py`: x86 to C translator
- `tools/survey.py`: translates everything, in 400 parts
- `tools/compile.py`: compiles changed parts in parallel
- `tools/gen_image.py`: writes the memory image and import table
- `tools/emu.py`: boots the ARM64 build on the PC
- `tools/reach.py`: lists missing Windows functions reachable from given functions
- `tools/showfn.py`: disassembles functions
- `runtime/guest.h`: CPU state, memory access and SSE/MMX/x87 helpers used by the generated C
- `runtime/core.c`: guest memory, function dispatch, allocators, process start
- `runtime/threads.c`: threads, waiting, locks, handles
- `runtime/files.c`: path mapping, files, folders, `FILE` streams
- `runtime/user.c`: window, messages, screen; answers for devices that are absent
- `runtime/crt.c`, `runtime/win.c`: rest of the C runtime; modules, clock, registry, Steam stub
- `runtime/d3d9.c`, `runtime/shader.c`: Direct3D 9 on OpenGL 4.3, shader bytecode to GLSL
- `runtime/hlsl.c`: the game's run-time shader compiler, with vkd3d (`third_party/build_vkd3d.sh`)
- `runtime/progcache.c`: finished shader programs kept on disk
- `runtime/present.c`: picture, mouse pointer, pictures per second and short messages onto the window
- `runtime/dsound.c`, `runtime/sound_*.c`: DirectSound mixer and the output of each machine
- `runtime/input.c`: controller and touch as mouse and keyboard, with a layout for each stage
- `runtime/menu.c`: reads the game's window tree and finds the buttons for the D-pad, A and B
- `runtime/hints.c`, `tools/hints.py`, `tools/pad_picture.py`: Switch buttons in the game's texts and on its Control Settings page
- `runtime/guest_neon.h`: the MMX and SSE2 integer operations with NEON, mostly for the film decoder
- `runtime/host_emu.c`, `runtime/host_nx.c`, `runtime/host_pc.c`: what differs between the emulator, the Switch and the PC
- `runtime/skin.c`: before each step of painting a creature's skin, looks up again the textures the game had remembered
  (one of them was gone on the console after the cell stage, which crashed the game)
- `runtime/files_nx.c`: files on the Switch, with a cache; `tools/filetest.sh` tests it on the PC
- `drive.sh`, `say.sh`: steer a hidden PC run with written commands and take pictures
- `dbg.sh`: link the PC version with a changed copy of one file
- `setup.sh`: the whole build in one go; `tools/check_game.py` checks the game version, `tools/fetch.py` downloads vkd3d and llvm-mingw
- `devkit.sh`: finds devkitPro for the build scripts
- `third_party/vkd3d_port/`: configuration and stand-ins for building the needed part of vkd3d

## Commands (Git Bash)

Set these first when the folders are elsewhere:

- `SPORE_DIR`: the installed game, `C:/Games/SPORE` when not set
- `DEVKITPRO_WIN`: devkitPro, looked for in your user folder and in `C:/devkitPro` when not set

`setup.sh` runs the steps for the Switch version. For the PC version and the checks:

```bash
bash setup.sh "$SPORE_DIR" --pc
.venv/Scripts/python -m pip install -r requirements-dev.txt      # Python 3.11 or later
```

The single steps:

```bash
export SPORE_DIR=${SPORE_DIR:-C:/Games/SPORE}; E=$SPORE_DIR/SporebinEP1/SporeApp.exe; P=.venv/Scripts/python; . ./devkit.sh
$P tools/analyze.py $E build/analysis.json
$P tools/survey.py $E build/analysis.json build/c
$P tools/gen_image.py $E build
bash build.sh emu && bash run.sh 60 1 2 3      # boot with three thread switching patterns
TRACE=f_00f48810:4 $P tools/emu.py build/boot.elf build/image.bin      # print calls below a function
bash build.sh test && EMU_ENTRY=emu_test $P tools/emu.py build/test.elf build/image.bin
$P tools/wintest.py build/boot.elf build/image.bin
bash build.sh nx        # build/SporeNX.nro
$P tools/pad_picture.py $SPORE_DIR build/extra                           # pictures and layout of the Control Settings page
$P tools/hints.py $SPORE_DIR build/extra/zz_switch.package -v             # the English texts with Switch buttons, and those pictures
bash build_pc.sh        # build/spore.exe
SHOW=1 SPORE_USER=build/user_play build/spore.exe       # play on this PC in a window
bash pc.sh 30           # hidden run of 30 seconds, one picture a second in build/shots_pc
$P tools/bootcmp.py build/boot.elf build/image.bin
$P tools/d3dtest.py                      # same scenes on Microsoft's Direct3D and on ours; needs an unlocked screen
$P tools/d3dtest.py build/boot.elf       # the same with the ARM64 code
$P tools/hlsltest.py build/boot.elf build/image.bin
$P tools/soundtest.py build/boot.elf build/image.bin
bash tools/filetest.sh
$P tools/difftest.py $E build/analysis.json build/c/survey.json $D/devkitA64/bin build/diff 5000 4 9
```

## Folders the game sees

| Game path | PC emulator | Switch |
| --- | --- | --- |
| `C:\Games\SPORE` (never written) | the installed copy | `/switch/sporeport/game` |
| `C:\Users\Player` | `build/user` | `/switch/sporeport/user` |

## Input and the game's memory

The SD folder is still called `sporeport`, because the program looks for the game and the saved games there. Name, version and
icon (`icons/galaxy_c.jpg`, drawn by `icons/make_galaxy.py`) are set in `build.sh`.

In the cell stage the game swims towards the mouse, so the left stick moves an invisible one; the pointer shows again with the
right stick, A, B or touch. Clicking a text field opens the console's keyboard: the focused window is `[[0x15fdc44]+0x68c]`,
and only `WinTextEdit` (vtable `0x14464b8`) takes text. While a film plays (a screen-sized texture changes with nearly every
picture) the processor runs at its fast speed.

The keys come from the game's own `TriggerConfig*` files (group `0x24a4f5a` in the packages). The stage is the active mode of
`App::cGameModeManager` (`[0x15fe8a8]`); the pause state is `[0x167fae4]+0x48` bit 0, and `[0x15fe894]+0x16d` in the cell stage.
On the PC, `answer TEXT` stands for the console's keyboard and `pad LX LY RX RY BUTTONS` in a `drive.sh` command file moves a controller.

## Still to do

1. Confirm the creature stage on a console, then play tribe, civilisation and space.
2. C++ exceptions, `longjmp`, network and input methods are not implemented. A missing Windows function stops the game with
   its name in the log.
3. Speed of the intro film and of heavy scenes.
4. In the first adventure a few thin, half transparent triangles show near objects that fade in front of the camera.

## Known risks

- **Speed.** Spore is demanding and the Switch CPU is slow. The generated code favours correctness
  over speed.
- **Memory ordering.** x86 threads see writes in order; ARM threads may not. Lock-free code in the
  game could fail rarely and at random. The tests run single-threaded and cannot show this.
- **C++ exceptions and SEH** unwind the x86 stack. They need dedicated runtime support.
- **x87 precision.** Values are held as doubles, not 80-bit.
- **Memory.** Game, translated code and textures must fit in about 3 GB, so the port has to start
  with full memory access (title override), not from the album applet.

## References

- [Spore ModAPI](https://github.com/Spore-Community/Spore-ModAPI): 1,670 named functions; 1,031 of the
  `march2017` addresses are function entries in this executable, against 209 for the `disk` set. Use
  `SDKtoGhidra/SporeGhidra_march2017.xml`.
- [ddg-recomp](https://github.com/resterle/ddg-recomp) (GPL-3.0): the same approach for a 2004
  Direct3D 8 game. Its design was studied for the execution model here.
- [recomp-toolkit](https://github.com/wraitii/recomp-toolkit) (MIT): runs a build of this same game on Apple
  silicon Macs with the same approach. The code addresses compared so far are identical, so its remarks about the game apply here.
- [spore-decomp](https://github.com/NoahBPeterson/spore-decomp) (GPL-2.0): names and file formats, for reading only.
- [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw) (no licence, so ideas only): a recompiled game that runs on a Switch with OpenGL.

## Third-party downloads (`third_party/`)

| What | Licence | Used for |
| --- | --- | --- |
| recomp-toolkit | MIT | reference |
| vkd3d 2.1 | LGPL-2.1 | compiling the game's shaders at run time |
| llvm-mingw 20261215 | Apache-2.0 with LLVM exception and others | building the PC version |

## What other Switch ports ran into

- Building a GL program takes 90 to 150 ms on the console, so finished programs must be cached on the SD card.
- `glBlitFramebuffer` in the console's Mesa 20.1 can write to the wrong place. Draw a textured rectangle instead.
- Handing game memory straight to the system's file calls froze the console. Copy through a separate buffer.
- Unaligned atomic operations fault.
- Programs may read the clock register `cntpct_el0` but not `cntvct_el0`. The PC emulator allows both; `build.sh nx` checks this.
- Audio crackles at thread priority 59; 0x2B works.

## Peculiarities of the game

- It draws one picture per `WM_PAINT`, so `InvalidateRect` has to lead to that message.
- `0xf66fda` locks an index buffer with the number of indices as the size in bytes. Everything it writes must be uploaded, or
  planets become spikes. Planets saved by a faulty version stay faulty.
- Direct3D features not offered to the game: depth textures (D24S8, D16, INTZ) and multisampling. It may choose simpler shadows because of that.
- `fxsave` at `0x4f81b4` is run when a creator opens.
