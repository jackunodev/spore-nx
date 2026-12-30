"""Download the third-party sources into third_party/ and unpack them. usage: fetch.py vkd3d | llvm-mingw ...
Files already in third_party/downloads are used when their checksum is right."""
import hashlib, os, shutil, sys, tarfile, urllib.request, zipfile

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'third_party')
# name: (address, file, SHA-256, folder it unpacks to)
WHAT = {
    'vkd3d': ('https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz', 'vkd3d-2.1.tar.xz',
              '7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a', 'vkd3d-2.1'),
    'llvm-mingw': ('https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-x86_64.zip', 'llvm-mingw.zip',
                   '3a8a99a53ba23f48e8f9c41214e3170a97aeb1b0b7d9dd2eb4e2c514669a2797', 'llvm-mingw-20261215-ucrt-x86_64'),
}


def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while d := f.read(1 << 20):
            h.update(d)
    return h.hexdigest()


def fetch(name):
    url, file, sha, folder = WHAT[name]
    home = os.path.join(ROOT, name)
    if os.path.isdir(os.path.join(home, folder)):
        return print(name + ': already there')
    os.makedirs(os.path.join(ROOT, 'downloads'), exist_ok=True)
    path = os.path.join(ROOT, 'downloads', file)
    if not os.path.exists(path) or digest(path) != sha:
        print('downloading', url, flush=True)
        with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'curl/8'}), timeout=60) as r, open(path + '.part', 'wb') as f:
            shutil.copyfileobj(r, f, 1 << 20)
        found = digest(path + '.part')
        if found != sha:
            os.remove(path + '.part')
            sys.exit('error: %s has the wrong checksum\n  needed: %s\n  found:  %s' % (url, sha, found))
        os.replace(path + '.part', path)
    # Unpacked under another name first, so that an interrupted run does not look complete.
    tmp = os.path.join(home, 'unpacking')
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    if file.endswith('.zip'):
        with zipfile.ZipFile(path) as z:
            z.extractall(tmp)
    else:
        with tarfile.open(path) as t:
            t.extractall(tmp, **({'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}))
    os.replace(os.path.join(tmp, folder), os.path.join(home, folder))
    shutil.rmtree(tmp)
    print(name + ': unpacked')


if __name__ == '__main__':
    if len(sys.argv) < 2 or any(n not in WHAT for n in sys.argv[1:]):
        sys.exit(__doc__)
    for n in sys.argv[1:]:
        fetch(n)
