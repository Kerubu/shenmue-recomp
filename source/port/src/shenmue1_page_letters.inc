// Where the letters of the Options page (European disc, English page) stand on the sheets of the page's file, and where they go, for options_button(): sheet; columns and rows of the letter's cell, from its
// upper left corner to the lower right one (the sheets are stored upside down, so the rows count downwards); its place from the middle of the button, and its size there. Worked out by
// a script of mine on 29 December 2026. These are places on the sheets, no part of the pictures. The letters of "Recomp" come from words of slightly different sizes and are drawn at the size of
// the page's word "Settings".
constexpr float kRowApart = 13.0f;  // the word "Settings" stands this far below the button's middle
constexpr std::array<PageLetter, 6> kWordLetters{{  // Recomp
    {0x33, 43.0f, 62.0f, 64.0f, 34.0f, -55.40f, -30.07f, 22.89f, 30.52f},  // R
    {0x13, 25.5f, 27.0f, 39.0f, 3.0f, -32.51f, -24.00f, 13.50f, 24.00f},  // e
    {0x36, 41.5f, 56.0f, 54.5f, 33.0f, -19.01f, -23.72f, 13.52f, 23.92f},  // c
    {0x33, 61.0f, 25.0f, 74.5f, 3.0f, -5.49f, -23.53f, 14.72f, 23.98f},  // o
    {0x33, 88.5f, 25.0f, 112.5f, 3.0f, 9.23f, -23.53f, 26.16f, 23.98f},  // m
    {0x2a, 85.0f, 31.0f, 108.0f, 0.0f, 35.39f, -23.27f, 20.01f, 26.97f},  // p
}};
// The same word as one picture of 128 x 64, for word_picture(): the letters' boxes on the sheets, how much they are enlarged, where they go. Worked out by a script of mine on 30 December 2026.
constexpr std::array<WordPiece, 6> kWordPieces{{
    {0x33, 46, 64, 4, 27, 1.067f, 12.9f, 0.513f},  // R
    {0x33, 88, 112, 39, 57, 1.067f, 72.3f, 5.357f},  // m
    {0x13, 25, 39, 6, 25, 1.0f, 32.0f, 6.0f},  // e
    {0x36, 42, 54, 9, 28, 1.0f, 46.0f, 6.0f},  // c
    {0x03, 48, 63, 6, 26, 1.0f, 58.0f, 5.5f},  // o
    {0x02, 33, 50, 6, 28, 1.067f, 97.0f, 6.168f},  // p
}};
constexpr float kWordHalf = 8.4f, kWordTop = -29.0f;  // the outline's lightness of 15; the picture's upper edge from the button's middle
constexpr unsigned kWordLight = 10966;  // the sum of the letters' light on the sheets, when they are the ones known here
// The bar's sentence, "Change the settings / of the PC version.", for bar_picture(): letters and syllables out of the page's own sentences (sheet; first column and the one behind the last; the line the letters stand on), where they go
// in a picture of 256 x 64 (column, line, rows below the line), counted from above. Then the dark edge of the page's sentences: for a point of a letter with the lightness 1 to 14 of 15 how dark, 0 to 15, the points around it are at least,
// 3 to the left and above to 4 to the right and below (a row is one number, its left point the lowest digit), read off the sheets by a script of mine. Worked out by a script of mine on 30 December 2026.
constexpr std::array<BarPiece, 19> kBarPieces{{
    {0x20, 193, 211, 23, 167, 50, 1},  // si
    {0x20, 214, 242, 23, 49, 28, 5},  // ng
    {0x20, 339, 366, 23, 188, 50, 1},  // on
    {0x20, 391, 395, 23, 218, 50, 1},  // .
    {0x22, 56, 70, 23, 83, 50, 1},  // P
    {0x22, 208, 221, 23, 2, 50, 1},  // o
    {0x22, 342, 355, 23, 34, 28, 1},  // a
    {0x24, 180, 189, 28, 16, 50, 1},  // f
    {0x25, 102, 121, 28, 176, 28, 1},  // tt
    {0x25, 220, 236, 28, 2, 28, 1},  // C
    {0x25, 220, 236, 28, 99, 50, 1},  // C
    {0x25, 297, 322, 28, 149, 28, 1},  // se
    {0x25, 390, 402, 28, 20, 28, 1},  // h
    {0x25, 392, 437, 53, 198, 28, 5},  // ings
    {0x3c, 126, 162, 23, 36, 50, 1},  // the
    {0x3c, 126, 162, 23, 102, 28, 1},  // the
    {0x3c, 150, 162, 23, 79, 28, 1},  // e
    {0x3d, 154, 178, 52, 141, 50, 1},  // er
    {0x3d, 180, 194, 52, 126, 50, 1},  // v
}};
constexpr unsigned kBarLight = 4183;  // so many light points it has, when the sheets are the ones known here
// The start menu's sentence for "Load", "Select to load and start / a saved game file." (30 December 2026, the player's wish), out of the words of the game's own sentence there, as above but in a picture of 512 x 64.
constexpr std::array<BarPiece, 7> kLoadPieces{{
    {0x1a, 53, 354, 28, 105, 28, 1},  // Select to load and start
    {0x1a, 365, 380, 28, 105, 50, 1},  // a
    {0x1a, 390, 405, 28, 215, 50, 5},  // g
    {0x1a, 406, 457, 28, 231, 50, 1},  // ame
    {0x1a, 53, 94, 50, 292, 50, 1},  // file
    {0x1a, 105, 179, 50, 130, 50, 1},  // saved
    {0x1a, 439, 444, 50, 334, 50, 1},  // .
}};
constexpr unsigned kLoadLight = 4746;
constexpr std::uint32_t kBarEdge[14][8] = {
    {0x00000000u, 0x00000000u, 0x00089600u, 0x00AFF900u, 0x00EFF700u, 0x009EA100u, 0x00010000u, 0x00000000u},  // 1
    {0x00000000u, 0x00000000u, 0x002AB800u, 0x01DFF900u, 0x01EFF900u, 0x01DFD100u, 0x00121000u, 0x00000000u},  // 2
    {0x00000000u, 0x00000000u, 0x003BB900u, 0x02EFFA00u, 0x02EFFA00u, 0x02EFE300u, 0x00222000u, 0x00000000u},  // 3
    {0x00000000u, 0x00000000u, 0x005CDB00u, 0x04FFFC00u, 0x04FFFC00u, 0x04EFF500u, 0x00455000u, 0x00000000u},  // 4
    {0x00000000u, 0x00000000u, 0x005DEC00u, 0x05FFFC00u, 0x05FFFC00u, 0x05FFF500u, 0x00676000u, 0x00000000u},  // 5
    {0x00000000u, 0x00000000u, 0x007DDD00u, 0x06FFFD00u, 0x06FFFD00u, 0x06FFF700u, 0x00777000u, 0x00000000u},  // 6
    {0x00000000u, 0x00011100u, 0x007EFE00u, 0x07FFFE00u, 0x07FFFE10u, 0x07FFF900u, 0x00778000u, 0x00000000u},  // 7
    {0x00000000u, 0x00022200u, 0x00AFFE20u, 0x09FFFE20u, 0x09FFFE10u, 0x09FFF900u, 0x00999000u, 0x00000000u},  // 8
    {0x00000000u, 0x00044300u, 0x00AFFF30u, 0x0AFFFF30u, 0x0AFFFF30u, 0x0AFFFA00u, 0x01AAA000u, 0x00000000u},  // 9
    {0x00000000u, 0x00055400u, 0x01BFFF40u, 0x0BFFFF40u, 0x0BFFFF40u, 0x0CFFFC00u, 0x01BCC100u, 0x00000000u},  // 10
    {0x00000000u, 0x00167600u, 0x02CFFF60u, 0x0DFFFF50u, 0x0DFFFF50u, 0x0CFFFD10u, 0x01CDD200u, 0x00000000u},  // 11
    {0x00000000u, 0x00277700u, 0x03DFFF60u, 0x0DFFFF60u, 0x0DFFFF60u, 0x0DFFFE10u, 0x03DDD400u, 0x00000000u},  // 12
    {0x00000000u, 0x00499910u, 0x06FFFF90u, 0x2FFFFFA0u, 0x1EFFFF90u, 0x1FFFFF30u, 0x05FFF600u, 0x00223000u},  // 13
    {0x00000000u, 0x008DDD60u, 0x0BFFFFD0u, 0x5FFFFFD0u, 0x5FFFFFD0u, 0x5FFFFFB0u, 0x1DFFFD20u, 0x03677200u},  // 14
};
