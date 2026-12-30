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

1. Download this repository into a folder with a short, plain path, for example `C:\Shenmue`.
2. Put your dump into the folder `my discs`: the `.gdi` file with all its track files, every disc in
   a folder of its own.
3. Double-click **`1 Check my disc.cmd`**. It says which disc it is and whether the dump is whole. It
   changes nothing in your dump. With an American or Japanese disc it stops here and says so.
4. Double-click **`2 Build the game.cmd`**. It reads the game's programs out of your dump, translates
   them and builds. A fast PC needs a few minutes, an old laptop up to half an hour.
5. Start **`Shenmue.exe`**.
   The first start makes `Shenmue.ico` beside it, the window's icon, out of your own disc.
   Put a picture of your own there under that name if you like: it is never written over.

The two `.cmd` files and everything in `tools` are plain text. The two steps download nothing, install
nothing, send nothing and need no administrator rights. The game itself has no way to go online:
**Shenmue Passport and its online part are not in this version.**

## Updates

At every start `Shenmue.exe` asks GitHub for this project's list of releases
(`tools/update.ps1`; nothing about you or your PC is sent, but like every web page GitHub sees your
internet address). When there is a newer one, it says "A new update is available, I will now update
myself.", loads that release's source, builds it from your own disc and tries it. That takes a few
minutes. Only then does it take the place of your version, which is kept in the folder `version before`.

- Your discs, memory card, settings, soundtrack and recordings are not touched.
- If anything goes wrong, or without internet, your version stays and starts as always.
- Files in `source` and `tools` that you changed yourself go to `version before` too.
- To switch it off: `auto_update = off` in `game\data\settings.ini`.

## Discs 2 and 3

Put them into `my discs` too and double-click `1 Check my disc.cmd` again. The game then changes discs by itself. At the end of a
disc it makes a save of its own for that, `game\data\start-of-disc-2.bin`; your memory card changes only
when you save. Disc 3 has not been tested.

## If the build stops

`build-report.txt` says why; your user name and the path are taken out of it.
