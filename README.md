# Shenmue Recompiled

**PRE-RELEASE PLAY TEST**

This is a temporary README; a fuller one comes with a later release.

An unofficial fan project: a native Windows port of **Shenmue** for the Dreamcast. Your own PC translates
the programs on **your own disc** into a Windows program, with widescreen, 60 pictures a second and higher
resolutions. No game files are in this repository or in the download.

🟡 PAL · 🔴 NTSC-U · 🔴 NTSC-J

🟢 Playable to the end · 🟡 Playable to a certain point · 🔴 Unplayable

What it offers and what is still open: [RELEASE-NOTES.md](RELEASE-NOTES.md).

> Some people can have seizures from flashing lights or patterns in video games. If you feel unwell
> while playing, stop and talk to a doctor before you play again.

## What you need

- 64-bit Windows 10 or 11, a graphics card with Vulkan, 8 GB of memory and about 4 GB of free space.
- Your own **European (PAL)** Shenmue discs (MK-5105950, V1.001), dumped as `.gdi` with all track files:
  [how to dump them](docs/DUMPING.md). Disc 1 is enough to begin with.
- Visual Studio Community 2026 (free) with "Desktop development with C++" and, under "Optional", "C++ Clang
  tools for Windows".

## Starting

1. Download `Shenmue-Recompiled-v0.1.0-windows-x64.zip` from this page's **Releases** and unpack it into a
   short, plain folder such as `C:\Shenmue`.
2. Start **`Shenmue.exe`**, choose your dumps and press Start. It builds the game from them once: a few
   minutes on a fast PC, up to half an hour on an old laptop.
3. From then on `Shenmue.exe` starts the game at once.

Windows may say that it does not know the publisher: the program is not signed. It holds none of the game's
code. More about each step: [docs/BUILDING.md](docs/BUILDING.md).

## While you play

- A controller works at once. The left stick walks and the right stick looks around; "Control layout" in
  "Recomp Settings" has the original layout too.
- On a keyboard: Enter is A, Backspace is B, Space is Start.
- Options, then "Recomp Settings": widescreen, 60 pictures a second, resolution and more.
- Tab opens the program's own menu. Alt+Enter switches full screen. F12 keeps a picture.
- The game begins with an empty memory card, `game\data\card.bin`. To keep a save, copy that file while the
  game is closed.
- If you own the soundtrack, it can play in place of the console's music. Put FLAC copies of the two albums
  into a folder `soundtrack` beside this file, named exactly like this, because `music-map.ini` (which song
  plays where) looks for these names:
  - `soundtrack\TYCY-10034~5\disc1\Track 01.flac` and so on, and `disc2`: the Original Sound Track (2 discs)
  - `soundtrack\POCX-1116\Track 01.flac` and so on: the Orchestra Version

## Updates

It updates itself. `Shenmue.exe` asks GitHub at every start whether there is a newer
release. If so, it says so, loads that release's source and builds it from your own disc. Saves and settings
stay. To switch it off: `auto_update = off` in `game\data\settings.ini`. The game itself never goes online.

## Reporting a problem

Open an issue here on GitHub: what happened, where in the game, and a screenshot. **Never post game files,
the built program, save states or generated code**, so nothing out of `build` or `game` but that
screenshot.

## Credits and licence

GNU General Public License, version 2: [LICENSE](LICENSE). The engine is based on
[dream-recomp](https://github.com/phobos665/dream-recomp) by phobos665, with parts of
[Flycast](https://github.com/flyinghead/flycast); the port layer is dreamcomp by Daniel Gomes Vieira. Who made
which part, and the licences of all libraries: [licences](licences).

Shenmue belongs to SEGA. This project is not affiliated with, supported or approved by SEGA.
