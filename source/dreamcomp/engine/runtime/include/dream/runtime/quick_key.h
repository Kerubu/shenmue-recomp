#pragma once
// Two switches the host sets for a port that works out pictures between two of the game's own (half steps): none now. In a header of their own, so that the generated code
// does not have to be compiled anew for them (dreamcomp, 2026-12-29).
namespace dream::host {
struct QuickKeys {
    bool quick = false;               // the game runs faster than its clock while a key is held (the speed key), or the picture still catches up after it
    bool extra_pictures_off = false;  // the player has switched them off with a key
};
inline QuickKeys& quick_keys() {
    static QuickKeys k;
    return k;
}
}  // namespace dream::host
