# Shenmue Recompiled v0.1.0

**PRE-RELEASE PLAY TEST**

An unofficial fan project, for Windows.

## What it offers compared to the original

- **60 pictures a second.** Rules, timers and button presses still tick as on the Dreamcast, so nothing
  runs faster. It can be switched off.
- **Widescreen**, with the clock and the buttons at the edges of the screen or where the original has
  them. Cutscenes in widescreen or 4:3.
- **Higher resolutions**, and "Match the window".
- **No disc swapping from disc 1 to disc 2.** The bus ride goes straight on to the harbor, and a save
  from disc 1 or 2 loads whichever of the two is in use. Both dumps have to be there.
- **"Recomp Settings"**, a page of its own on the game's Options page.
- **The whole way of the analogue stick** in Hang On and Space Harrier.
- **The left stick walks and the right stick looks around**, or the original layout.
- **Your own soundtrack files** in place of the console's music, if you own the two albums. The README
  says how to name them. No music is included.
- **One `Shenmue.exe`.** At the first start it asks for your dumps and builds the game; after that it starts
  the game.
- **Updates itself.** When there is a newer release, the game says so at the start, loads its source
  and builds it from your own disc. Saves and settings stay, and the version before is kept.

## Version compatibility

| Version | State |
|---|---|
| PAL (Europe) | 🟡 |
| NTSC-U (America) | 🔴 |
| NTSC-J (Japan) | 🔴 |

🟢 Playable to the end · 🟡 Playable to a certain point · 🔴 Unplayable

PAL was played on disc 1 in parts, through the bus ride at its end, and at the start of disc 2. The rest
of disc 2 and all of disc 3 are untested.

## Issues and unfinished parts

- Windows only for now.
- **Visual Studio Community** (free) has to be on the PC, because the game is built there.
- Windows may warn about an unknown publisher: `Shenmue.exe` is not signed.
- **Discs:** changing from disc 2 to disc 3 is untested.
- **60 pictures a second:** some moments still fall back to 30. The fight in the dojo in the opening can
  drop below 60. The notebook still moves at 30.
- **Controls:** the page in "Recomp Settings" says "Under construction!". Key bindings come later.
- **70 Person Free Battle:** once a finished game unlocks it, its button takes the place of "Recomp
  Settings". The settings can then only be changed in `game\data\settings.ini`.
- **Ryo's eyes:** a tiny dark gap can show at their inner corners.
- **Updates:** tested only against a stand-in on one PC, not yet against the real release page.
- **Safety check** (holds back extra pictures that change quickly between bright and dark):
  experimental, and off unless you switch it on.

## How to report a problem

Open an issue on this GitHub page: what happened, where in the game, and a screenshot. Never post game
files, the built exe, save states or generated code.

No game files are included. You need your own European (PAL) discs, and your PC builds the game from
them. The README says how.
