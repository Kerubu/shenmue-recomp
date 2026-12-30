// Save states (dreamcomp, 2026-12-26): the whole console at one moment in one file, taken up again in another start of the program. A tool for
// finding faults, not a feature for players: a port offers it only with its debug keys on. A load alone never changes the memory card the program was
// started with (maple.h, MemoryCard::state_io): the game then saves into a file beside the state, or, if the port wants it so (to_own_card), a whole save it makes goes onto the
// card the program was started with after all, and the one that lay there is kept beside it (below).
//
// A state is taken and loaded at a clean point of the run loop (sh4/state_point.h). What it holds: every part's `state(StateIo&)`, each with its
// name and length in front. Nothing in it is an address of this program, so a later version can read it as long as kFormat is the same and
// no part has changed its length. Not in it: the disc (its number and version are, and have to match), of the settings memory more than what the game wrote itself, the console's
// ID, what the window has drawn, and the textures (made again from video memory).
//
// By number (dreamcomp, 2026-12-27): `ask_slot(n)` takes a state and puts it under the number n, 1 to 9; `ask_load(n)` goes on from the newest one under n while the
// game runs, and 0 goes back to where it was before that. No file is ever written over: numbers.txt in the folder says which state a number means, and older ones stay.
// Before each such load the place the game is at is kept, in memory and as before-1 to before-5 in the folder (the oldest makes room): a number pressed by mistake loses
// nothing. 0 is an exchange, pressed once more it leads to the other place again.
// The memory card belongs to a state: after a load the game saves into a file of its own beside the state, which is not written over either; back at the place before, it goes on with the same file as
// before if that still holds the same card. With to_own_card (dreamcomp, 2026-12-28) that is only so until the game has really saved: the player's own card, the file the run was started with, always holds the newest real save. A load leaves it alone. If it holds
// exactly the card of the place gone to, saving goes on in it; else the card is a file beside the state at first, so that a save that is cut off touches nothing, and once the game has
// written a whole save (kWhole vblanks without another block, as a closing window waits), the own card is kept beside itself with the date and time, and the running one takes its place.
// A recording of the presses notes each load (boot_main.cpp, "load"), and playing it back makes the same one at the same moment (`ask_replayed`).
#pragma once

#include <utility>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "dream/runtime/sh4/state_point.h"
#include "dream/runtime/state_io.h"

namespace dream::boot {

class SaveStates {
public:
    static constexpr std::uint32_t kFormat = 1;
    std::function<void(StateIo&)> machine;          // hands over every part
    std::function<bool(const std::string& id, bool now)> other_disc;  // can the disc of that name be put in (now: puts it in)? None: a state of another disc is refused
    std::function<std::string()> disc;              // product number, version and number of the disc in the drive
    std::function<std::uint64_t()> vblank;
    std::function<bool()> quiet;                    // may a state be taken or loaded now (no exception open, no call to a network, ...)
    std::function<void(const std::string&)> loaded;  // after loading: the card's own file, the window's memories
    std::function<void(bool)> taken;                 // after `ask()`: whether it was written
    std::string dir = "states";                     // where `ask()` puts them
    static constexpr std::uint64_t kMostTogether = 5ull << 30;  // `ask()` takes none while the folder holds more than this: nothing of the player's is deleted
    // For the states by number. All on the game's thread.
    std::function<std::string()> busy;                    // what stands in the way of leaving this place, as a line for the player (the memory card is being written); empty: nothing
    std::function<void(std::vector<std::string>)> say;    // lines for the player (boot/displays.h)
    std::function<void(int n, const std::string& name)> goes;  // the machine is about to become another one: the number pressed and the state's file name. Comes first, so that the sound goes down meanwhile
    std::function<void(bool there)> gone;                 // it has; false: the state could not be taken in, and the place before was taken up again
    std::function<std::uint64_t()> cycles;                // the console's clock: a recording's load is made at the same moment as in it
    bool recorded = false;                                // while such a load is made
    std::function<std::string()> card_file;               // the file the memory card is saved in now (empty: none)
    std::function<bool(const std::string& file, bool make)> card_in;  // make: the card is saved in this new file from now on; else: only if the file holds exactly this card
    std::function<std::uint64_t()> card_writes;           // how many blocks the game has written to the card so far
    std::function<const std::vector<std::uint8_t>&()> card_now;  // its contents
    std::function<int(const std::vector<std::uint8_t>&, const std::vector<std::uint8_t>&, const std::vector<std::uint8_t>&, std::vector<std::uint8_t>&, std::string&)> merge;  // HostControls::card_merge; empty: the whole card goes over
    std::function<bool()> to_own_card;                    // a whole save made after a load goes onto the card the run was started with
    static constexpr std::uint64_t kWhole = 60;           // a save is whole when so many vblanks have passed without another block
    static constexpr std::chrono::milliseconds kLoadsApart{2000};     // a load changes the whole picture: never more often than this
    static constexpr std::chrono::milliseconds kTellAfter{500};       // what stands in the way for longer than this is told

    // Take one at the next clean point (from any thread: a key).
    void ask() noexcept { asked_ = true; }
    bool active() const noexcept { return asked_ || numbered() || replay_.on || !at_.empty() || !load_.empty(); }
    // By number, on the game's thread. A new wish takes the place of one that still waits.
    void ask_slot(unsigned n) { slot_ = n, want_ = -1, wished(); }
    void ask_load(unsigned n) { want_ = static_cast<int>(n), slot_ = 0, wished(); }
    // A recording's own load: the number pressed there, the state's file name, and the console's clock at that moment. The run ends if it can't be made.
    void ask_replayed(int n, const std::string& name, std::uint64_t at) { replay_ = {true, n, name, at}; }

    // DREAM_SAVE_STATE_AT=V[,V...] with DREAM_STATE_DIR=DIR (testing): DIR/state-V.bin at the first clean point from vblank V on.
    // DREAM_LOAD_STATE=FILE: loaded at the first clean point from vblank DREAM_LOAD_STATE_WHEN (2) on.
    void from_environment() {
        if (const char* d = std::getenv("DREAM_STATE_DIR"); d && *d)
            dir = d;
        if (const char* p = std::getenv("DREAM_SAVE_STATE_AT"))
            while (*p) {
                char* e = nullptr;
                const unsigned long long v = std::strtoull(p, &e, 10);
                if (e == p)
                    break;
                at_.push_back(v);
                p = *e == ',' ? e + 1 : e;
            }
        if (const char* f = std::getenv("DREAM_LOAD_STATE"); f && *f)
            load_ = f;
        if (const char* w = std::getenv("DREAM_LOAD_STATE_WHEN"))
            when_ = std::strtoull(w, nullptr, 10);
    }

    // With every clean point, before a load and at the end of a run: has the game made a save since the last load that lies beside a state? Then it goes onto the player's own card. `quiet_for`: vblanks without another
    // block that make a save whole (a load waits by itself until the card is done, and so does a window that is closed: there the count of this place may be a little behind).
    // The run goes on on a card that is in no file, and `own` is the player's (HostControls::card_stay).
    void card_stays(const std::string& own) {
        if (own_.empty())
            own_ = own;
        aside_ = !own_.empty();
        seen_ = at_load_ = card_writes ? card_writes() : 0;
        if (card_now)
            before_ = card_now();
    }
    void card_settles(std::uint64_t quiet_for = kWhole) {
        if (!aside_ || !card_writes)
            return;
        const std::uint64_t n = card_writes(), v = vblank();
        if (n != seen_)
            seen_ = n, wrote_at_ = v;
        if (seen_ != at_load_ && v >= wrote_at_ + quiet_for)
            onto_own_card();
    }

    // At a clean point: the address to go on at.
    std::uint32_t point(std::uint32_t pc) {
        card_settles();
        if (!active())
            return pc;
        const bool now = quiet();
        if (numbered())
            by_number(now, pc);
        if (!now)
            return pc;
        if (replay_.on && cycles() >= replay_.at)
            as_recorded(pc);
        const std::uint64_t v = vblank();
        if (!load_.empty() && v >= when_) {
            const std::string file = load_;
            load_.clear();
            know_own_card();
            if (load(file, pc)) {
                loaded(file);
                card_after_load(file, {});
            } else
                std::exit(6);  // half of another state would be in place: nothing sensible can go on from here
            return pc;
        }
        if (asked_) {
            asked_ = false;
            const std::uint64_t there = together();
            const bool room = there < kMostTogether;
            if (!room)
                std::fprintf(stderr, "save state: the folder states holds %.1f GB: none is taken until some are moved away or deleted\n",
                             static_cast<double>(there) / 1073741824.0);
            const bool ok = room && save(pc, name(v));
            if (taken)
                taken(ok);
        }
        while (!at_.empty() && v >= at_.front()) {
            save(pc, dir + "/state-" + std::to_string(at_.front()) + ".bin");
            at_.erase(at_.begin());
        }
        return pc;
    }

private:
    static constexpr char kMagic[8] = {'D', 'R', 'E', 'A', 'M', 'S', 'T', '\n'};
    static std::string only_name(const std::string& file) { return std::filesystem::path(file).filename().string(); }  // for the log
    std::string name(std::uint64_t v) const {
        for (unsigned n = 1;; ++n) {
            char b[64];
            std::snprintf(b, sizeof b, "/%03u-vblank-%llu.state", n, static_cast<unsigned long long>(v));
            std::error_code ec;
            bool taken = false;
            for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                char c[8];
                std::snprintf(c, sizeof c, "%03u-", n);
                taken = taken || e.path().filename().string().compare(0, 4, c) == 0;
            }
            if (!taken)
                return dir + b;
        }
    }
    std::uint64_t together() const {
        std::uint64_t n = 0;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (e.is_regular_file(ec))
                n += e.file_size(ec);
        return n;
    }
    std::vector<std::uint8_t> image(std::uint32_t pc) {
        std::vector<std::uint8_t> out;
        out.reserve(27u << 20);
        out.insert(out.end(), kMagic, kMagic + 8);
        StateIo s(out);
        std::uint32_t format = kFormat;
        std::string d = disc();
        std::uint64_t v = vblank();
        s(format);
        s.text(d);
        s(v, pc);
        machine(s);
        return out;
    }
    static bool write(const std::string& file, const std::vector<std::uint8_t>& out) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
        const std::string part = file + ".writing";
        std::FILE* f = std::fopen(part.c_str(), "wb");
        const bool whole = f && std::fwrite(out.data(), 1, out.size(), f) == out.size();
        if (f && std::fclose(f) != 0) f = nullptr;
        if (!whole || !f || (std::filesystem::rename(part, file, ec), ec)) {
            std::fprintf(stderr, "save state: cannot write %s\n", only_name(file).c_str());
            std::filesystem::remove(part, ec);
            return false;
        }
        return true;
    }
    bool save(std::uint32_t pc, const std::string& file) {
        const auto t0 = std::chrono::steady_clock::now();
        const std::uint64_t v = vblank();
        const std::vector<std::uint8_t> out = image(pc);
        if (!write(file, out))
            return false;
        std::printf("save state: vblank %llu, address %08x, %.1f MB, %.0f ms: %s\n", static_cast<unsigned long long>(v), pc,
                    static_cast<double>(out.size()) / 1048576.0,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), only_name(file).c_str());
        std::fflush(stdout);
        return true;
    }
    static std::vector<std::uint8_t> read(const std::string& file) {
        std::vector<std::uint8_t> in;
        if (std::FILE* f = std::fopen(file.c_str(), "rb")) {
            std::fseek(f, 0, SEEK_END);
            in.resize(static_cast<std::size_t>(std::max(0L, std::ftell(f))));
            std::fseek(f, 0, SEEK_SET);
            if (std::fread(in.data(), 1, in.size(), f) != in.size())
                in.clear();
            std::fclose(f);
        }
        return in;
    }
    bool load(const std::string& file, std::uint32_t& pc) {
        const std::vector<std::uint8_t> in = read(file);
        std::string why;
        std::uint64_t v = 0;
        if (in.size() < 64 || std::memcmp(in.data(), kMagic, 8) != 0) {
            why = "no save state";
        } else {
            StateIo s(in.data() + 8, in.size() - 8);
            if (const char* e = std::getenv("DREAM_STATE_FORGET"))
                s.forget = "," + std::string(e) + ",";
            std::uint32_t format = 0;
            std::string d;
            s(format);
            if (format != kFormat)
                why = "of another format (" + std::to_string(format) + ", this version reads " + std::to_string(kFormat) + ")";
            s.text(d);
            if (why.empty() && d != disc() && !(other_disc && other_disc(d, true)))
                why = "made with another disc (" + d + ", in the drive: " + disc() + ")";
            if (why.empty()) {
                s(v, pc);
                machine(s);
                why = s.error;
            }
        }
        if (!why.empty()) {
            std::fprintf(stderr, "save state: cannot load %s: %s\n", only_name(file).c_str(), why.c_str());
            return false;
        }
        std::printf("save state: loaded %s: vblank %llu, address %08x\n", only_name(file).c_str(), static_cast<unsigned long long>(v), pc);
        std::fflush(stdout);
        return true;
    }

    // --- by number -------------------------------------------------------------------------------------------------------------------------------------
    using Time = std::chrono::steady_clock::time_point;
    bool numbered() const noexcept { return slot_ != 0 || want_ >= 0; }
    void wished() { waits_since_ = {}, told_ = false; }
    void tell(std::vector<std::string> lines) const {
        if (say)
            say(std::move(lines));
    }
    void by_number(bool clean, std::uint32_t& pc) {
        const Time now = std::chrono::steady_clock::now();
        // A state may be taken while the card is being written, it holds what is there by then. But the game does not leave its place before that is done: a few seconds.
        const std::string waits = !clean ? "WAITS A MOMENT" : slot_ == 0 && busy ? busy() : std::string();
        if (!waits.empty()) {
            if (waits_since_ == Time{})
                waits_since_ = now;  // from here and not from the key: the game may have been held (F6) in between
            if (!told_ && now - waits_since_ > kTellAfter)
                told_ = true, tell({waits});
            return;
        }
        if (slot_ != 0) {
            const unsigned n = slot_;
            slot_ = 0;
            put_under(n, pc);
        } else if (went_ == Time{} || now - went_ >= kLoadsApart) {
            const int n = want_;
            want_ = -1;
            if (go_to(n, {}, pc))
                went_ = std::chrono::steady_clock::now();
        }
    }
    void as_recorded(std::uint32_t& pc) {
        const Replay r = replay_;
        replay_ = {};
        if (const std::uint64_t late = cycles() - r.at)
            std::fprintf(stderr, "save state: the recording went on from another place %llu cycles before this moment\n", static_cast<unsigned long long>(late));
        recorded = true;
        const bool there = go_to(r.n, r.name, pc);
        recorded = false;
        if (!there) {
            std::fprintf(stderr, "save state: the recording goes on from %s here, and that can't be done\n", r.name.empty() ? "the place before" : r.name.c_str());
            std::exit(6);
        }
    }
    void put_under(unsigned n, std::uint32_t pc) {
        const std::string number = std::to_string(n);
        if (together() >= kMostTogether) {
            std::fprintf(stderr, "save state: the folder states holds 5 GB: none is taken until some are moved away or deleted\n");
            return tell({"STATE " + number + " NOT SAVED", "THE FOLDER STATES HOLDS 5 GB"});
        }
        const std::string file = name(vblank());
        if (!save(pc, file))
            return tell({"STATE " + number + " NOT SAVED", "THE FILE COULD NOT BE WRITTEN"});
        read_numbers();
        numbers_[n] = only_name(file);
        write_numbers();
        std::printf("save state: %s is number %u now\n", numbers_[n].c_str(), n);
        std::fflush(stdout);
        tell({"STATE " + number + " SAVED"});
    }
    // n: 1 to 9 a number, 0 back; `name`: the file, where that is known already (a recording's load). False: nothing has changed.
    bool go_to(int n, const std::string& name, std::uint32_t& pc) {
        const std::string number = std::to_string(n);
        read_numbers();
        std::vector<std::uint8_t> to;
        std::string file, card;
        if (n == 0 && !kept_.image.empty()) {
            to = kept_.image, file = kept_.file, card = kept_.card;
        } else {
            const std::string called = name.empty() ? numbers_[static_cast<std::size_t>(n)] : name;
            file = dir + "/" + called;
            std::error_code ec;
            if (called.empty() || !std::filesystem::is_regular_file(file, ec)) {
                std::fprintf(stderr, "save state: number %d: %s\n", n, called.empty() ? "nothing there yet" : (called + " is not in the folder").c_str());
                if (n == 0)
                    tell({"NOTHING TO GO BACK TO YET"});
                else
                    tell({"NO STATE UNDER " + number + " YET", "SHIFT AND " + number + " MAKES ONE"});
                return false;
            }
            to = read(file);
        }
        // Looked at before anything of the machine is touched.
        const std::string what = n == 0 ? "THE PLACE BEFORE" : "STATE " + number;
        if (const std::string why = wrong(to); !why.empty()) {
            std::fprintf(stderr, "save state: cannot load %s: %s\n", only_name(file).c_str(), why.c_str());
            tell({what + " CAN NOT BE LOADED", why == kOtherDisc ? "IT WAS MADE WITH ANOTHER DISC" : why == kOtherFormat ? "IT IS OF ANOTHER VERSION" : "THE FILE IS DAMAGED", "NOTHING HAS CHANGED"});
            return false;
        }
        card_settles(0);
        const auto t0 = std::chrono::steady_clock::now();
        const std::uint64_t from = vblank();
        if (goes)
            goes(n, only_name(file));
        know_own_card();
        Kept here;
        here.card = card_file ? card_file() : std::string();
        here.image = image(pc);
        here.file = write_before(from, here.image);
        const std::string error = take_in(to, pc);
        if (!error.empty()) {  // of a version whose parts have other lengths, most likely: back to where it was, as if nothing had been pressed
            std::fprintf(stderr, "save state: cannot load %s: %s\n", only_name(file).c_str(), error.c_str());
            if (const std::string again = take_in(here.image, pc); !again.empty())
                std::exit(6);  // can't be: this program wrote it a moment ago
            if (!here.card.empty() && card_in && card_in(here.card, false))
                seen_ = at_load_ = card_writes ? card_writes() : 0;
            if (gone)
                gone(false);
            tell({what + " CAN NOT BE LOADED", "IT IS OF ANOTHER VERSION", "NOTHING HAS CHANGED"});
            return false;
        }
        const bool same = card_after_load(file.empty() ? dir + "/before" : file, card);
        if (!here.file.empty()) {
            numbers_[0] = only_name(here.file);
            write_numbers();
        }
        std::printf("save state: from vblank %llu to %s: vblank %llu, address %08x, %.0f ms; 0 leads back%s%s\n", static_cast<unsigned long long>(from), only_name(file).c_str(),
                    static_cast<unsigned long long>(vblank()), pc, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                    here.file.empty() ? "" : " to ", only_name(here.file).c_str());
        std::fflush(stdout);
        kept_ = std::move(here);
        if (gone)
            gone(true);
        const std::string saving = !own_.empty() ? "SAVING GOES ONTO YOUR OWN CARD" : same ? "SAVING GOES ONTO THE SAME CARD AS BEFORE" : "SAVING NOW GOES ONTO A CARD OF ITS OWN";
        if (n == 0)
            tell({"BACK TO WHERE YOU WERE", "0 AGAIN GOES TO THE OTHER PLACE", saving});
        else
            tell({what + " LOADED", "0 GOES BACK TO WHERE YOU WERE", saving});
        return true;
    }
    static constexpr const char *kOtherDisc = "made with another disc", *kOtherFormat = "of another format";
    // Why these bytes can't be taken in, or nothing. Reads the head and goes from part to part by their lengths, so a file that was cut off is found here.
    std::string wrong(const std::vector<std::uint8_t>& in) const {
        if (in.size() < 64 || std::memcmp(in.data(), kMagic, 8) != 0)
            return "no save state";
        std::size_t at = 8;
        const auto word = [&](std::uint32_t& v) {
            if (in.size() - at < 4)
                return false;
            std::memcpy(&v, in.data() + at, 4);
            at += 4;
            return true;
        };
        std::uint32_t format = 0, n = 0;
        if (!word(format) || format != kFormat)
            return kOtherFormat;
        if (!word(n) || in.size() - at < n)
            return "cut off";
        if (const std::string d(reinterpret_cast<const char*>(in.data()) + at, n); d != disc() && !(other_disc && other_disc(d, false)))
            return kOtherDisc;
        at += n + 8 + 4;  // vblank, address
        while (at < in.size()) {
            const std::size_t part = at;
            if (word(n) && n > 0 && n <= 32 && in.size() - at >= n + 8) {
                std::uint64_t size = 0;
                std::memcpy(&size, in.data() + at + n, 8);
                at += n + 8;
                if (in.size() - at < size)
                    return "cut off";
                at += static_cast<std::size_t>(size);
            } else if (in[part] <= 1) {  // the one flag between two parts
                at = part + 1;
            } else {
                return "damaged";
            }
        }
        return at == in.size() ? "" : "cut off";
    }
    std::string take_in(const std::vector<std::uint8_t>& in, std::uint32_t& pc) {
        StateIo s(in.data() + 8, in.size() - 8);
        std::uint32_t format = 0, to = pc;
        std::string d;
        std::uint64_t v = 0;
        s(format);
        s.text(d);
        if (d != disc() && !(other_disc && other_disc(d, true)))  // the disc it was made with goes in; back again if this fails, with the image from before
            return kOtherDisc;
        s(v, to);
        machine(s);
        if (s.ok())
            pc = to;
        return s.error;
    }
    // The card the run was started with. Asked before the first load: a load takes the card's file away from it.
    void know_own_card() {
        if (own_.empty() && card_file && to_own_card && to_own_card())
            own_ = card_file();
    }
    // Where the card goes on after a load: in the player's own file if that holds exactly this card; else in `first` (the one a kept place was saved in) or in a file beside the state, until the game saves.
    // Without to_own_card the player's own file is not looked at (own_ is empty). True: it goes on in a file that was there before.
    bool card_after_load(const std::string& file, const std::string& first) {
        if (!card_in)
            return false;
        const bool apart = merge && !own_.empty();  // the player's own card is never the run's then: the game's memory may hold another one
        const bool own = !apart && !own_.empty() && card_in(own_, false), same = own || (!first.empty() && card_in(first, false));
        if (!same)
            card_beside(file);
        aside_ = !own && !own_.empty();
        seen_ = at_load_ = card_writes ? card_writes() : 0;
        if (card_now)
            before_ = card_now();
        return same;
    }
    void onto_own_card() {
        at_load_ = seen_;  // once for each save, whatever comes of it
        if (merge && card_now)
            return merge_onto_own_card();
        const std::string from = card_file ? card_file() : std::string();
        std::string kept;
        if (card_in(own_, false)) {  // it holds just this already
            aside_ = false;
            return;
        }
        if (!keep_own_card(kept) || !card_in(own_, true)) {
            if (!from.empty())
                card_in(from, false);
            std::fprintf(stderr, "save state: the game has saved, but %s can't be written; the save lies in %s\n", only_name(own_).c_str(), only_name(from).c_str());
            return tell({"YOUR OWN CARD CAN NOT BE WRITTEN", "THIS SAVE LIES BESIDE THE STATE"});
        }
        aside_ = false;
        std::printf("save state: vblank %llu: the game has saved, and this run's memory card is %s again%s%s\n", static_cast<unsigned long long>(vblank()), only_name(own_).c_str(),
                    kept.empty() ? "" : "; the card that lay there is kept as ", only_name(kept).c_str());
        std::fflush(stdout);
        if (kept.empty())
            tell({"SAVED ON YOUR OWN CARD"});
        else
            tell({"SAVED ON YOUR OWN CARD", "THE CARD FROM BEFORE IS KEPT BESIDE IT"});
    }
    // The own card as it lies there, copied beside itself: card-before-2026-12-28_00-12-40.bin. One that is there already with the same content counts. True with an empty name: there was none.
    // Only what the player has saved goes over; the run keeps its own card, so this comes again at the next save.
    void merge_onto_own_card() {
        const std::vector<std::uint8_t> now = card_now(), was = std::exchange(before_, now);
        std::error_code ec;
        const bool there = std::filesystem::exists(own_, ec);
        const std::vector<std::uint8_t> own = there ? read(own_) : std::vector<std::uint8_t>{};
        std::vector<std::uint8_t> out;
        std::string why, kept;
        int done = there && own.empty() ? (why = "it can not be read", -1) : merge(own, was, now, out, why);
        if (done == 0)
            return;
        const unsigned long long v = static_cast<unsigned long long>(vblank());
        if (done > 0 && !keep_own_card(kept))
            done = -1, why = "the card from before can not be kept";
        if (done > 0 && (!write(own_, out) || read(own_) != out))
            done = -1, why = "it can not be written";
        if (done > 0) {
            std::printf("save state: vblank %llu: the game has saved: that file is on %s now, the rest of it as before%s%s\n", v, only_name(own_).c_str(),
                        kept.empty() ? "" : "; the card from before is kept as ", only_name(kept).c_str());
            std::fflush(stdout);
            return tell({"SAVED ON YOUR OWN CARD", "ONLY THIS FILE IS NEW THERE"});
        }
        std::string apart;
        const bool safe = keep_card(now, "-saved-apart-", apart);
        std::fprintf(stderr, "save state: vblank %llu: the game has saved, but not onto %s: %s; the save lies in %s\n", v, only_name(own_).c_str(), why.c_str(),
                     safe ? only_name(apart).c_str() : "memory only");
        if (safe)
            tell({"THIS SAVE IS NOT ON YOUR OWN CARD", "IT LIES BESIDE IT IN A FILE OF ITS OWN"});
        else
            tell({"THIS SAVE IS NOT ON YOUR OWN CARD", "AND COULD NOT BE WRITTEN BESIDE IT"});
    }
    bool keep_own_card(std::string& kept) const {
        std::error_code ec;
        const std::filesystem::path own(own_);
        if (!std::filesystem::exists(own, ec))
            return true;
        const std::vector<std::uint8_t> now = read(own_);
        return !now.empty() && keep_card(now, "-before-", kept);
    }
    // `now` in a file beside the own card, by date and time; one that holds it already will do.
    bool keep_card(const std::vector<std::uint8_t>& now, const char* what, std::string& kept) const {
        std::error_code ec;
        const std::filesystem::path own(own_);
        const std::string head = own.stem().string() + what, tail = own.extension().string();
        const std::filesystem::path folder = own.has_parent_path() ? own.parent_path() : std::filesystem::path(".");
        for (const auto& e : std::filesystem::directory_iterator(folder, ec)) {
            const std::string f = e.path().filename().string();
            if (f.compare(0, head.size(), head) == 0 && e.path().extension() == tail && read(e.path().string()) == now) {
                kept = e.path().string();
                return true;
            }
        }
        const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm at{};
#ifdef _WIN32
        localtime_s(&at, &t);
#else
        localtime_r(&t, &at);
#endif
        char when[32];
        std::strftime(when, sizeof when, "%Y-%m-%d_%H-%M-%S", &at);
        for (unsigned k = 1; k < 100; ++k) {
            const std::string f = (folder / (head + when + (k == 1 ? "" : "-" + std::to_string(k)) + tail)).string();
            if (std::filesystem::exists(f, ec))
                continue;
            if (!write(f, now) || read(f) != now)
                return false;
            kept = f;
            return true;
        }
        return false;
    }
    // The card gets a file of its own beside the state; one that is there and holds another card than now is left as it is.
    void card_beside(const std::string& file) const {
        if (!card_in)
            return;
        for (unsigned k = 1; k < 10000; ++k) {
            const std::string f = file + (k == 1 ? ".card.bin" : ".card-" + std::to_string(k) + ".bin");
            std::error_code ec;
            const bool there = std::filesystem::exists(f, ec);
            if (there && !card_in(f, false))
                continue;
            if (!there && !card_in(f, true))
                std::fprintf(stderr, "save state: cannot write %s; this run keeps its card in memory only\n", only_name(f).c_str());
            else
                std::printf("save state: this run's memory card is %s%s\n", only_name(f).c_str(),
                            own_.empty() ? "; the card it was started with is not written any more" : " for now; a whole save the game makes goes onto the card it was started with");
            return;
        }
    }
    // Five of them, the oldest makes room (never its card). Empty: there was no room, and the place is kept in memory alone.
    std::string write_before(std::uint64_t v, const std::vector<std::uint8_t>& bytes) const {
        std::error_code ec;
        std::filesystem::path old[5];
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::string f = e.path().filename().string();
            if (f.size() > 9 && f.compare(0, 7, "before-") == 0 && f[7] >= '1' && f[7] <= '5' && f[8] == '-' && e.path().extension() == ".state")
                old[f[7] - '1'] = e.path();
        }
        int k = -1;
        std::filesystem::file_time_type oldest{};
        for (int i = 0; i < 5; ++i) {
            if (old[i].empty()) {
                k = i;
                break;
            }
            const auto t = std::filesystem::last_write_time(old[i], ec);
            if (k < 0 || t < oldest)
                k = i, oldest = t;
        }
        if (old[k].empty() && together() >= kMostTogether)
            return {};
        const std::string file = dir + "/before-" + std::to_string(k + 1) + "-vblank-" + std::to_string(v) + ".state";
        if (!write(file, bytes))
            return {};
        if (!old[k].empty() && old[k] != std::filesystem::path(file))
            std::filesystem::remove(old[k], ec);
        return file;
    }
    // numbers.txt: "3 = 012-vblank-34567.state"; 0 is the place before the last load. Read again before every use: it may be changed by hand.
    void read_numbers() {
        numbers_.fill({});
        std::ifstream in(std::filesystem::path(dir) / "numbers.txt");
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.size() > 4 && line[0] >= '0' && line[0] <= '9' && line.compare(1, 3, " = ") == 0 && line.find_first_of("/\\:", 4) == std::string::npos)
                numbers_[static_cast<std::size_t>(line[0] - '0')] = line.substr(4);
        }
    }
    void write_numbers() const {
        std::string t = "The state behind each number key, written by the game. 0 is the place before the last load.\n";
        for (std::size_t n = 0; n < numbers_.size(); ++n)
            if (!numbers_[n].empty())
                t += std::to_string(n) + " = " + numbers_[n] + "\n";
        if (!write(dir + "/numbers.txt", {t.begin(), t.end()}))
            std::fprintf(stderr, "save state: cannot write numbers.txt\n");
    }

    std::string own_;         // the memory card the run was started with
    std::vector<std::uint8_t> before_;  // the run's card before the next save
    bool aside_ = false;      // the card is saved beside a state for now
    std::uint64_t at_load_ = 0, seen_ = 0, wrote_at_ = 0;  // blocks written at the last load and now, and the vblank of the last one
    struct Kept {
        std::vector<std::uint8_t> image;
        std::string file, card;  // the file it was written to and the one its memory card was saved in
    } kept_;
    std::array<std::string, 10> numbers_;
    unsigned slot_ = 0;
    int want_ = -1;
    struct Replay {
        bool on = false;
        int n = 0;
        std::string name;
        std::uint64_t at = 0;
    } replay_;
    Time waits_since_{}, went_{};  // since when something stands in the way of the wish; the last load
    bool told_ = false;

    volatile bool asked_ = false;
    std::vector<std::uint64_t> at_;
    std::string load_;
    std::uint64_t when_ = 2;
};

}  // namespace dream::boot
