"""Check that a folder holds the supported game. usage: check_game.py SPORE_FOLDER
The port uses fixed addresses inside SporeApp.exe, so only this one file works. Nothing is written."""
import hashlib, os, sys

EXE, SIZE = 'SporebinEP1/SporeApp.exe', 24888320
SHA256 = '922af7c7908af2614b9caca2ffb1ec2353442022fd124866105724acaa24c26e'     # GOG Spore Collection, file date 2016-07-08
NEEDED = ('Data/Spore_Graphics.package', 'Data/PatchData.package', 'DataEP1/Spore_EP1_Data.package', 'bp1content')


def problem(folder):
    exe = os.path.join(folder, EXE)
    if not os.path.isfile(exe):
        return '%s not found in %s. Give the folder of the installed Spore Collection (with Galactic Adventures).' % (EXE, folder)
    with open(exe, 'rb') as f:
        found = hashlib.sha256(f.read()).hexdigest()
    if found != SHA256:
        return ('this SporeApp.exe is another version and cannot be used.\n  needed: %s, %d bytes (GOG Spore Collection)\n  found:  %s, %d bytes'
                % (SHA256, SIZE, found, os.path.getsize(exe)))
    missing = [n for n in NEEDED if not os.path.exists(os.path.join(folder, n))]
    if missing:
        return 'the game folder is not complete, missing: ' + ', '.join(missing)


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    p = problem(sys.argv[1])
    if p:
        sys.exit('error: ' + p)
    print('game: supported version')
