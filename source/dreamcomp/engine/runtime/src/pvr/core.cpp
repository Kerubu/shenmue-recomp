#include "dream/runtime/pvr/core.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <cstring>

namespace dream::pvr {

// ---- Ta ----------------------------------------------------------------------------------------

namespace {
inline unsigned para_type(std::uint32_t pcw) {
    return (pcw >> 29) & 7u;
}
inline unsigned list_type(std::uint32_t pcw) {
    return (pcw >> 24) & 7u;
}
inline bool pcw_texture(std::uint32_t pcw) {
    return (pcw >> 3) & 1u;
}
inline bool pcw_offset(std::uint32_t pcw) {
    return (pcw >> 2) & 1u;
}
inline unsigned pcw_col_type(std::uint32_t pcw) {
    return (pcw >> 4) & 3u;
}
inline bool pcw_volume(std::uint32_t pcw) {
    return (pcw >> 6) & 1u;
}
inline bool is_modvol_list(unsigned list) {
    return (list & 1u) != 0;
}
}  // namespace

bool Ta::header_is_64(std::uint32_t pcw) noexcept {
    const unsigned col = pcw_col_type(pcw);
    if (!pcw_volume(pcw))
        return col == 2 && pcw_texture(pcw) && pcw_offset(pcw);  // polygon type 2
    return col == 2;                                             // polygon type 4
}

bool Ta::vertex_is_64(std::uint32_t pcw) noexcept {
    if (!pcw_texture(pcw))
        return false;
    return pcw_col_type(pcw) == 1 || pcw_volume(pcw);  // vertex types 5, 6, 11..14
}

void Ta::reset() noexcept {
    state_ = kNs;
    current_list = 7;
    pending_v64_ = false;
    lists = {};
    stream.clear();
}

void Ta::feed(const std::uint32_t words[8]) {
    ++chunks;
    stream.insert(stream.end(), words, words + 8);
    // Second halves of 64-byte parameters carry no control word.
    switch (state_) {
        case kPlhv32:
            state_ = kPlv32;
            return;
        case kPlhv64:
            state_ = kPlv64;
            return;
        case kPlv64H:
            state_ = kPlv64;
            return;
        case kMlv64H:
            state_ = kMlv64;
            return;
        default:
            break;
    }
    const std::uint32_t pcw = words[0];
    const unsigned type = para_type(pcw);
    switch (type) {
        case kEndOfList: {
            const unsigned list = current_list == 7 ? list_type(pcw) : current_list;
            if (list < 5) {
                ++lists[list].ends;
                if (on_list_end)
                    on_list_end(list);
            }
            current_list = 7;
            state_ = kNs;
            return;
        }
        case kUserTileClip:
        case kObjectListSet:
            if (current_list < 5)
                ++lists[current_list].chunks;
            return;  // 32 bytes, no state change
        case kPolygonOrModVol: {
            if (current_list == 7)
                current_list = list_type(pcw);
            if (current_list < 5)
                ++lists[current_list].chunks;
            if (is_modvol_list(current_list)) {
                if (current_list < 5)
                    ++lists[current_list].modvols;
                state_ = kMlv64;
                return;
            }
            if (current_list < 5)
                ++lists[current_list].polygons;
            const bool v64 = vertex_is_64(pcw);
            if (header_is_64(pcw))
                state_ = v64 ? kPlhv64 : kPlhv32;
            else
                state_ = v64 ? kPlv64 : kPlv32;
            return;
        }
        case kSprite:
            if (current_list == 7)
                current_list = list_type(pcw);
            if (current_list < 5) {
                ++lists[current_list].sprites;
                ++lists[current_list].chunks;
            }
            state_ = kPlv64;  // sprite vertices are 64 bytes
            return;
        case kVertex:
            if (current_list < 5) {
                ++lists[current_list].vertices;
                ++lists[current_list].chunks;
            }
            switch (state_) {
                case kPlv32:
                    return;
                case kPlv64:
                    state_ = kPlv64H;
                    return;
                case kMlv64:
                    state_ = kMlv64H;
                    return;
                default:
                    ++invalid;
                    return;  // vertex outside a list
            }
        default:
            ++invalid;
            return;
    }
}

// ---- Core --------------------------------------------------------------------------------------

Core::Core(sched::Scheduler& sched, holly::Intc& holly, Spg& spg, mem::DcMemory& memory)
    : sched_(sched), holly_(holly), spg_(spg), memory_(memory) {
    render_event_ = sched_.add("pvr-render", [this](std::uint64_t, std::uint64_t) {
        ++renders_done;
        holly_.raise(holly::Irq::RenderDone);
        holly_.raise(holly::Irq::RenderDoneIsp);
        holly_.raise(holly::Irq::RenderDoneVideo);
    });
    ta.on_list_end = [this](unsigned list) {
        static const holly::Irq irqs[5] = {holly::Irq::OpaqueDone, holly::Irq::OpaqueModDone,
                                           holly::Irq::TransDone, holly::Irq::TransModDone,
                                           holly::Irq::PunchThruDone};
        holly_.raise(irqs[list]);
    };
    reset();
}

void Core::reset() {
    regs_.fill(0);
    regs_[kId >> 2] = 0x17FD11DBu;
    regs_[kRevision >> 2] = 0x00000011u;
    regs_[kSoftReset >> 2] = 0x00000007u;
    // Power-on values of the other registers (dreamcomp; Flycast's pvr_regs.cpp Regs_Reset; the
    // SPG ones are Spg's). PT_ALPHA_REF matters: a title that never writes it relies on 0xFF, so
    // punch-through texels with alpha below 1 are dropped. Left at 0, Soulcalibur's HUD digits
    // drew their transparent background as black boxes.
    regs_[0x07C >> 2] = 0x0007DF77u;  // FPU_PARAM_CFG
    regs_[0x080 >> 2] = 0x00000007u;  // HALF_OFFSET
    regs_[0x098 >> 2] = 0x00402000u;  // ISP_FEED_CFG
    regs_[0x0A0 >> 2] = 0x00000020u;  // SDRAM_REFRESH
    regs_[0x0A4 >> 2] = 0x0000001Fu;  // SDRAM_ARB_CFG
    regs_[0x0A8 >> 2] = 0x15F28997u;  // SDRAM_CFG
    regs_[0x0E8 >> 2] = 0x00000108u;  // VO_CONTROL
    regs_[0x0EC >> 2] = 0x0000009Du;  // VO_STARTX
    regs_[0x0F0 >> 2] = 0x00150015u;  // VO_STARTY
    regs_[0x0F4 >> 2] = 0x00000400u;  // SCALER_CTL
    regs_[0x110 >> 2] = 0x00090639u;  // FB_BURSTCTRL
    regs_[0x11C >> 2] = 0x000000FFu;  // PT_ALPHA_REF
    ta.reset();
    kept_.clear();
    list_base_ = 0;
    list_drawn_ = false;
    fifo_fill_ = 0;
    seen_ta_data_ = false;
}

// DREAM_RENDER_LOG=FILE (dreamcomp, diagnostics): one line for every list begun ("L", "C" when it is
// continued) and every render ("R", "K" when it draws a kept list): the words the list had so far, and where it
// lies and goes.
static void render_log(char what, const Core& p, std::size_t words, std::uint64_t vblank) {
    static std::FILE* f = [] {
        const char* e = std::getenv("DREAM_RENDER_LOG");
        return e ? std::fopen(e, "wb") : nullptr;
    }();
    if (!f)
        return;
    std::fprintf(f, "%c %llu words %zu vblank %llu", what, static_cast<unsigned long long>(p.renders), words, static_cast<unsigned long long>(vblank));
    static constexpr struct { const char* name; std::uint32_t at; } kShown[] = {
        {"isp", 0x128}, {"isplim", 0x130}, {"ol", 0x124}, {"ollim", 0x12C}, {"next", 0x164},
        {"clip", 0x13C}, {"alloc", 0x140}, {"param", 0x20}, {"region", 0x2C}, {"w1", 0x60},
        {"w2", 0x64}, {"wctl", 0x48}, {"stride", 0x4C}, {"x", 0x68}, {"y", 0x6C},
        {"scale", 0xF4}, {"r1", 0x50}, {"bg", 0x8C}, {"itp", 0x138}};
    for (const auto& r : kShown) std::fprintf(f, " %s %08x", r.name, p.reg(r.at));
    std::fputc('\n', f);
}

// Two lists lie at the same place when they share the megabyte: PARAM_BASE has no finer bits (Flycast keeps its
// contexts by the same bits of TA_ISP_BASE).
static constexpr std::uint32_t kListPlace = 0x00F00000u;

void Core::keep_list() {
    if (ta.stream.empty() || list_drawn_ || ta.current_list != 7)
        return;
    take_kept(list_base_, nullptr);
    if (kept_.size() >= 4)
        kept_.erase(kept_.begin());
    kept_.push_back({list_base_, std::move(ta.stream)});
    ta.stream.clear();
}

bool Core::take_kept(std::uint32_t base, std::vector<std::uint32_t>* out) {
    for (auto it = kept_.begin(); it != kept_.end(); ++it)
        if (((it->base ^ base) & kListPlace) == 0) {
            if (out)
                *out = std::move(it->words);
            kept_.erase(it);
            return true;
        }
    return false;
}

void Core::feed(const std::uint32_t* words) {
    if (!kept_.empty() && ta.stream.empty())
        take_kept(list_base_, nullptr);  // overwritten from here on
    ta.feed(words);
}

void Core::start_render() {
    ++renders;
    // DREAM_LISTS_NOT_KEPT=1 (testing, dreamcomp): a new list init forgets the finished list, as before.
    static const bool keep = std::getenv("DREAM_LISTS_NOT_KEPT") == nullptr;
    std::vector<std::uint32_t> kept;
    const bool late = keep && keep_lists && ta.stream.empty() && take_kept(regs_[kParamBase >> 2], &kept);
    if (late)
        ++kept_drawn;
    if (!ta.stream.empty())
        list_drawn_ = true;
    render_log(late ? 'K' : 'R', *this, late ? kept.size() : ta.stream.size(), spg_.frames());
    if (on_render)
        on_render(late ? kept : ta.stream);
    // The time is counted by the words since the last init, kept list or not: recorded sessions depend on it.
    const std::uint64_t cycles = render_base_cycles + render_cycles_per_word * ta.stream.size();
    sched_.request(render_event_, cycles);
}

std::uint32_t Core::read(std::uint32_t addr, unsigned) {
    if (addr >= kRegBase && addr < kRegEnd) {
        const std::uint32_t off = addr - kRegBase;
        if (off >= Spg::kRegLo - kRegBase && off < Spg::kRegHi - kRegBase)
            return spg_.read(addr, 4);
        if (addr == Spg::kStatus)
            return spg_.read(addr, 4);
        return regs_[off >> 2];
    }
    return 0;  // the FIFO paths are write-only
}

void Core::fifo_word(std::uint32_t addr, std::uint32_t value) {
    // Individual 32-bit writes assemble a 32-byte chunk in address order.
    fifo_buf_[(addr >> 2) & 7u] = value;
    if (((addr >> 2) & 7u) == 7u) {
        if (!seen_ta_data_) {
            seen_ta_data_ = true;
            if (on_first_ta_data)
                on_first_ta_data();
        }
        feed(fifo_buf_);
        regs_[kTaItpCurrent >> 2] += 32;
    }
}

void Core::write_burst(std::uint32_t addr, const std::uint32_t* words) {
    if (addr >= kFifoBase && addr < kYuvBase) {
        if (!seen_ta_data_) {
            seen_ta_data_ = true;
            if (on_first_ta_data)
                on_first_ta_data();
        }
        feed(words);
        regs_[kTaItpCurrent >> 2] += 32;
        return;
    }
    for (unsigned i = 0; i < 8; ++i) write(addr + 4 * i, words[i], 4);
}

// The converter takes 4:2:0 macroblocks as a byte stream: 64 bytes of U (8x8), then 64 of V, then
// 256 of Y as four 8x8 blocks in the order top-left, top-right, bottom-left, bottom-right. Each
// macroblock covers 16x16 pixels and becomes 4:2:2 texels, two pixels to a 32-bit word, written at
// TA_YUV_TEX_BASE into the 64-bit view of texture memory as the texture path above does.
void Core::yuv_word(std::uint32_t value) {
    ++yuv_words;
    for (unsigned b = 0; b < 4; ++b) {
        if (yuv_fill_ >= yuv_mb_.size())
            break;
        yuv_mb_[yuv_fill_++] = static_cast<std::uint8_t>(value >> (8 * b));
    }
    if (yuv_fill_ < yuv_mb_.size())
        return;
    yuv_fill_ = 0;
    yuv_macroblock();
}

void Core::yuv_macroblock() {
    const std::uint32_t ctrl = regs_[kTaYuvTexCtrl >> 2];
    const std::uint32_t mbs_x = (ctrl & 0x3Fu) + 1;  // texture width in macroblocks
    const std::uint32_t mbs_y = ((ctrl >> 8) & 0x3Fu) + 1;
    const std::uint32_t base = regs_[kTaYuvTexBase >> 2] & 0x00FFFFF8u;
    const std::uint32_t pitch = mbs_x * 16 * 2;  // bytes per output row
    const std::uint32_t mbx = yuv_index_ % mbs_x;
    const std::uint32_t mby = (yuv_index_ / mbs_x) % mbs_y;

    const std::uint8_t* u = yuv_mb_.data();
    const std::uint8_t* v = u + 64;
    const std::uint8_t* y = v + 64;
    // Y sample at (x, row) within the macroblock, picking the right 8x8 block.
    const auto luma = [y](unsigned x, unsigned row) -> std::uint32_t {
        const unsigned block = (row >= 8 ? 2u : 0u) + (x >= 8 ? 1u : 0u);
        return y[block * 64 + (row & 7u) * 8 + (x & 7u)];
    };

    for (unsigned row = 0; row < 16; ++row) {
        for (unsigned x = 0; x < 16; x += 2) {
            const unsigned c = (row >> 1) * 8 + (x >> 1);  // chroma is half resolution both ways
            const std::uint32_t word = static_cast<std::uint32_t>(u[c]) | (luma(x, row) << 8) |
                                       (static_cast<std::uint32_t>(v[c]) << 16) |
                                       (luma(x + 1, row) << 24);
            const std::uint32_t off = base + (mby * 16 + row) * pitch + (mbx * 16 + x) * 2;
            memory_.write32(0x04000000u | (off & 0x00FFFFFCu), word);
            ++texture_words;
        }
    }

    if (++yuv_index_ >= mbs_x * mbs_y)
        yuv_index_ = 0;  // the guest reprograms base/ctrl per frame; wrap rather than run off
    regs_[kTaYuvTexCnt >> 2] = yuv_index_;
}

void Core::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    if (addr >= kFifoBase && addr < kYuvBase) {
        fifo_word(addr, value);
        return;
    }
    if (addr >= kYuvBase && addr < kTexBase) {  // YUV converter input
        yuv_word(value);
        return;
    }
    if (addr >= kTexBase && addr < kFifoEnd) {  // texture path: lands in the 64-bit VRAM view
        ++texture_words;
        memory_.write32(0x04000000u | (addr & 0x00FFFFFCu), value);
        return;
    }
    if (addr < kRegBase || addr >= kRegEnd)
        return;
    const std::uint32_t off = addr - kRegBase;
    {
        // DREAM_PVR_WATCH=11C,108 (dreamcomp): log writes to these register offsets (hex, from
        // 0x005F8000) with the value and the write count, to find who sets a register and when.
        static const std::vector<std::uint32_t> watch = [] {
            std::vector<std::uint32_t> w;
            if (const char* e = std::getenv("DREAM_PVR_WATCH"))
                for (const char* q = e; *q;) {
                    char* end = nullptr;
                    const unsigned long v = std::strtoul(q, &end, 16);
                    if (end == q)
                        break;
                    w.push_back(static_cast<std::uint32_t>(v));
                    q = *end ? end + 1 : end;
                }
            return w;
        }();
        // DREAM_PVR_WATCH_MAX=N (dreamcomp): log up to N writes instead of 2000.
        static const std::uint64_t watch_max = [] {
            const char* e = std::getenv("DREAM_PVR_WATCH_MAX");
            return e ? std::strtoull(e, nullptr, 10) : 2000ull;
        }();
        static std::uint64_t watch_count = 0;
        if (!watch.empty() && std::find(watch.begin(), watch.end(), off) != watch.end() &&
            ++watch_count <= watch_max)
            std::fprintf(stderr, "pvr watch: +%03X <- %08X (size %u, renders %llu)\n", off, value,
                         size, static_cast<unsigned long long>(renders));
    }
    if ((off >= Spg::kRegLo - kRegBase && off < Spg::kRegHi - kRegBase) || addr == Spg::kStatus) {
        spg_.write(addr, value, size);
        return;
    }
    switch (off) {
        case kId:
        case kRevision:
        case kTaYuvTexCnt:
            return;  // read-only
        case kTaYuvTexBase:
        case kTaYuvTexCtrl:
            // A new destination or geometry starts a new texture: drop any partial macroblock and
            // begin again at the top left, as the hardware does when the guest reprograms these.
            regs_[off >> 2] = value;
            yuv_fill_ = 0;
            yuv_index_ = 0;
            regs_[kTaYuvTexCnt >> 2] = 0;
            return;
        case kStartRender:
            start_render();
            return;
        case kTaListInit:
            if (value >> 31) {
                ++list_inits;
                render_log('L', *this, ta.stream.size(), spg_.frames());
                keep_list();
                ta.reset();
                list_base_ = regs_[kTaIspBase >> 2];
                list_drawn_ = false;
                regs_[kTaNextOpb >> 2] = regs_[kTaNextOpbInit >> 2];
                regs_[kTaItpCurrent >> 2] = regs_[kTaIspBase >> 2];
            }
            return;
        case kTaListCont:
            render_log('C', *this, ta.stream.size(), spg_.frames());
            ta.reset();
            return;
        case kSoftReset:
            regs_[off >> 2] = value;
            if (value & 1u)
                ta.reset();
            return;
        case kFbRCtrl: {
            const bool changed = ((regs_[off >> 2] ^ value) >> 23) & 1u;
            regs_[off >> 2] = value;
            if (changed)
                spg_.set_vclk_div((value >> 23) & 1u);
            return;
        }
        case kFbRSof1:
            regs_[off >> 2] = value & 0x00FFFFFCu;
            ++frame_swaps;
            return;
        case kFbRSof2:
            regs_[off >> 2] = value & 0x00FFFFFCu;
            return;
        case kFbWSof1:
        case kFbWSof2:
            regs_[off >> 2] = value & 0x01FFFFFCu;
            return;
        default:
            regs_[off >> 2] = value;
            return;
    }
}

}  // namespace dream::pvr
