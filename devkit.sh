# Sourced by the build scripts: sets D to the devkitPro folder, as a Windows path with forward slashes.
# Set DEVKITPRO_WIN when it is not in one of the usual places.
D=${DEVKITPRO_WIN:-}
if [ -z "$D" ]; then
    for p in "$HOME/devkitPro" /c/devkitPro; do [ -d "$p/devkitA64" ] && { D=$(cygpath -m "$p"); break; }; done
fi
[ -d "$D/devkitA64" ] || { echo "error: devkitPro with devkitA64 not found; set DEVKITPRO_WIN, for example to C:/devkitPro" >&2; exit 1; }
