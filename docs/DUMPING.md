# How to dump your own discs

A PC's DVD drive can't read these discs. Both ways below read them in the Dreamcast itself and write
to an SD card, with an SD adapter for the console's serial port:

- **DreamShell** writes a `.gdi` file and its track files.
- **Dreamcast SD Rip**, with its option "GD-ROM <bin> all track", writes `disc.gdi`, `track01.bin`,
  `track02.raw`, `track03.bin` and so on.

Copy the files as they are, one folder for each disc. `1 Check my disc.cmd` reads every sector's own checksum
and says whether the dump is whole. If it isn't, clean the disc and dump it again.
