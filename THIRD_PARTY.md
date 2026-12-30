# Third-party software

Nothing listed here is included in this repository. The build uses it from where you install or download it.

## recomp-toolkit (MIT)

https://github.com/wraitii/recomp-toolkit

The choice of compiler options in `runtime/hlsl.c` follows its `dx/d3dx9_compile.cpp`. Its licence:

    MIT License

    Copyright (c) 2026 Lancelot de Ferrière
    Copyright (c) 2026 veritr1x

    This license applies to the native implementation described in NOTICE. It does not
    relicense the original game materials identified there.

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

## vkd3d 2.1 (LGPL-2.1 or later)

https://www.winehq.org/ - Copyright 2016-2026 the vkd3d project authors.

`third_party/build_vkd3d.sh` builds a part of vkd3d-shader from its unmodified sources, and the port links it statically.
`third_party/vkd3d_port/` holds the configuration and the stand-ins for the parts left out.
Whoever passes on a built program has to follow the LGPL for this library. Built programs also contain translated game code and
must not be passed on at all.

## Tools

- llvm-mingw (Apache-2.0 with LLVM exception, and others): compiler for the PC version
- devkitPro: devkitA64, libnx, Mesa and the Switch tools, each with its own licence
- Python packages capstone, unicorn, numpy and Pillow, each with its own licence

## Studied, not copied

ddg-recomp (GPL-3.0), spore-decomp (GPL-2.0), nfsu2-sw (no licence) and Spore ModAPI: see "References" in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Spore

Spore is a trademark of Electronic Arts. This project is not affiliated with or endorsed by Electronic Arts. It contains no game
files; everything made from the game stays on the computer of the owner of that copy.
