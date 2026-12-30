// The Dreamcast address space (WP2.1, docs/runtime-memory.md): main RAM with its mirrors, VRAM in
// both views, sound RAM, flash, boot ROM, on-chip RAM, the store queues with PREF flush through
// QACR, and an MMIO dispatch table the hardware cores of later work packages register into.
// Unhandled accesses go to a fault log instead of aborting, so a title keeps running while the
// log shows what it touched.
#pragma once

#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/runtime/memory.h"

#include "dream/runtime/state_io.h"

namespace dream::mem {

// A device on the bus. Sizes are 1, 2 or 4; 64-bit accesses arrive as two 32-bit ones.
class MmioHandler {
public:
    virtual ~MmioHandler() = default;
    virtual std::uint32_t read(std::uint32_t addr, unsigned size) = 0;
    virtual void write(std::uint32_t addr, std::uint32_t value, unsigned size) = 0;
    // A store-queue flush: 32 bytes as eight words. Default splits into word writes.
    virtual void write_burst(std::uint32_t addr, const std::uint32_t* words) {
        for (unsigned i = 0; i < 8; ++i) write(addr + 4 * i, words[i], 4);
    }
};

// A block of registers with no behaviour yet: reads return what was written. Used for on-chip
// modules a booting title programs but the runtime does not model (DMAC, BSC, UBC, CPG/WDT).
class RegisterFile final : public MmioHandler {
public:
    RegisterFile(std::uint32_t base, std::uint32_t words) : base_(base), regs_(words, 0) {}
    std::uint32_t read(std::uint32_t addr, unsigned) override {
        const std::uint32_t i = (addr - base_) >> 2;
        return i < regs_.size() ? regs_[i] : 0;
    }
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override {
        const std::uint32_t i = (addr - base_) >> 2;
        if (i >= regs_.size())
            return;
        if (size == 4) {
            regs_[i] = value;
        } else {  // merge a byte or halfword into its word (little-endian)
            const unsigned shift = (addr & 3u) * 8;
            const std::uint32_t mask = (size == 1 ? 0xFFu : 0xFFFFu) << shift;
            regs_[i] = (regs_[i] & ~mask) | ((value << shift) & mask);
        }
    }
    std::uint32_t& word(std::uint32_t offset) { return regs_[offset >> 2]; }
    void state(StateIo& s) { s.raw(regs_.data(), regs_.size() * 4); }  // save states

private:
    std::uint32_t base_;
    std::vector<std::uint32_t> regs_;
};

// A region whose writes are dropped and whose reads return zero: the instruction and operand
// cache address and data arrays at 0xF0000000..0xF7FFFFFF, which cache-maintenance loops write
// and nothing needs to model.
class NullRegion final : public MmioHandler {
public:
    std::uint32_t read(std::uint32_t, unsigned) override { return 0; }
    void write(std::uint32_t, std::uint32_t, unsigned) override {}
};

struct FaultRecord {
    std::uint32_t addr;
    unsigned size;
    bool write;
    std::uint64_t count;
};

// Unique (address, size, direction) triples with counts; bounded so a runaway loop cannot eat
// memory. This is the runtime half of the unreached-address report (docs/emitter-design.md).
class FaultLog {
public:
    static constexpr std::size_t kMaxUnique = 4096;
    void record(std::uint32_t addr, unsigned size, bool write);
    std::uint64_t total() const noexcept { return total_; }
    std::vector<FaultRecord> records() const;  // sorted by address
    std::string format() const;
    void clear();

private:
    std::unordered_map<std::uint64_t, FaultRecord> map_;
    std::uint64_t total_ = 0, dropped_ = 0;
};

class DcMemory final : public ::dream::Memory {
public:
    static constexpr std::uint32_t kRamSize = 16u << 20;
    static constexpr std::uint32_t kVramSize = 8u << 20;
    static constexpr std::uint32_t kAramSize = 2u << 20;
    static constexpr std::uint32_t kBiosSize = 2u << 20;
    static constexpr std::uint32_t kFlashSize = 128u << 10;
    static constexpr std::uint32_t kOcramSize = 8u << 10;

    DcMemory();

    std::uint8_t* ram() noexcept { return ram_.get(); }
    std::uint8_t* vram() noexcept { return vram_.get(); }
    // Video memory written by the guest since the last take (dreamcomp): 4 KB pages, offsets in
    // the 64-bit view (the texture cache's addresses). Every guest path into VRAM -- CPU stores,
    // store-queue bursts, the TA texture path, the YUV converter, DMA -- goes through store() or
    // sq_flush(), which mark it. `f(begin, end)` is called once per run of dirty pages.
    template <typename F>
    void take_vram_dirty(F&& f) {
        if (!vram_any_dirty_)
            return;
        vram_any_dirty_ = false;
        constexpr std::uint32_t kPages = kVramSize >> kVramPageBits;
        std::uint32_t run = kPages;
        for (std::uint32_t p = 0; p <= kPages; ++p) {
            const bool dirty =
                p < kPages && ((vram_dirty_[p >> 6] >> (p & 63)) & 1u) != 0;
            if (dirty && run == kPages)
                run = p;
            if (!dirty && run != kPages) {
                f(run << kVramPageBits, p << kVramPageBits);
                run = kPages;
            }
        }
        vram_dirty_.fill(0);
    }
    // Video memory changed by host code rather than the guest (dreamcomp: a port rewriting a
    // texture): marked like a guest store, so the texture cache decodes it again. Offsets in the
    // 64-bit view.
    void mark_vram_written(std::uint32_t offset, std::uint32_t bytes) noexcept {
        if (bytes && offset < kVramSize)
            mark_vram(vram_.get() + offset, bytes);
    }
    std::uint8_t* aram() noexcept { return aram_.get(); }
    std::uint8_t* bios() noexcept { return bios_.get(); }
    std::uint8_t* flash() noexcept { return flash_.get(); }
    FaultLog& faults() noexcept { return faults_; }
    // Called before every device (MMIO) access: the runtime advances the virtual clock to the
    // guest's cycle count here, so a timer or drive status read sees the present rather than the
    // last interrupt poll (Katana's syTmrGetCount busy-waits on TMU0 between polls).
    std::function<void()> on_device_access;
    // Development aid (dreamcomp, DREAM_VTRACE): told of every store-queue burst before it lands.
    std::function<void(std::uint32_t dest, unsigned n, const std::uint32_t* words)> on_sq_burst;
    // Development write watch: stores that touch [watch_lo, watch_hi) call on_watch_write with
    // the guest address and value (the launcher's DREAM_WATCH_WRITE).
    std::uint32_t watch_lo = 1, watch_hi = 0;
    std::function<void(std::uint32_t addr, std::uint32_t value, unsigned size)> on_watch_write;

    // Development aid: a rolling hash of every guest store. Two runs of the same program that
    // agree on this did the same thing, whether one was translated and the other interpreted, so
    // comparing it frame by frame finds where a translated run first goes wrong
    // (docs/differential-harness.md). Off by default, and one predictable branch when on.
    bool hash_writes = false;
    std::uint64_t write_hash = 0, writes_hashed = 0;
    // Once the hashes say which frame diverged, the individual writes in a window around it say
    // which one: [log_from, log_to) are reported with their index, so two runs can be diffed line
    // for line down to the store that differs.
    std::uint64_t log_from = ~0ull, log_to = 0;
    std::function<void(std::uint64_t index, std::uint32_t addr, std::uint64_t value, unsigned size)>
        on_hashed_write;
    // A stored pointer carries the segment the code was running in, and the same guest function
    // reached through P1 and through P2 pushes a different return address on real hardware. A
    // statically translated build cannot reproduce that, and it is not a bug: the runtime masks
    // the segment off every access anyway. Masking the top three bits of a 32-bit value removes
    // the whole class of false difference, at the cost of not seeing a difference that lives only
    // in those bits.
    bool hash_mask_segment = false;

    // A journal of guest stores that can be undone, so the same guest function can be run twice
    // from the same memory: once as translated code and once through the interpreter, and the two
    // compared (docs/differential-harness.md). Device writes cannot be undone and must not be
    // repeated, so one sets `journal_saw_device` and the comparison is abandoned for that call.
    struct WriteRecord {
        std::uint32_t addr;
        std::uint64_t old_value, new_value;
        unsigned size;
    };
    bool journaling = false;
    bool journal_saw_device = false;
    // Store-queue bursts sent to a device (the Tile Accelerator) so far (dreamcomp): a port can
    // read it around a guest call to tell whether that call drew anything.
    std::uint64_t device_bursts = 0;
    // While set, every burst to a device is also appended here: its destination and its 8 words
    // (dreamcomp). A port can send such a burst again with send_burst().
    std::vector<std::uint32_t>* burst_tap = nullptr;
    void send_burst(std::uint32_t dest, const std::uint32_t* words);
    std::vector<WriteRecord> journal;
    // Puts back what the journalled stores overwrote, newest first, and clears the journal.
    void undo_journal();
    // Applies the journal again, oldest first, for putting a rolled-back run back as it was.
    void redo_journal();

    // ---- side run (dreamcomp, 2026-12-24; System::run_aside) ----
    // Between side_begin() and side_end() guest code leaves no trace here. A store to memory of any
    // kind (main, video, sound and on-chip RAM, flash) first keeps a copy of its 4 KB page, and
    // side_end() puts every kept page back; the store queues and the CCN registers are kept whole. No
    // device is written: the write is noted and dropped, and polygons for the Tile Accelerator go to
    // `side_bursts`. A device is read only where `side_read_ok` allows it (a register whose reading
    // changes nothing), without bringing the clock up to date; any other read ends the run
    // (sh4::SideStop). Host code that writes guest memory directly meanwhile calls side_keep() first.
    struct SideNote {
        enum Kind : std::uint8_t { kDeviceWrite, kDeviceRead, kDeviceBurst, kVideo, kSound, kFlash, kRom, kOnChip, kCcn, kNowhere };
        std::uint32_t tag = 0, addr = 0, value = 0;  // who (side_tag), where (memory: the 4 KB page), the last value
        Kind kind = kDeviceWrite;
        std::uint8_t size = 0;
        std::uint64_t count = 0;
        static const char* name(Kind k) noexcept;
    };
    bool side = false;
    std::uint32_t side_tag = 0;               // who runs now, for the notes (set by the port)
    std::vector<std::uint32_t> side_bursts;   // 8 words each, in the order sent
    std::function<bool(std::uint32_t phys)> side_read_ok;
    std::vector<SideNote> side_notes;         // everything tried outside main memory, over all side runs
    std::uint64_t side_notes_lost = 0;        // not written down: the list is full
    std::uint64_t side_stores = 0;            // stores made in side runs
    void side_begin();
    std::uint32_t side_end();                 // puts everything back; how many pages that were
    void side_keep(const void* where, std::uint32_t bytes);
    void note_write(std::uint32_t addr, std::uint64_t value, unsigned size) noexcept {
        constexpr std::uint64_t kPrime = 0x100000001B3ull;
        if (hash_mask_segment && size == 4)
            value &= 0x1FFFFFFFull;
        if (writes_hashed >= log_from && writes_hashed < log_to && on_hashed_write)
            on_hashed_write(writes_hashed, addr, value, size);
        write_hash = (write_hash ^ (addr & 0x1FFFFFFFu)) * kPrime;
        write_hash = (write_hash ^ value) * kPrime;
        write_hash = (write_hash ^ size) * kPrime;
        ++writes_hashed;
    }
    // True when either the hash or the watch is armed, so the cold paths can skip the per-word
    // loop entirely.
    bool tracing_writes() const noexcept {
        return hash_writes || (on_watch_write && watch_lo < watch_hi);
    }
    // Every path that writes guest RAM reports through here, not just DcMemory::store. The hash
    // and the watch were originally wired into the store path alone, which left store-queue
    // bursts invisible to both: a run could differ from another in 32 bytes at a time and the
    // write hash would call the two identical. Anything that memcpys into `t.bytes` must call
    // this (docs/write-coverage.md).
    void note_ram_write(std::uint32_t addr, std::uint64_t value, unsigned size) noexcept {
        if (hash_writes)
            note_write(addr, value, size);
        if ((addr & 0x1FFFFFFFu) >= watch_lo && (addr & 0x1FFFFFFFu) < watch_hi && on_watch_write)
            on_watch_write(addr, static_cast<std::uint32_t>(value), size);
    }

    // Development aid: an access to an address that is in no region at all, called before it is
    // recorded in the fault log. The *first* one is where a run started going wrong; every access
    // after it is the guest following whatever garbage the first one returned, so catching it here
    // rather than reading the fault log afterwards is the difference between seeing the cause and
    // seeing the millionth symptom.
    std::function<void(std::uint32_t addr, unsigned size, bool write)> on_unmapped;

    // Devices. Physical ranges are [lo, hi) within the 512 MB physical space (area 0 registers,
    // area 4 TA FIFO); P4 ranges are virtual addresses at 0xE4000000 and above (on-chip modules).
    void map_mmio(std::uint32_t phys_lo, std::uint32_t phys_hi, MmioHandler* h);
    void map_p4(std::uint32_t lo, std::uint32_t hi, MmioHandler* h);

    // CCN exception registers the interrupt model writes and handlers read back through memory:
    // TRA 0xFF000020, EXPEVT 0xFF000024, INTEVT 0xFF000028.
    std::uint32_t tra = 0, expevt = 0, intevt = 0;

    // Store-queue area control registers (CCN QACR0/1 at 0xFF000038/0xFF00003C); bits 4:2 select
    // the 64 MB area the flushed data lands in.
    void set_qacr(unsigned n, std::uint32_t v) noexcept { qacr_[n & 1] = v & 0x1Cu; }
    std::uint32_t qacr(unsigned n) const noexcept { return qacr_[n & 1]; }

    // Memory interface (the inline RAM fast path is in the base class)
    std::uint8_t read8_slow(std::uint32_t a) override;
    std::uint16_t read16_slow(std::uint32_t a) override;
    std::uint32_t read32_slow(std::uint32_t a) override;
    std::uint64_t read64_slow(std::uint32_t a) override;
    void write8_slow(std::uint32_t a, std::uint8_t v) override;
    void write16_slow(std::uint32_t a, std::uint16_t v) override;
    void write32_slow(std::uint32_t a, std::uint32_t v) override;
    void write64_slow(std::uint32_t a, std::uint64_t v) override;
    // Re-derives `fast_stores`: on unless a development feature must see every store. Call after
    // arming or disarming the write hash, the watch or the journal (set_journaling does).
    void refresh_fast_path() noexcept {
        // DREAM_NO_FASTPATH=1 sends every access down the slow path, for A/B measurements.
        static const bool disabled = [] {
            const char* e = std::getenv("DREAM_NO_FASTPATH");
            return e && *e && *e != '0';
        }();
        fast_ram = disabled ? nullptr : ram_.get();
        fast_stores = fast_ram && !journaling && !side && !hash_writes && !(on_watch_write && watch_lo < watch_hi);
        fast_sq = fast_stores || side ? &sq_[0][0] : nullptr;  // side run: the queues are kept whole
    }
    void set_journaling(bool on) noexcept {
        journaling = on;
        refresh_fast_path();
    }
    void sq_write32(std::uint32_t a, std::uint32_t v) override;
    void sq_flush(std::uint32_t a) override;

    // The 32-bit VRAM view interleaves the two 4 MB banks word by word onto the 64-bit view.
    static std::uint32_t vram_map32(std::uint32_t offset32) noexcept;

    // Save states (state_io.h): all of the console's memory that a game can write, the store queues and the processor's own registers in
    // memory. The settings memory (flash) is not in it, nor are the eight bytes in which the BIOS leaves the console's ID for the game
    // (0x0C000068): they stay the running copy's own. Loading marks all of video memory as written.
    void state(StateIo& s) {
        s.raw(ram_.get(), 0x68);
        s.raw(ram_.get() + 0x70, kRamSize - 0x70);
        s.raw(vram_.get(), kVramSize);
        s.raw(aram_.get(), kAramSize);
        s.raw(ocram_.get(), kOcramSize);
        s(sq_, qacr_, ccn_, tra, expevt, intevt, device_bursts);
        if (s.loading())
            mark_vram(vram_.get(), kVramSize);
    }

private:
    static constexpr std::uint32_t kVramPageBits = 12;
    std::array<std::uint64_t, (8u << 20 >> 12) / 64> vram_dirty_{};
    bool vram_any_dirty_ = false;
    void mark_vram(const std::uint8_t* p, std::uint32_t bytes) noexcept {
        const std::uint8_t* base = vram_.get();
        if (p < base || p >= base + kVramSize)
            return;
        const auto first = static_cast<std::uint32_t>(p - base) >> kVramPageBits;
        const auto last = static_cast<std::uint32_t>(p - base + bytes - 1) >> kVramPageBits;
        for (std::uint32_t q = first; q <= last && q < (kVramSize >> kVramPageBits); ++q)
            vram_dirty_[q >> 6] |= 1ull << (q & 63);
        vram_any_dirty_ = true;
    }
    struct Target {
        enum Kind { kNone, kBytes, kMmio } kind = kNone;
        std::uint8_t* bytes = nullptr;  // kBytes: host pointer to the first byte
        MmioHandler* mmio = nullptr;    // kMmio
        std::uint32_t mmio_addr = 0;    // address handed to the handler
    };
    Target resolve(std::uint32_t a, unsigned size, bool write);
    template <typename T>
    T load(std::uint32_t a);
    template <typename T>
    void store(std::uint32_t a, T v);

    struct Range {
        std::uint32_t lo, hi;
        MmioHandler* h;
    };
    MmioHandler* find(const std::vector<Range>& t, std::uint32_t a) const noexcept;

    // Side run: pages are numbered over main, video, sound RAM, flash, on-chip RAM and ROM.
    static constexpr std::uint32_t kSidePages =
        (kRamSize + kVramSize + kAramSize + kFlashSize + kOcramSize + kBiosSize) >> 12;
    struct SidePage {
        std::uint8_t* at;
        std::uint32_t page;
    };
    std::array<std::uint64_t, (kSidePages + 63) / 64> side_kept_{};
    std::vector<SidePage> side_pages_;
    std::vector<std::uint8_t> side_copy_;
    std::uint32_t side_sq_[2][8]{}, side_qacr_[2]{}, side_ccn_[16]{}, side_tra_ = 0, side_expevt_ = 0, side_intevt_ = 0;
    std::vector<std::uint32_t>* side_tap_ = nullptr;
    void side_page(std::uint32_t page, std::uint8_t* at) {
        std::uint64_t& w = side_kept_[page >> 6];
        const std::uint64_t bit = std::uint64_t{1} << (page & 63u);
        if (!(w & bit)) [[unlikely]] {
            w |= bit;
            side_copy_page(page, at);
        }
    }
    void side_copy_page(std::uint32_t page, std::uint8_t* at);
    void side_note(SideNote::Kind kind, std::uint32_t addr, std::uint32_t value, unsigned size);
    template <typename T>
    void side_store(std::uint32_t a, T v);
    void side_store_other(std::uint32_t a, std::uint64_t v, unsigned size);
    void side_read(std::uint32_t a, std::uint32_t phys, unsigned size);

    std::unique_ptr<std::uint8_t[]> ram_, vram_, aram_, bios_, flash_, ocram_;
    std::vector<Range> phys_mmio_, p4_mmio_;
    std::uint32_t sq_[2][8]{};
    std::uint32_t qacr_[2]{};
    std::uint32_t ccn_[16]{};  // PTEH..QACR1 word registers at 0xFF000000 + 4n (CCR, TRA, EXPEVT,
                               // INTEVT, QACR aliased)
    FaultLog faults_;
};

}  // namespace dream::mem
