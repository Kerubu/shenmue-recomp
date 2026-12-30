# Building it, in detail

The short way is in the [README](../README.md).

## What you need

- A disc that you own: the **European** Shenmue, product number **MK-5105950**, version V1.001 of
  5 October 2000. Disc 1 is enough to begin with. **No other release works yet**; it is refused and
  nothing is built from it.
- 64-bit Windows 10 or 11, a graphics card with Vulkan and a current driver, 8 GB of memory, and
  about 3 GB of free space.
- Visual Studio Community 2026 (free for private use, from visualstudio.microsoft.com). In its
  installer tick "Desktop development with C++" and, under "Optional", "C++ Clang tools for
  Windows"; leave "C++ CMake tools for Windows" ticked.

## Building it

`Shenmue.exe` opens a window as long as the game is not built:

1. Choose the `.gdi` file of each disc. The discs can lie anywhere on your PC. The window reads every
   sector's own checksum and says whether the dump is whole. It changes nothing in your dump. An American or
   Japanese disc is refused, and nothing is built from it.
2. Press Start. It reads the game's programs out of your dump, translates them and builds
   (`tools\build.ps1`), into the folders `build` and `game` beside it. It downloads nothing, sends nothing
   and needs no administrator rights.
3. The game starts. The first start makes `Shenmue.ico`, the window's icon, out of your own disc. Put a
   picture of your own there under that name if you like: it is never written over.

The game itself has no way to go online: **Shenmue Passport and its online part are not in this version.**

`Shenmue.exe` is made from `tools\start.cpp` and everything else in `tools` is plain text. If you took the
source instead of the release's zip, there is no `Shenmue.exe` yet: this opens the same window.

    powershell -ExecutionPolicy Bypass -STA -File tools\setup.ps1

Without a window, for launchers and scripts (lines such as `progress 0.42 Building the game`, exit code 0 when the
game is ready):

    Shenmue.exe --prepare "--disc1=D:\dumps\disc 1\disc.gdi" "--disc2=..." "--disc3=..."

## Updates

At every start `Shenmue.exe` asks GitHub for this project's list of releases
(`tools/update.ps1`; nothing about you or your PC is sent, but like every web page GitHub sees your
internet address). When there is a newer one, it says "A new update is available, I will now update
myself.", loads that release's source, builds it from your own disc and tries it. That takes a few
minutes. Only then does it take the place of your version, which is kept in the folder `version before`.

- Your discs, memory card, settings, soundtrack and recordings are not touched.
- If anything goes wrong, or without internet, your version stays and starts as always.
- Files in `source` and `tools` that you changed yourself go to `version before` too.
- Started by RecompLauncher, it does not update itself: the launcher does that.
- To switch it off: `auto_update = off` in `game\data\settings.ini`.

## Discs 2 and 3

You can choose them at the first start, or later: delete `discs.ini` and start `Shenmue.exe` again. The game
changes discs by itself. At the end of a disc it makes a save of its own for that,
`game\data\start-of-disc-2.bin`; your memory card changes only when you save. Disc 3 has not been tested.

## If the build stops

`build-report.txt` says why; your user name and the path are taken out of it.
