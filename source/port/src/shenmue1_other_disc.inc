// A file of another disc, chosen on the Load page or as the Resume File (30 December 2026, the player's wish): its disc goes in and the file loads, without the game's box, the title page or a second choice.
//
// The game itself can only do it by a start of the console: at its box 17 (the file belongs to another disc) the lid opens, it hands the console over and begins from the other disc. That is left as
// it is. What is new: the picture from before stays on the screen, the sound is off, nothing waits for real time, and the same presses the player made are made again behind it: Start, Load or Continue,
// the same file, Yes. The first thing seen is the game's own loading picture. No image of that disc: nothing of this happens, and the game's box says which disc is missing, as before.
// The card is only read. Longer than kLongest vblanks: everything is let go, and the player is where the game is then (the title page or the start menu).
struct Reload {
    int step = 0;            // 0 none, 1 the lid, 2 to the start menu, 3 to the page, 4 the file, 5 it loads
    int want = 0, file = 0;  // file: its place on the Load page, below 0 the Resume File
    unsigned t = 0, all = 0, asked = 0;
};
Reload g_reload;
constexpr std::uint32_t kListAt = 0x8C218FFAu, kYesNo = 0x8C218FFCu, kList = 0x8C219010u, kBox = 0x8C227784u, kDiscIn = 0x8C0200E4u;
constexpr std::uint16_t kPadA = 0x04, kPadStart = 0x08, kPadLeft = 0x40, kPadRight = 0x80;
constexpr unsigned kLongest = 4000;

// The sound: off at once for the change. The sound hardware keeps step with the game meanwhile (`whole_sound`): at the pace of a card's wait it got a small part of its time, the orders of the game's
// own start (songs, volumes, stops) were lost or late, and the music of the new place could come far too loud. The start menu's song begins and ends behind the picture; the sound is back, over
// kSoundIn vblanks, kQuiet after the menu has gone.
constexpr unsigned kQuiet = 90, kSoundIn = 45;
unsigned g_quiet = 0;  // vblanks since the end of the change; 0: not in it
void share_of_sound(float part) {
    auto& hc = dream::host::host_controls();
    if (hc.set_volume) hc.set_volume(part * static_cast<float>(std::clamp(dreamcomp::settings().get_int("volume", 100), 0, 100)) / 100.0f);
}
void loud(bool on) {
    static const bool old = std::getenv("DREAM_TEST_OLD_SOUND") != nullptr;  // testing: as it was, for a comparison
    share_of_sound(0.0f);
    g_quiet = on ? 1 : 0;
    dream::host::fast_wait().whole_sound = !on && !old;
}
void sound_returns() {  // once a vblank
    if (!g_quiet) return;
    const unsigned n = g_quiet++;
    if (n < kQuiet) return;
    share_of_sound(std::min(1.0f, static_cast<float>(n - kQuiet + 1) / static_cast<float>(kSoundIn)));
    if (n - kQuiet + 1 >= kSoundIn) g_quiet = 0;
}
void end_goes_home();
void reload_ends(const char* how) {
    std::fprintf(dlog(), "disc change: vblank %llu: the file of disc %d: %s (%u vblanks)\n", g_vblank, g_reload.want, how, g_reload.all);
    g_reload = {};
    loud(true);
    if (dream::host::fast_wait().set) dream::host::fast_wait().set(false);
    end_goes_home();
}
// The page at the end of a disc, drawn once in every picture of the game (disc_page): its number, and the place of the file that was saved on the pages before it.
std::uint32_t g_page = 0, g_page_slot = 0;
unsigned long long g_page_at = 0;
bool g_page_hides = false;  // the next disc is at hand: the page is kept from the screen once the box before it is closed
bool open_page() { return g_page == 25u && g_page_at && g_vblank <= g_page_at + 8; }
// "Please open the lid and put in disc n": the page is not shown. The next disc goes in, and the file just saved, its start file, loads as if it had been chosen on the Load page.
bool next_disc_begins(dream::System& sys) {
    dream::Memory& m = sys.memory;
    static bool looked = false;
    static fs::path image;
    if (!open_page()) return g_page_hides = looked = false;
    const int in = static_cast<int>(m.read32(kDiscIn)), want = in + 1;
    if (!looked) {
        looked = true;
        std::string where, cur_is;
        image = in < 1 || in > 2 || g_page_slot < 1u || g_page_slot > 3u ? fs::path() : image_of(want, where, cur_is);  // the game counts its files from 1 here
        g_page_hides = !image.empty();
    }
    if (!g_page_hides || m.read32(kBox) != 0) return false;  // the box "saved" is closed first
    g_page_hides = false;
    std::string err;
    if (!dream::host::host_controls().change_disc(image.string(), 50, 50, err)) return false;  // the page is shown, as in the game
    g_reload = {1, want, static_cast<int>(g_page_slot) - 1};
    loud(false);
    std::fprintf(dlog(), "disc change: vblank %llu: the end of disc %d, saved at place %d; inserting %s\n", g_vblank, in, g_reload.file, image.string().c_str());
    return true;
}
// The end of a disc without its pages (30 December 2026, the player's choice: "No page and no save"). The game can only go on from the next disc with a file it has saved, so it saves one, with the
// presses a player would make, unseen and silent like the change: page 24 "DISC n is complete", 9 the three files, 12 the question (box 20, No is chosen first), 10 it saves, 14 and boxes 6 and 7, 25
// the OPEN page, where next_disc_begins() takes over. For that time the card is another one, start-of-disc-n.bin beside the player's; it stays there as a safety copy. The player's own card is kept as
// it is. Once the game has loaded that file and its card library has been at rest, the run goes on with this other card in memory: the game holds its files in its own memory too and would write all of
// them at the next save. Of every save only the file the player saves goes onto the player's card (card_merge.h). Anything that does not go as it should: the game's own page is shown.
struct End {
    int step = 0;  // 0 none, 1 under way, 2 the next disc goes in, 3 the own card comes back
    std::uint32_t page = 0;
    unsigned t = 0, all = 0, rest = 0;
};
End g_end;
std::uint32_t g_window_kind = 0;  // of the last save window: 3 the Resume File
bool g_end_no = false;    // this end of a disc is left to the game's own pages
bool g_end_soon = false;  // page 24 is being drawn for the first time: its first picture is kept back too, until end_on() has decided
constexpr unsigned kEndLongest = 6000, kAtRest = 90;
unsigned long long g_end_early = 0;  // the vblank at which the save window of a disc's end (kind 4) opened: 9 before page 24, whose button is drawn one picture before the page itself
constexpr unsigned kEarly = 120;     // so long at most the picture is kept back for it
bool end_hides() { return g_end.step == 1 || g_end.step == 2 || g_end_soon || (g_end_early && !g_end_no && g_vblank < g_end_early + kEarly); }
void end_goes_home() {
    if (g_end.step == 2) g_end = {3};
}
void end_fails(const char* why) {
    std::fprintf(dlog(), "disc change: vblank %llu: the end of the disc by itself: %s; the game's own pages are shown\n", g_vblank, why);
    auto& hc = dream::host::host_controls();
    if ((g_page == 10u || g_page == 14u || g_page == 25u) && hc.card_stay) hc.card_stay();  // it may have saved already
    else if (hc.card_home) hc.card_home();
    g_end = {}, g_end_no = true;
    loud(true);
    if (dream::host::fast_wait().set) dream::host::fast_wait().set(false);
}
void end_home(dream::Memory& m) {  // step 3
    auto& hc = dream::host::host_controls();
    const bool rests = m.read32(0x8C2355BCu) == 0 && m.read32(kBox) == 0;
    g_end.rest = rests ? g_end.rest + 1 : 0;
    if (g_end.rest < kAtRest) return;
    hc.card_stay();
    std::fprintf(dlog(), "disc change: vblank %llu: saves go onto the player's own card again, each file by itself\n", g_vblank);
    g_end = {};
}
// Once a vblank. True: this vblank belongs to it.
bool end_on(dream::System& sys) {
    dream::Memory& m = sys.memory;
    g_end_soon = false;
    static std::uint32_t was = 0;
    const std::uint32_t kind = m.read32(0x8C2223D0u);  // of the save window
    if (kind == 4u && was != 4u && !g_end.step) g_end_early = g_vblank;
    if (kind != 4u) g_end_early = 0;
    if (kind) g_window_kind = kind;
    was = kind;
    if (g_end.step == 3) return end_home(m), false;
    const bool shown = g_page_at && g_vblank <= g_page_at + 8;
    if (!shown && !g_end.step) g_end_no = false;
    auto& hc = dream::host::host_controls();
    if (g_end.step == 0) {
        static const bool off = std::getenv("DREAM_S1_END_PAGES") != nullptr;  // testing: the pages as before
        if (g_end_no || !shown || g_page != 24u) return false;
        if (off || !hc.card_aside || !hc.card_home || !hc.card_stay) return g_end_no = true, false;
        const int in = static_cast<int>(m.read32(kDiscIn));
        std::string where, cur_is;
        if (in < 1 || in > 2 || image_of(in + 1, where, cur_is).empty()) return g_end_no = true, false;
        if (!hc.card_aside("start-of-disc-" + std::to_string(in + 1) + ".bin")) return g_end_no = true, false;
        std::fprintf(dlog(), "disc change: vblank %llu: the end of disc %d: its pages and its save go by unseen, on a card of their own\n", g_vblank, in);
        g_end = {1};
        loud(false);
    }
    if (g_end.step != 1) return false;
    if (++g_end.all > kEndLongest) return end_fails("it took too long"), false;
    if (dream::host::fast_wait().set) dream::host::fast_wait().set(true);
    if (g_page != g_end.page) g_end.page = g_page, g_end.t = 0;
    const unsigned t = ++g_end.t;
    const std::uint32_t box = m.read32(kBox), state = m.read32(kBox + 8u);
    const auto press = [](std::uint16_t b) { dreamcomp::hold_buttons(b, 4); };
    if (box == 20u && state == 2u) {
        if (++g_end.rest % 60 == 12) press(kPadLeft);
        if (g_end.rest % 60 == 32) press(kPadA);
    } else {
        g_end.rest = 0;
        if (box == 0 && (g_page == 24u || g_page == 9u) && t % 60 == 30) press(kPadA);
    }
    if (next_disc_begins(sys)) g_end.step = 2;
    return true;
}
bool reload_begins(dream::System& sys) {
    dream::Memory& m = sys.memory;
    if (next_disc_begins(sys)) return true;
    static bool looked = false;
    if (m.read32(kBox) != 17u) return looked = false;
    if (looked || !m.read32(kList) || g_vblank - g_menu_flat > 8) return false;
    looked = true;  // once for each box
    const int want = static_cast<int>(m.read32(kBox + 4u));
    if (want < 1 || want > 3 || want == static_cast<int>(m.read32(kDiscIn))) return false;
    std::string where, cur_is, err;
    const fs::path image = image_of(want, where, cur_is);
    if (image.empty() || !dream::host::host_controls().change_disc(image.string(), 50, 50, err)) return false;
    g_reload = {1, want, static_cast<std::int16_t>(m.read16(kListAt))};
    loud(false);
    std::fprintf(dlog(), "disc change: vblank %llu: a file of disc %d was chosen (%s, place %d); inserting %s\n", g_vblank, want, g_reload.file < 0 ? "the Resume File" : "Load", g_reload.file, image.string().c_str());
    return true;
}
void reload_on(dream::System& sys) {
    dream::Memory& m = sys.memory;
    Reload& r = g_reload;
    ++r.t;
    if (++r.all > kLongest) return reload_ends("given up, the game goes on where it is");
    if (dream::host::fast_wait().set) dream::host::fast_wait().set(true);
    const auto next = [&](int step) { r.step = step, r.t = 0; };
    const auto press = [](std::uint16_t b) { dreamcomp::hold_buttons(b, 4); };
    if (r.step > 1 && m.read32(kBox) == 17u && m.read32(kBox + 8u) == 2u) return reload_ends("the game asks for another disc again");
    switch (r.step) {
        case 1:
            if (m.read32(kBox) == 0 && m.read32(kDiscIn) == static_cast<std::uint32_t>(r.want)) g_menu_flat = 0, next(2);
            break;
        case 2:
            if (g_menu_flat) next(3);
            else if (r.t % 40 == 0) press(kPadStart);
            break;
        case 3:
            if (r.t == 30) press(r.file < 0 ? kPadRight : kPadLeft);
            if (r.t == 60) press(kPadA);
            if (r.t > 60 && m.read32(kList) && m.read32(kYesNo) == 1u) next(4);
            break;
        case 4: {
            const unsigned yes = r.file < 0 ? 20u : 64u;
            if (r.file >= 0 && r.t == 20) m.write16(kListAt, static_cast<std::uint16_t>(r.file));
            if (r.file >= 0 && r.t == 24) press(kPadA);
            if (r.t == yes) m.write16(kYesNo, 0);
            if (r.t == yes + 4) press(kPadA);
            if (r.t == yes + 60) next(5);
            break;
        }
        default:
            if (g_vblank - g_menu_flat > 20) reload_ends("loaded");
    }
}
// The image of the disc a saved moment was made with ("... GD-ROMn/4"), for the engine (host_ext.h).
std::string for_state(const std::string& id) {
    const auto at = id.find("GD-ROM");
    const int want = at != std::string::npos && at + 6 < id.size() ? id[at + 6] - '0' : 0;
    std::string where, cur_is;
    return want < 1 || want > 3 ? std::string() : image_of(want, where, cur_is).string();
}
