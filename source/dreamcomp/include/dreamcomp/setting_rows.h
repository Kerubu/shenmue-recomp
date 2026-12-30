// The rows of a port's own settings page (frontend/recomp_menu.h draws them): what each is called, which line of settings.ini it writes and what it may hold.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace dreamcomp {

struct SettingRow {
    enum class Kind { tick, list, slider };
    Kind kind = Kind::tick;
    std::string key;                                           // the line in settings.ini
    std::string name;                                          // what the row says
    std::string help;                                          // the sentence below the rows while this one has the highlight
    std::vector<std::string> choice_help;                      // or one for each choice, in the order below
    std::vector<std::pair<std::string, std::string>> choices;  // value in the file, words on the screen; a tick box: off, then on
    std::vector<std::pair<std::string, std::string>> same;     // other words the file may hold, and the choice each one means
    int from = 0, to = 100, step = 1;                          // slider; `step`: how far left and right move it
    std::string unit;                                          // slider: behind the number
    std::string without;                                       // what holds while the file has no such line
    std::string standard;                                      // what "Reset to Defaults" puts in
    bool next_start = false;                                   // counts from the next start only; the row says so
};

struct SettingTab {
    std::string name;
    std::vector<SettingRow> rows;
    std::string note;  // a line of text below the rows; empty: none
};

}  // namespace dreamcomp
