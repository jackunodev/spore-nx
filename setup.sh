#!/bin/bash
# Builds SporeNX.nro from your own copy of Spore and prepares the folder for the SD card. Run it in Git Bash:
#   bash setup.sh ["C:/path/to/SPORE"] [--pc]
# --pc also builds build/spore.exe, which plays on this PC (a further download of 190 MB).
# The game folder is only read. It can be run again at any time and then does only what is missing.
# JOBS=N sets the number of parallel compilers; use a small number when memory runs short.
set -e
cd "$(dirname "$0")"
fail() { echo "error: $*" >&2; exit 1; }
step() { echo; echo "== $* ($((SECONDS / 60)) min)"; }
game=${SPORE_DIR:-C:/Games/SPORE}; pc=
for a in "$@"; do
    case $a in
        --pc) pc=1;;
        -h|--help) sed -n '2,7s/^# \{0,1\}//p' "$0"; exit 0;;
        -*) fail "unknown option $a";;
        *) game=$a;;
    esac
done
command -v cygpath > /dev/null || fail "run this in Git Bash on Windows"
game=$(cygpath -m "$game"); export SPORE_DIR=$game
if [ -z "$JOBS" ]; then JOBS=$(($(nproc) - 2)); [ $JOBS -ge 1 ] || JOBS=1; fi
export JOBS

step "Checking the tools"
python=
for p in python python3 "py -3"; do $p -c 'import sys; sys.exit(sys.version_info < (3, 9))' > /dev/null 2>&1 && { python=$p; break; }; done
[ -n "$python" ] || fail "Python 3.9 or later is needed: https://www.python.org/downloads/"
. ./devkit.sh
case $D in *" "*) fail "devkitPro must be in a folder without spaces: $D";; esac
for f in devkitA64/bin/aarch64-none-elf-gcc.exe libnx/lib/libnx.a tools/bin/elf2nro.exe tools/bin/nacptool.exe \
         portlibs/switch/lib/libEGL.a portlibs/switch/lib/libglapi.a portlibs/switch/lib/libdrm_nouveau.a portlibs/switch/include/GL/glcorearb.h; do
    [ -f "$D/$f" ] || fail "$D/$f is missing. In the devkitPro MSYS2 window run: pacman -S switch-dev switch-mesa switch-libdrm_nouveau"
done
echo "devkitPro: $D"
$python tools/check_game.py "$game"

step "Python packages"
[ -f .venv/Scripts/python.exe ] || $python -m venv .venv
P=.venv/Scripts/python
$P -c 'import capstone, PIL; from importlib.metadata import version as v; assert v("capstone") == "5.0.9"' 2> /dev/null ||
    $P -m pip install --disable-pip-version-check -r requirements.txt

step "vkd3d, the shader compiler"
$P tools/fetch.py vkd3d ${pc:+llvm-mingw}
targets=
[ -f third_party/build/libvkd3d_arm64.a ] || targets=arm64
[ -z "$pc" ] || [ -f third_party/build/libvkd3d_pc.a ] || targets="$targets pc"
[ -z "$targets" ] || TARGETS=$targets bash third_party/build_vkd3d.sh

step "Translating the game to C"
mkdir -p build/c build/extra
exe=$game/SporebinEP1/SporeApp.exe
$P tools/analyze.py "$exe" build/analysis.json > build/analysis.txt || fail "the analysis failed, see build/analysis.txt"
$P tools/survey.py "$exe" build/analysis.json build/c $JOBS
$P tools/gen_image.py "$exe" build

step "Compiling for the Switch with $JOBS compilers, the longest part"
bash build.sh nx

step "Switch buttons for the game's texts"
$P tools/pad_picture.py "$game" build/extra > /dev/null
$P tools/hints.py "$game" build/extra/zz_switch.package

if [ -n "$pc" ]; then step "Compiling for this PC"; bash build_pc.sh; fi

step "Folder for the SD card"
card=build/sdcard/switch/sporeport
mkdir -p $card/game/DataEP1
cp build/SporeNX.nro build/image.bin $card/
cp build/extra/zz_switch.package $card/game/DataEP1/
cat <<END

Done.
1. Copy the folder build/sdcard/switch to the SD card.
2. Copy Data, DataEP1 and bp1content from
     $game
   to /switch/sporeport/game/ on the card (5.9 GB). Keep zz_switch.package in game/DataEP1.
3. Start the homebrew menu by holding R while starting a game, then start SporeNX.
All of build/ is made from the game: for your own use only, do not share it.
END
