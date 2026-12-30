// Maple bus (WP2.4, headless part): the DMA engine at 0x005F6C00 that walks the game's transfer
// descriptors, hands each frame to the device on that port, and writes the reply frames back
// into RAM on the virtual clock, plus a standard controller. Protocol and device responses follow
// Flycast's hw/maple (GPL-2.0, ADR 1) and the Katana Maple specification's frame layout.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dream/runtime/holly/intc.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sched/scheduler.h"

namespace dream::maple {

enum Command : std::uint8_t {
    kDeviceRequest = 0x01,
    kAllStatusReq = 0x02,
    kDeviceReset = 0x03,
    kDeviceKill = 0x04,
    kGetCondition = 0x09,
    kGetMediaInfo = 0x0A,
    kBlockRead = 0x0B,
    kBlockWrite = 0x0C,
    kGetLastError = 0x0D,
    kSetCondition = 0x0E,
};
enum Reply : std::uint8_t {
    kDeviceStatus = 0x05,
    kDeviceStatusAll = 0x06,
    kDeviceReply = 0x07,
    kDataTransfer = 0x08,
    kFileError = 0xFB,
    kTransmitAgain = 0xFC,
    kUnknownCommand = 0xFD,
    kUnknownFunction = 0xFE,
};
enum Function : std::uint32_t {
    kInput = 0x01000000,
    kStorage = 0x02000000,
    kLcd = 0x04000000,
    kClock = 0x08000000,
    kVibration = 0x00010000,
};

// Payload builder for reply frames (words after the header, little-endian bytes).
class Payload {
public:
    void u8(std::uint8_t v) { bytes_.push_back(v); }
    void u16(std::uint16_t v) {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8));
    }
    void u32(std::uint32_t v) {
        u16(static_cast<std::uint16_t>(v));
        u16(static_cast<std::uint16_t>(v >> 16));
    }
    void str(const char* s, std::size_t field);  // space-padded fixed-width string
    const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
};

class Device {
public:
    virtual ~Device() = default;
    virtual std::uint32_t functions() const noexcept = 0;
    // Handles one frame: `args` are the words after the frame header. Returns the reply code and
    // fills `out` with the reply payload (a multiple of 4 bytes).
    virtual Reply handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                         Payload& out) = 0;
    virtual void state_io(StateIo&) {}  // save states (dreamcomp, 2026-12-26)
};

// A host input's travel, 0 to 1 per direction, as the controller's own byte. The pair is one axis:
// `low` and `high` are the two halves a player binds separately, so a keyboard binding two keys and
// a pad binding two halves of one stick arrive here the same way. 0x80 is centre, and two digital
// sources still give the 0x00 and 0xFF extremes a keyboard has always produced.
std::uint8_t axis_byte(float low, float high) noexcept;
// A trigger's travel as its byte: 0 released, 0xFF fully down, and everything between preserved,
// which is the difference a real pad makes to a driving game.
std::uint8_t trigger_byte(float v) noexcept;

// The standard controller. Buttons are active-low (1 = released) in Katana's order:
// C B A Start Up Down Left Right Z Y X D Up2 Down2 Left2 Right2 (bits 0..15).
struct ControllerState {
    std::uint16_t buttons = 0xFFFF;
    std::uint8_t rtrigger = 0, ltrigger = 0;
    std::uint8_t joy_x = 0x80, joy_y = 0x80, joy2_x = 0x80, joy2_y = 0x80;
};
enum Button : std::uint16_t {
    kC = 1 << 0,
    kB = 1 << 1,
    kA = 1 << 2,
    kStart = 1 << 3,
    kUp = 1 << 4,
    kDown = 1 << 5,
    kLeft = 1 << 6,
    kRight = 1 << 7,
    kZ = 1 << 8,
    kY = 1 << 9,
    kX = 1 << 10,
    kD = 1 << 11,
};

class Controller final : public Device {
public:
    ControllerState state;
    std::uint32_t functions() const noexcept override { return kInput; }
    Reply handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                 Payload& out) override;
    std::uint64_t condition_reads = 0;
    void state_io(StateIo& s) override { s(state, condition_reads); }
};

// The vibration pack ("Puru Puru"), in a controller's expansion slot (dreamcomp addition). The game
// sets a vibration condition; the pack reports it to the host through `on_vibrate` as a strength
// 0..1 and a duration, which a window maps onto its gamepad's rumble. Protocol as documented by
// Flycast's implementation: the condition word carries CNT (bit 0), positive/negative power (bits
// 8-10 / 12-14), EXH/INH (bits 11 / 15), frequency (bits 16-23) and inclination (bits 24-31); a
// block write sets the auto-stop time in 250 ms steps.
class VibrationPack final : public Device {
public:
    std::function<void(float strength, unsigned duration_ms)> on_vibrate;
    std::uint32_t functions() const noexcept override { return kVibration; }
    Reply handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                 Payload& out) override;
    std::uint32_t condition = 0;
    unsigned auto_stop_ms = 5000;
    std::uint64_t vibrations = 0;
    void state_io(StateIo& s) override { s(condition, auto_stop_ms, vibrations); }
};

// A visual memory unit, as far as a game is concerned: 128 KB of flash in 256 blocks of 512
// bytes, read and written a block at a time, with a small screen and a clock the game may also
// address. Games use it to save; Crazy Taxi asks for 23 free blocks and refuses to record anything
// without one.
//
// The image is the same 128 KB layout every Dreamcast tool uses, so a save made in an emulator can
// be used directly. Writes go back to the file so progress survives a run. Never commit one: it is
// the player's data (docs/owner-tasks.md).
// What load() found. A missing file is not an error: the caller decides whether to make one, and
// only the caller knows whether the user asked for that.
enum class CardStatus { Ok, Missing, WrongSize, Unreadable };

class MemoryCard final : public Device {
public:
    static constexpr std::size_t kBlocks = 256, kBlockSize = 512;
    static constexpr std::size_t kImageSize = kBlocks * kBlockSize;

    // Loads an image, and remembers the path to save back to only when it really is a card.
    //
    // The size check is the point. save() rewrites the whole 128 KB after every block write, so a
    // path that is not a card used to be truncated to 131,072 bytes the moment the title saved: a
    // mistyped argument destroyed whatever it named. Anything that is not exactly kImageSize bytes
    // is refused, and no path is remembered, so nothing can be written back over it.
    CardStatus load(const std::string& path);
    // Writes the image back; called automatically after each block write when a path is set.
    // False when there is no path, which is what a refused load leaves behind.
    bool save() const;
    // Writes to `path` and adopts it. For creating a card that did not exist yet.
    bool save_as(const std::string& path);
    // dreamcomp: the file it is saved in (empty: none), and going on in one that holds exactly this card already. False: it holds something else, and nothing changes.
    const std::string& path() const noexcept { return path_; }
    bool go_on_in(const std::string& path);

    // Makes this a blank, formatted card: the system block's geometry, a FAT with the whole user
    // area free and the directory chain allocated, and an empty directory. The layout is in
    // docs/vmu-creation-study.md, where every field was checked against two real cards.
    void format();

    std::uint32_t functions() const noexcept override { return kStorage | kLcd | kClock; }
    Reply handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                 Payload& out) override;

    bool formatted() const noexcept;
    const std::vector<std::uint8_t>& image() const noexcept { return flash_; }
    std::uint64_t block_reads = 0, block_writes = 0, media_info_reads = 0, screen_writes = 0;
    std::uint64_t refused_writes = 0;  // writes to the storage that were answered with an error
    // Another card for a while (dreamcomp, 2026-12-30): the contents go on in the file `path`, and what the card was, its file and its count of written blocks, is kept in memory as it is. home()
    // puts that back; nothing of the time between is on it, and its file has not been touched.
    bool aside(const std::string& path);
    void home();
    std::string stay();  // the card goes on as it is, in no file; what it was is forgotten. The file it was in
    bool is_aside() const noexcept { return !home_.empty(); }
    std::uint64_t own_block_writes() const noexcept { return home_.empty() ? block_writes : home_writes_; }
    // The card's contents belong to a state: the game holds parts of them in its memory. Loading one takes the card's file away from
    // it (nothing is written back anywhere) until save_as() names one: an old state must never go over the saves of a real card.
    void state_io(StateIo& s) override {
        if (s.loading())
            path_.clear(), home_.clear(), in_memory_ = false;
        s.raw(flash_.data(), flash_.size());
        s(block_reads, block_writes, media_info_reads, screen_writes, refused_writes);
    }

private:
    std::vector<std::uint8_t> flash_ = std::vector<std::uint8_t>(kImageSize, 0);
    std::string path_;
    std::vector<std::uint8_t> home_;  // aside(): the card as it was; empty: it is that one
    bool in_memory_ = false;  // stay(): no file, and that is as it should be
    std::string home_path_;
    std::uint64_t home_writes_ = 0;
};

class Bus final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x005F6C00u, kEnd = 0x005F6D00u;
    static constexpr unsigned kPorts = 4;

    Bus(sched::Scheduler& sched, holly::Intc& holly, mem::DcMemory& memory);
    void reset();
    void attach(unsigned port, std::unique_ptr<Device> device);
    // Each controller port carries up to five expansion slots, addressed by one bit each, where
    // memory cards and rumble packs live. Slot 0 is where a memory card normally sits.
    static constexpr unsigned kExpansionSlots = 5;
    void attach_expansion(unsigned port, unsigned slot, std::unique_ptr<Device> device);
    // dreamcomp: takes the device of a slot out, or puts it back in, as a player does by hand. It
    // keeps its contents (and a memory card its file); while it is out the port answers as if the
    // slot were empty.
    void set_expansion_out(unsigned port, unsigned slot, bool out) noexcept;
    // The device a frame's recipient byte names: bit 5 is the main device, bits 0 to 4 the slots.
    Device* device_for(unsigned port, std::uint8_t recipient) const noexcept;
    Device* device(unsigned port) const noexcept { return ports_[port].get(); }

    // Called by the SPG at VBlank-out: starts the transfer when the hardware trigger is selected.
    void vblank();

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    // Registers
    std::uint32_t mdstar = 0, mdtsel = 0, mden = 0, mdst = 0, msys = 0x3A980000, mshtcl = 0,
                  mdapro = 0x00007F00, mmsel = 1;
    // Diagnostics
    std::uint64_t transfers = 0, frames = 0, no_device = 0;

    // Save states: the bus with an answer under way, and what is plugged in, in its order. Another set of devices is an error.
    void state(StateIo& s) {
        s(mdstar, mdtsel, mden, mdst, msys, mshtcl, mdapro, mmsel, transfers, frames, no_device, out_slots_, trigger_pending_reset_);
        std::uint32_t n = static_cast<std::uint32_t>(out_.size());
        s(n);
        if (s.loading())
            out_.assign(s.ok() && n < 256 ? n : 0, {});
        for (Pending& p : out_) {
            s(p.addr);
            s.list(p.words);
        }
        const auto one = [&](Device* d) {
            std::uint32_t kind = d ? d->functions() : 0;
            s(kind);
            if (s.loading() && s.ok() && kind != (d ? d->functions() : 0))
                s.error = "another set of controllers and cards is plugged in";
            if (d && s.ok())
                d->state_io(s);
        };
        for (auto& d : ports_) one(d.get());
        for (auto& p : expansion_)
            for (auto& d : p) one(d.get());
    }

private:
    void start_dma();
    void complete();
    struct Pending {
        std::uint32_t addr;
        std::vector<std::uint32_t> words;
    };
    sched::Scheduler& sched_;
    holly::Intc& holly_;
    mem::DcMemory& memory_;
    std::array<std::unique_ptr<Device>, kPorts> ports_;
    std::array<std::array<std::unique_ptr<Device>, kExpansionSlots>, kPorts> expansion_;
    std::array<std::uint8_t, kPorts> out_slots_{};  // one bit per slot whose device is out for now

public:
    // Frames seen per (recipient byte, command), for bring-up: which addresses a title probes and
    // what it asks them.
    std::array<std::uint64_t, 256> frames_by_recipient{};
    std::array<std::uint64_t, 256> frames_by_command{};

private:
    std::vector<Pending> out_;
    int event_ = -1;
    bool trigger_pending_reset_ = false;
};

}  // namespace dream::maple
