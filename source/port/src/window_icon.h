// window_icon.cpp: the window's icon out of the player's own disc.
#pragma once
#include <string>

// What differs from game to game: where the picture lies on the disc. (The .ico's name is the start program's: DREAM_S1_ICON_FILE.)
struct IconPicture {
    const char* file;      // on the disc, in capitals: a .SPR file
    const char* figure;    // its sheet with the figure: 512 x 512, 1555, twiddled
    const char* ground;    // its sheet with the sky behind it: 1024 x 512, 1555, line by line
    float x, y, radius;    // the circle in the figure's sheet
};
inline constexpr IconPicture kShenmueIcon{"TITLE/TITLE3.SPR", "houou", "tit_bg", 250.5f, 256.5f, 180.0f};

// Once, when the game runs: finds the window by itself, in a thread of its own.
void window_icon_start(const std::string& disc_path, const IconPicture& picture);
