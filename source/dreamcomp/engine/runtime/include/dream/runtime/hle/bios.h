// BIOS syscall HLE (WP2.6): the vectors at 0x8C0000B0..E0 point at native functions registered
// in the function table, so a game's `jsr` through a vector lands here without any translated
// BIOS code. Semantics follow Flycast's reios (GPL-2.0, ADR 1) and the KallistiOS headers.
// GD-ROM reads complete on the virtual clock with Flycast's rate model (1.8 MB/s for large
// transfers), so games that stream from disc see plausible progress rather than instant data.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/hle/flash.h"
#include "dream/runtime/system.h"

namespace dream::hle {

// Return values of the GD-ROM syscalls (gd_return_value in reios).
enum GdcStatus : std::int32_t {
    GDC_ERR = -1,
    GDC_OK = 0,
    GDC_BUSY = 1,
    GDC_COMPLETE = 2,
    GDC_CONTINUE = 3
};

class Bios {
public:
    static constexpr std::uint32_t kVecSystem = 0x8C0000B0, kVecFont = 0x8C0000B4,
                                   kVecFlash = 0x8C0000B8, kVecGd = 0x8C0000BC,
                                   kVecGd2 = 0x8C0000C0, kVecMisc = 0x8C0000E0;
    // Where the vectors point; native handlers are registered at these guest addresses.
    static constexpr std::uint32_t kHookSystem = 0x8C001000, kHookFont = 0x8C001002,
                                   kHookFlash = 0x8C001004, kHookGd = 0x8C001006,
                                   kHookMisc = 0x8C001008, kHookGd2 = 0x8C00100A;
    static constexpr std::uint32_t kSysInfoBlock = 0x8C000068;

    explicit Bios(System& sys);
    ~Bios();

    void attach_disc(gdrom::Disc* disc) noexcept { disc_ = disc; }
    // dreamcomp: a disc change, as a player opening the lid, swapping the disc and closing it
    // again. Nothing happens unless something calls this (a port, when its game asks for another
    // disc). From now, GET_DRV_STAT reports OPEN for `open_cycles` of guest time, then BUSY for
    // `busy_cycles` while `next` spins up, then PAUSE with `next` in the drive (its own TOC and
    // type). While the lid is up or the disc is spinning up, a read under way stops with an error,
    // new commands end in an error ("not ready") and CD audio stops. The Bios keeps `next` (and
    // the disc it replaces) alive for the rest of the run. RAM, including the IP.BIN copy at
    // 0x8C008000, is left alone: the real BIOS loads it only at boot. Guest thread only.
    // Another disc at once, without the lid (dreamcomp): only for a save state that is loaded right behind it, which brings the drive as it was with that disc.
    void put_disc(std::unique_ptr<gdrom::Disc> next) {
        if (!next) return;
        owned_discs_.push_back(std::move(next));
        disc_ = owned_discs_.back().get();
    }
    void change_disc(std::unique_ptr<gdrom::Disc> next, std::uint64_t open_cycles,
                     std::uint64_t busy_cycles);
    // True from change_disc() until the new disc is ready.
    bool disc_changing() const noexcept { return lid_ != Lid::Closed; }
    const gdrom::Disc* disc() const noexcept { return disc_; }
    // The console's own locale, used when a flash has to be synthesised. Call before setup_boot(),
    // which installs. Defaults to English/USA/NTSC: the region belongs to the console rather than
    // the disc, but a disc is the only evidence available here of which console it was sold for,
    // so the launcher passes the [game] region through.
    void set_locale(Language lang, Region region, Broadcast broadcast) noexcept {
        lang_ = lang;
        region_ = region;
        broadcast_ = broadcast;
    }

    // Formats the flash (if unformatted) and writes the vector table and handlers.
    void install();
    // Registers and memory as after the real BIOS handed over to 1ST_READ.BIN at boot_addr; loads
    // IP.BIN from the disc's high-density area to 0x8C008000 when a disc is attached.
    void setup_boot(std::uint32_t boot_addr);

    // Statistics for the run report.
    std::map<std::string, std::uint64_t> counts;
    std::uint64_t sectors_read = 0;

    // Syscall implementations (public for tests; the handlers call them).
    void sys_system(sh4::Ctx& c, ::dream::Memory& m);
    void sys_font(sh4::Ctx& c, ::dream::Memory& m);
    void sys_flashrom(sh4::Ctx& c, ::dream::Memory& m);
    void sys_gdrom(sh4::Ctx& c, ::dream::Memory& m);
    void sys_misc(sh4::Ctx& c, ::dream::Memory& m);

    Flash& flash() noexcept { return flash_; }
    // Save states: the drive's request under way and the CD sound's place. The disc itself is not in it.
    void state(StateIo& s) { s(gd_, cdda_, lid_, lid_until_, spin_cycles_, reboot_on_ready_, sectors_read); }

    // CD audio (dreamcomp): the next 44.1 kHz stereo sample of the track the guest asked the
    // drive to play (CMD_PLAY / CMD_PLAY2), read from the disc image; silence otherwise.
    void cdda_sample(std::int16_t& left, std::int16_t& right);

private:
    Language lang_ = Language::English;
    Region region_ = Region::Usa;
    Broadcast broadcast_ = Broadcast::Ntsc;

    struct Gd {
        std::int32_t status = GDC_OK;
        std::uint32_t command = 0;
        std::uint32_t params[4] = {};
        std::uint32_t result[4] = {};
        std::uint32_t last_request = 0, next_request = 1;
        // DMA read in progress
        std::uint32_t read_sector = 0, read_remaining = 0, read_total = 0, read_dest = 0;
        // drive mode (REQ_MODE / SET_MODE)
        std::uint32_t speed = 0, standby = 0xE10, read_flags = 0x19, read_retry = 8;
        std::uint32_t callback = 0, callback_arg = 0;
        std::uint32_t sector_mode[4] = {};
    } gd_;

    struct Cdda {
        bool playing = false, paused = false, completed = false;
        std::uint32_t start = 0, end = 0, cur = 0, repeat = 0;  // LBAs; end exclusive
        std::uint8_t buf[2352] = {};
        unsigned pos = 2352;
    } cdda_;
    void cdda_play(std::uint32_t start_lba, std::uint32_t end_lba, std::uint32_t repeat);

    void gd_request(sh4::Ctx& c, ::dream::Memory& m);
    void gd_exec(::dream::Memory& m);
    void gd_start_read();
    void gd_tick();
    std::uint64_t gd_ticks() const noexcept;
    void write_sector(::dream::Memory& m, std::uint32_t dest, const std::uint8_t* data);

    System& sys_;
    Flash flash_;
    gdrom::Disc* disc_ = nullptr;
    int gd_event_ = -1;
    // dreamcomp: disc change (change_disc). The lid state follows the scheduler's clock.
    enum class Lid { Closed, Open, SpinUp };
    Lid lid_ = Lid::Closed;
    std::uint64_t lid_until_ = 0, spin_cycles_ = 0;
    std::unique_ptr<gdrom::Disc> next_disc_;
    std::vector<std::unique_ptr<gdrom::Disc>> owned_discs_;
    int lid_event_ = -1;  // scheduler event: the lid closes, then the disc is ready
    // The game called "exit to the BIOS menu" with the lid up: the real console goes to its menu
    // and boots the new disc once it is ready; this restarts the console then (host reboot).
    bool reboot_on_ready_ = false;
    void lid_update();
};

}  // namespace dream::hle
