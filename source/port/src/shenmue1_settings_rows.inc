// The rows of "Recomp Settings" (29 December 2026). Only lines that a player chooses by taste; the debug lines and the fixed volume of the soundtrack stay out. The standard is what the version came with.
// Is there a stick that stands for the D-pad in the file of the buttons (--bindings, the "remastered" layout)? Without one there is only the original layout, and nothing to choose.
bool stick_can_walk() {
    const auto& hc = dream::host::host_controls();
    std::ifstream in(hc.bindings_path ? hc.bindings_path() : std::string());
    for (std::string line; std::getline(in, line);)
        if (!line.rfind("dpad_", 0) && line.find("axis:left") != std::string::npos && line.find("trigger") == std::string::npos) return true;
    return false;
}
std::vector<dreamcomp::SettingTab> settings_tabs() {
    using Row = dreamcomp::SettingRow;
    using Words = std::vector<std::pair<std::string, std::string>>;
    const auto row = [](Row::Kind kind, const char* key, const char* name, const char* help, Words choices, const char* without, const char* standard) {
        Row r;
        r.kind = kind, r.key = key, r.name = name, r.help = help, r.choices = std::move(choices), r.without = without, r.standard = standard;
        return r;
    };
    std::vector<Row> video;
    video.push_back(row(Row::Kind::tick, "aspect", "Widescreen", "Shows more of the world at both sides, for a 16:9 screen. Off: the original 4:3 picture.", {{"original", "Off"}, {"16:9", "On"}}, "original", "16:9"));
    video.back().same = {{"4:3", "original"}, {"expanded", "16:9"}};
    video.push_back(row(Row::Kind::list, "hud_layout", "HUD in widescreen", "Where the clock, the buttons and the choices stand on a wide picture.", {{"fit", "Fit to Screen"}, {"4:3", "4:3"}}, "fit", "fit"));
    video.back().same = {{"edges", "fit"}, {"center", "4:3"}};
    video.back().choice_help = {"The clock, the buttons and the choices stand at the edges of the wide picture.", "The clock, the buttons and the choices stand where the original 4:3 picture has them."};
    video.push_back(row(Row::Kind::list, "cutscenes", "Story scenes in widescreen", "How story scenes are shown on a wide picture.", {{"wide", "Widescreen"}, {"4:3", "4:3"}}, "wide", "wide"));
    video.back().choice_help = {"Story scenes show more at both sides, like the rest of the game.", "Story scenes keep the original 4:3 picture, with black at both sides."};
    video.push_back(row(Row::Kind::tick, "half_step", "60 frames per second", "The game works out a picture between two of its own, so movement is smoother. Off: 30, as on the Dreamcast.", {{"off", "Off"}, {"on", "On"}}, "off", "on"));
    video.back().next_start = true;
    video.push_back(row(Row::Kind::tick, "half_step_check", "Safety check (experimental)", "Holds back extra pictures that change quickly between bright and dark. Causes more drops to 30.", {{"off", "Off"}, {"strict", "On"}}, "off", "off"));
    video.back().same = {{"limit", "strict"}};
    Words scales{{"window", "Match the window"}, {"1", "Original (640 x 480)"}};
    for (int i = 2; i <= 8; ++i) scales.push_back({std::to_string(i), std::to_string(i) + "x (" + std::to_string(640 * i) + " x " + std::to_string(480 * i) + ")"});
    video.push_back(row(Row::Kind::list, "scale", "Resolution", "Higher is sharper and needs a faster graphics card. In widescreen the picture is a third wider than the number says.", std::move(scales), "1", "1"));
    video.back().choice_help = {"The picture gets exactly as many points as the window shows, so it is never made larger or smaller for the screen. It follows the window's size."};
    video.push_back(row(Row::Kind::tick, "fullscreen", "Full screen", "Alt+Enter switches at any time, too.", {{"false", "Off"}, {"true", "On"}}, "false", "false"));
    video.back().same = {{"off", "false"}, {"no", "false"}, {"0", "false"}, {"on", "true"}, {"yes", "true"}, {"1", "true"}};
#ifdef _WIN32
    video.push_back(row(Row::Kind::list, "latency", "Latency", "How soon a finished picture reaches the screen.", {{"standard", "Standard"}, {"low", "Low"}}, "standard", "standard"));
    video.back().choice_help = {"Keeps a few pictures queued for the screen: the smoothest everywhere.", "Each picture reaches the screen a little sooner. Needs a PC that finishes every picture in time."};
    video.back().next_start = true;
#endif
    std::vector<Row> pad;
    const auto slider = [&row](const char* key, const char* name, const char* help, int to, int step, const char* standard) {
        Row r = row(Row::Kind::slider, key, name, help, {}, standard, standard);
        r.to = to, r.step = step, r.unit = "%";
        return r;
    };
    if (stick_can_walk()) {
        pad.push_back(row(Row::Kind::list, "pad_layout", "Control layout", "", {{"remastered", "Remastered"}, {"original", "Original"}}, "remastered", "remastered"));
        pad.back().choice_help = {"The left stick walks, like the D-pad. The right stick looks around.", "As on the Dreamcast: the D-pad walks, the left stick looks around."};
    }
    pad.push_back(slider("arcade_stick_deadzone", "Dead zone in the arcade games", "How far the stick may stand off its middle and still count as let go.", 50, 1, "8"));
    return {{"Video", std::move(video), ""}, {"Controls", std::move(pad), "Under construction!"}};  // the key bindings come here
}
