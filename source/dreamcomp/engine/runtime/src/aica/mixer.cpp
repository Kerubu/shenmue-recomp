#include <array>
// AICA channels, DSP and final mix; see mixer.h. Follows Flycast's sgc_if.cpp / dsp_interp.cpp
// closely (GPL-2.0, ADR 1) so behaviour can be compared line by line; the differences are the
// fixed tables (mixer_tables.inc), no CDDA/MIDI/VMU-beep inputs, and members instead of globals.
#include "dream/runtime/aica/mixer.h"

#include <atomic>
#include <string_view>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dream::aica {

namespace {
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u8 = std::uint8_t;
using s8 = std::int8_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;
using SampleType = Mixer::SampleType;

#include "mixer_tables.inc"

constexpr u32 kAramMask = 0x1FFFFFu;
constexpr int kEgStepBits = 16;
constexpr int kAegAttackShift = 16;
constexpr u32 kRandFactor = 0x41c64e6du, kRandTerm = 0x3039u;

// DREAM_AICA_ATTACK=linear (testing, dreamcomp; off unless set): the attack falls linearly in
// attenuation (dB) instead of exponentially, over the same time the exponential curve takes from
// the key-on value 0x280 to 0, as MAME's AICA does (volume += AR per sample). For A/B clips of
// note onsets against the hardware.
const u32* aeg_attack_linear_steps() {
    static const auto table = [] {
        struct T { u32 v[64]; } t{};
        for (int r = 0; r < 64; ++r) {
            const u32 ar = kAegAttackSps[r];
            if (ar == 0)
                continue;
            s64 v = static_cast<s64>(0x280) << kEgStepBits;
            u64 n = 0;
            while ((v >> kEgStepBits) > 0) {
                v -= static_cast<s64>(((static_cast<u64>(static_cast<u32>(v)) << kAegAttackShift) / ar) + 1);
                ++n;
            }
            const u64 total = static_cast<u64>(0x280) << kEgStepBits;
            t.v[r] = static_cast<u32>(std::max<u64>(1, (total + n - 1) / std::max<u64>(1, n)));
        }
        return t;
    }();
    return table.v;
}
bool aeg_attack_linear() {
    static const bool on = [] {
        const char* e = std::getenv("DREAM_AICA_ATTACK");
        return e && std::strcmp(e, "linear") == 0;
    }();
    return on;
}

// 255 -> mute. Converts send levels (DISDL, IMXL, EFSDL) to TL-compatible attenuations.
constexpr u32 kSendLevel[16] = {255,    14 << 3, 13 << 3, 12 << 3, 11 << 3, 10 << 3,
                                9 << 3, 8 << 3,  7 << 3,  6 << 3,  5 << 3,  4 << 3,
                                3 << 3, 2 << 3,  1 << 3,  0 << 3};
// x.8 and x.3 fixed point ADPCM tables
constexpr s32 kAdpcmQs[8] = {0x0e6, 0x0e6, 0x0e6, 0x0e6, 0x133, 0x199, 0x200, 0x266};
constexpr s32 kAdpcmScale[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15};
constexpr s32 kQTable[32] = {2048,  1536,  1024,  512,   0,     -256,  -512,  -768,
                             -1024, -1280, -1536, -1792, -2048, -2176, -2304, -2432,
                             -2560, -2688, -2816, -2944, -3072, -3136, -3200, -3264,
                             -3328, -3392, -3456, -3520, -3584, -3648, -3712, -3776};

template <typename T>
T fp_mul(T a, T b, int bits) {
    return static_cast<T>((a * b) >> bits);
}

void volume_pan(SampleType value, u32 vol, u32 pan, SampleType& outl, SampleType& outr) {
    const SampleType temp = fp_mul(value, kVolumeLut[vol & 15], 15);
    const SampleType sc = fp_mul(temp, kVolumeLut[0xF - (pan & 0xF)], 15);
    if (pan & 0x10) {
        outl += temp;
        outr += sc;
    } else {
        outl += sc;
        outr += temp;
    }
}

// Register images. All registers are 16 bits on 32-bit slots; bit fields are allocated from the
// least significant bit on every compiler that builds this project, as in Flycast.
#pragma pack(push, 1)
struct ChannelRegs {
    u32 SA_hi : 7, PCMS : 2, LPCTL : 1, SSCTL : 1, : 3, KYONB : 1, KYONEX : 1, : 16;  // +00
    u32 SA_low : 16, : 16;                                                            // +04
    u32 LSA : 16, : 16;                                                               // +08
    u32 LEA : 16, : 16;                                                               // +0C
    u32 AR : 5, : 1, D1R : 5, D2R : 5, : 16;                                          // +10
    u32 RR : 5, DL : 5, KRS : 4, LPSLNK : 1, : 1, : 16;                               // +14
    u32 FNS : 10, : 1, OCT : 4, : 1, : 16;                                            // +18
    u32 ALFOS : 3, ALFOWS : 2, PLFOS : 3, PLFOWS : 2, LFOF : 5, LFORE : 1, : 16;      // +1C
    u32 ISEL : 4, IMXL : 4, : 8, : 16;                                                // +20
    u32 DIPAN : 5, : 3, DISDL : 4, : 4, : 16;                                         // +24
    u32 Q : 5, LPOFF : 1, VOFF : 1, : 1, TL : 8, : 16;                                // +28
    u32 FLV0 : 13, : 3, : 16;                                                         // +2C
    u32 FLV1 : 13, : 3, : 16;                                                         // +30
    u32 FLV2 : 13, : 3, : 16;                                                         // +34
    u32 FLV3 : 13, : 3, : 16;                                                         // +38
    u32 FLV4 : 13, : 3, : 16;                                                         // +3C
    u32 FD1R : 5, : 3, FAR : 5, : 3, : 16;                                            // +40
    u32 FRR : 5, : 3, FD2R : 5, : 3, : 16;                                            // +44
};
static_assert(sizeof(ChannelRegs) == 0x48, "channel register image");

struct CommonRegs {
    u32 MVOL : 4, VER : 4, DAC18B : 1, MEM8MB : 1, : 5, Mono : 1, : 16;               // +00
    u32 RBP : 12, : 1, RBL : 2, TESTB0 : 1, : 16;                                     // +04
    u32 MIBUF : 8, MIEMP : 1, MIFUL : 1, MIOVF : 1, MOEMP : 1, MOFUL : 1, : 3, : 16;  // +08
    u32 MOBUF : 8, MSLC : 6, AFSEL : 1, : 1, : 16;                                    // +0C
    u32 EG : 13, SGC : 2, LP : 1, : 16;                                               // +10
    u32 CA : 16, : 16;                                                                // +14
};
static_assert(sizeof(CommonRegs) == 0x18, "common register image");

struct DspOutVol {
    u32 EFPAN : 5, : 3, EFSDL : 4, : 4, : 16;
};
static_assert(sizeof(DspOutVol) == 4, "dsp out vol image");

struct DspData {
    u32 COEF[128];      // +0x000 15:3
    u32 MADRS[64];      // +0x200 15:0
    u8 pad0[0x100];     // +0x300
    u32 MPRO[128 * 4];  // +0x400 15:0
    u8 pad1[0x400];     // +0xC00
    struct Pair {
        u32 l, h;
    } TEMP[128];    // +0x1000
    Pair MEMS[32];  // +0x1400
    Pair MIXS[16];  // +0x1500
    u32 EFREG[16];  // +0x1580 15:0
    u32 EXTS[2];    // +0x15C0 15:0
};
static_assert(sizeof(DspData) == 0x15C8, "dsp data image");
#pragma pack(pop)

SampleType decode_adpcm(u32 sample, s32 prev, s32& quant) {
    const s32 sign = 1 - 2 * static_cast<s32>(sample / 8);
    const u32 data = sample & 7;
    SampleType rv = (quant * kAdpcmScale[data]) >> 3;
    if (rv > 0x7FFF)
        rv = 0x7FFF;
    rv = sign * rv + prev;
    quant = (quant * kAdpcmQs[data]) >> 8;
    quant = std::clamp(quant, 127, 24576);
    return std::clamp(rv, -32768, 32767);
}

// DSP float format (Audio Overload SDK)
u16 dsp_pack(s32 val) {
    const int sign = (val >> 23) & 1;
    u32 temp = (static_cast<u32>(val) ^ (static_cast<u32>(val) << 1)) & 0xFFFFFFu;
    int exponent = 0;
    for (int k = 0; k < 12; k++) {
        if (temp & 0x800000u)
            break;
        temp <<= 1;
        exponent += 1;
    }
    u32 uval = static_cast<u32>(val);
    if (exponent < 12)
        uval <<= exponent;
    else
        uval <<= 11;
    uval = (uval >> 11) & 0x7FFu;
    uval |= static_cast<u32>(sign) << 15;
    uval |= static_cast<u32>(exponent) << 11;
    return static_cast<u16>(uval);
}

// DREAM_AICA_PROBE="FIRST,COUNT[,FILE]" (dreamcomp): for output samples FIRST.. (0-based, the
// same index as the --wav file's frames), write every playing channel's contribution and the
// DSP's to FILE (default aica_probe.txt). Finds which voice makes a click (tools/audio_check.py).
struct Probe {
    u64 first = 0, count = 0;
    std::FILE* f = nullptr;
    Probe() {
        const char* e = std::getenv("DREAM_AICA_PROBE");
        if (!e || !*e)
            return;
        char path[260] = "aica_probe.txt";
        unsigned long long a = 0, b = 0;
        if (std::sscanf(e, "%llu,%llu,%259s", &a, &b, path) >= 2) {
            first = a;
            count = b;
            f = std::fopen(path, "w");
        }
    }
    bool on(u64 sample) const noexcept { return f && sample >= first && sample < first + count; }
};
// DREAM_AICA_VOICES=FILE (testing, dreamcomp): one line for every voice when it ends (or starts anew): the output sample it began at and how
// long it played, its channel, the sample's address in sound memory, format, loop, length, pitch, the levels the sound driver gave it (TL at
// the start, lowest, highest; direct level and pan; effect send and the DSP input it goes to), its filter, and how loud it came out: the loudest
// hundredth of a second (root of the mean square) and the mean of its direct part, left and right, and of what it sends to the effect.
std::FILE* voices_file() {
    static std::FILE* const f = [] {
        const char* e = std::getenv("DREAM_AICA_VOICES");
        std::FILE* o = e && *e ? std::fopen(e, "w") : nullptr;
        if (o)
            std::fputs("# start samples ch SA fmt loop LEA oct fns | TL first low high | DISDL DIPAN IMXL ISEL | VOFF LPOFF Q FLV0..4 | "
                       "AR D1R D2R DL RR | loudest 10 ms L R send | mean L R send | before the filter: loudest 10 ms, mean | "
                       "at the start: LPOFF Q FLV0 FLV1 FLV2 FLV3 FLV4 FAR FD1R FD2R FRR KRS, the filter at the end\n", o);
        return o;
    }();
    return f;
}
struct VoiceLog {
    static constexpr unsigned kBlock = 441;
    bool open = false;
    u64 from = 0, n = 0;
    u32 sa = 0, tl0 = 0, tl_low = 255, tl_high = 0;
    double sum[3] = {}, block[3] = {}, most[3] = {};
    double raw_sum = 0, raw_block = 0, raw_most = 0;
    u32 regs[12] = {};
    void start(u64 at, u32 address, u32 tl) {
        *this = {};
        open = true, from = at, sa = address, tl0 = tl;
    }
    void raw(int v) {
        raw_sum += double(v) * v, raw_block += double(v) * v;
        if ((n + 1) % kBlock == 0)
            raw_most = std::max(raw_most, raw_block), raw_block = 0;
    }
    void add(int l, int r, int d, u32 tl) {
        const double v[3] = {double(l) * l, double(r) * r, double(d) * d};
        tl_low = std::min(tl_low, tl), tl_high = std::max(tl_high, tl);
        for (int i = 0; i < 3; ++i) sum[i] += v[i], block[i] += v[i];
        if (++n % kBlock == 0)
            for (int i = 0; i < 3; ++i) most[i] = std::max(most[i], block[i]), block[i] = 0;
    }
};
std::atomic<float> g_sample_smoothing{0.0f};  // set_sample_smoothing
std::atomic<int> g_dsp_input_shift{-1};       // set_dsp_input_shift (-1: engine default 15)
std::atomic<int> g_yam_filter_set{-1};        // set_channel_filter (-1: Flycast filter)
std::array<std::atomic<std::uint64_t>, 8> g_filter_other{};  // set_channel_filter_exceptions: lo | hi << 32 (0: unused)
std::atomic<std::uint32_t> g_mute_lo{0}, g_mute_hi{0};  // set_muted_sample_range (empty: none)
// DREAM_AICA_MUTE=ADDR,... (testing, dreamcomp): voices that play a sample beginning at one of these addresses (hex) are silent, dry and
// effect send; everything else runs on unchanged, so the difference of two sound files is these sounds alone.
bool muted_for_test(std::uint32_t sa) {
    static const std::vector<std::uint32_t> list = [] {
        std::vector<std::uint32_t> l;
        const char* e = std::getenv("DREAM_AICA_MUTE");
        for (unsigned v = 0, n = 0; e && *e && std::sscanf(e, "%x%n", &v, &n) == 1; e += n + (e[n] == ',')) l.push_back(v);
        return l;
    }();
    return std::find(list.begin(), list.end(), sa) != list.end();
}
std::atomic<int> g_efpan_set[16] = {-1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1};  // set_effect_output_pan

// DREAM_AICA_EFPAN=I:PP,... (testing, dreamcomp, 2026-12-22): use pan PP (hex) for DSP output I
// instead of the register, e.g. "0:1F,1:0F" applies a song bank's own stereo reverb pans.
const std::array<int, 16>& efpan_force() {
    static const std::array<int, 16> table = [] {
        std::array<int, 16> t;
        t.fill(-1);
        if (const char* e = std::getenv("DREAM_AICA_EFPAN")) {
            unsigned i = 0, v = 0;
            int n = 0;
            while (std::sscanf(e, "%u:%x%n", &i, &v, &n) == 2) {
                if (i < 16)
                    t[i] = static_cast<int>(v & 0x1F);
                e += n;
                if (*e != ',')
                    break;
                ++e;
            }
        }
        return t;
    }();
    return table;
}

// DREAM_AICA_FILTER=yam (testing, dreamcomp, 2026-12-22): per-channel low-pass as Highly
// Theoretical's yam.c computes it (13-bit level split 5/8, f = (m << 4) >> (31 - e) on a 0x2000
// scale, resonance from its Q table, y = (f*x + (0x2000 - f + q)*y1 - q*y2) >> 13, on whenever
// LPOFF is clear). Default: Flycast's filter. Off unless set.
// other: the voice plays a sample of set_channel_filter_exceptions.
bool yam_filter(bool other) {
    static const int env = [] {
        const char* e = std::getenv("DREAM_AICA_FILTER");
        return e ? (std::string_view(e) == "yam" ? 1 : 0) : -1;
    }();
    return env >= 0 ? env == 1 : (g_yam_filter_set.load(std::memory_order_relaxed) == 1) != other;
}
constexpr int kYamQ[32] = {0x0E00, 0x0E80, 0x0F00, 0x0F80, 0x1000, 0x1080, 0x1100, 0x1180,
                           0x1200, 0x1280, 0x1300, 0x1280, 0x1400, 0x1480, 0x1500, 0x1580,
                           0x1600, 0x1680, 0x1700, 0x1780, 0x1800, 0x1880, 0x1900, 0x1980,
                           0x1A00, 0x1A80, 0x1B00, 0x1B80, 0x1C00, 0x1D00, 0x1E00, 0x1F00};

Probe& probe() {
    static Probe p;
    return p;
}

s32 dsp_unpack(u16 val) {
    const int sign = (val >> 15) & 1;
    int exponent = (val >> 11) & 0xF;
    const int mantissa = val & 0x7FF;
    u32 uval = static_cast<u32>(mantissa) << 11;
    uval |= static_cast<u32>(sign) << 22;
    if (exponent > 11)
        exponent = 11;
    else
        uval ^= 1u << 22;
    uval |= static_cast<u32>(sign) << 23;
    s32 r = static_cast<s32>(uval << 8);
    r >>= 8;
    r >>= exponent;
    return r;
}
}  // namespace

// ---- Channel -----------------------------------------------------------------------------------

struct Mixer::Channel {
    Mixer* mixer = nullptr;
    ChannelRegs* ccd = nullptr;
    int number = 0;
    u32 SA = 0, CA = 0;
    Fp22_10 step{};
    u32 update_rate = 0;
    SampleType s0 = 0, s1 = 0;
    float smooth1 = 0.0f, smooth2 = 0.0f;  // DREAM_AICA_SMOOTH (testing)
    struct {
        u32 LSA = 0, LEA = 0;
        u8 looped = 0;
    } loop;
    struct {
        s32 last_quant = 127, loopstart_quant = 0;
        SampleType loopstart_prev_sample = 0;
        bool in_loop = false;
    } adpcm;
    u32 noise_state = 0;
    struct {
        u32 DLAtt = 0, DRAtt = 0, DSPAtt = 0;
        SampleType* DSPOut = nullptr;
    } VolMix;
    struct {
        s32 val = 0;
        EgState state = kAttack;
        u32 AttackRate = 0, Decay1Rate = 0, Decay2Value = 0, Decay2Rate = 0, ReleaseRate = 0;
        u32 AttackLinear = 0;  // DREAM_AICA_ATTACK=linear: step per sample
        s32 value() const noexcept { return val >> kEgStepBits; }
        void set(u32 v) noexcept { val = static_cast<s32>(v << kEgStepBits); }
    } AEG;
    struct {
        u32 value = 0;
        EgState state = kAttack;
        SampleType prev1 = 0, prev2 = 0;
        s32 fractSave = 0, q = 0;
        u32 AttackRate = 0, Decay1Rate = 0, Decay2Rate = 0, ReleaseRate = 0;
        bool active = false;
        u32 get() const noexcept { return value >> kEgStepBits; }
        void set(u32 v) noexcept { value = v << kEgStepBits; }
    } FEG;
    struct Lfo {
        u32 counter = 0, start_value = 0;
        u8 state = 0, alfo = 0, alfo_shft = 8;
        Fp22_10 plfo_step{};
        const int* plfo_scale = kPlfoScales[0];
        LfoType alfoType = kSawtooth, plfoType = kSawtooth;
        void calc_alfo() noexcept {
            u32 rv = 0;
            switch (alfoType) {
                case kSawtooth:
                    rv = state;
                    break;
                case kSquare:
                    rv = (state & 0x80) ? 255 : 0;
                    break;
                case kTriangle:
                    rv = ((state & 0x7f) ^ ((state & 0x80) ? 0x7F : 0)) << 1;
                    break;
                case kRandom:
                    rv = (state * kRandFactor + kRandTerm) & 0xff;
                    break;
            }
            alfo = static_cast<u8>(rv >> alfo_shft);
        }
        void calc_plfo() noexcept {
            u32 rv = 0;
            switch (plfoType) {
                case kSawtooth:
                    rv = state;
                    break;
                case kSquare:
                    rv = (state & 0x80) ? 0xff : 0;
                    break;
                case kTriangle:
                    rv = ((state & 0x7f) ^ ((state & 0x80) ? 0x7F : 0)) << 1;
                    break;
                case kRandom:
                    rv = (state * kRandFactor + kRandTerm) & 0xff;
                    break;
            }
            plfo_step.full = static_cast<u32>(plfo_scale[static_cast<u8>(rv)]);
        }
        void step_lfo() noexcept {
            counter--;
            if (counter == 0) {
                state++;
                counter = start_value;
                calc_alfo();
                calc_plfo();
            } else {
                // Random a/plfo does not depend on the frequency (LFOF)
                if (alfoType == kRandom)
                    calc_alfo();
                if (plfoType == kRandom)
                    calc_plfo();
            }
        }
        void reset() noexcept {
            state = 0;
            counter = start_value;
            calc_alfo();
            calc_plfo();
        }
    } lfo;
    bool enabled = false;
    bool other_filter = false;  // this voice's sample is one of set_channel_filter_exceptions
    bool test_muted = false;    // DREAM_AICA_MUTE
    bool quiet = false;

    // ---- streaming ----
    template <PcmsType PCMS>
    SampleType read_sample(u32 addr) const noexcept {
        const u8* ram = mixer->aram_;
        if (PCMS == kPcm16) {
            s16 v;
            std::memcpy(&v, ram + (addr & kAramMask & ~1u), 2);
            return v;
        }
        return static_cast<s8>(ram[addr & kAramMask]) << 8;
    }
    u8 read_nibble_byte(u32 addr) const noexcept { return mixer->aram_[addr & kAramMask]; }

    template <PcmsType PCMS, bool Last>
    void step_decode_sample(u32 ca) {
        // Only the ADPCM formats need the intermediate steps of a run; the others decode once, at
        // the end. `if constexpr` with an `else` discards the body entirely for those
        // instantiations: an early `return` would leave it compiled but unreachable, which MSVC
        // rejects under /W4 /WX.
        if constexpr (!Last && (PCMS == kPcm16 || PCMS == kPcm8 || PCMS == kNoise)) {
            (void)ca;
        } else {
            u32 next_addr = ca + 1;
            // ADPCM long-stream mode ends on a 4-sample boundary (Flycast's alignedLEA).
            const u32 lea = PCMS == kAdpcmStream ? ((loop.LEA + 3) & ~3u) : loop.LEA;
            if (next_addr >= lea && lea > loop.LSA)
                next_addr = loop.LSA;
            // `switch (PCMS)` on a template constant leaves every other arm as dead code, which
            // MSVC rejects under /W4 /WX; `if constexpr` says the same thing and compiles only the
            // arm in use.
            SampleType ns0 = 0, ns1 = 0;
            if constexpr (PCMS == kNoise) {
                noise_state = noise_state * kRandFactor + kRandTerm;
                ns0 = static_cast<s32>(noise_state) >> 16;
                noise_state = noise_state * kRandFactor + kRandTerm;
                ns1 = static_cast<s32>(noise_state) >> 16;
            } else if constexpr (PCMS == kPcm16) {
                ns0 = read_sample<kPcm16>(SA + ca * 2);
                ns1 = read_sample<kPcm16>(SA + next_addr * 2);
            } else if constexpr (PCMS == kPcm8) {
                ns0 = read_sample<kPcm8>(SA + ca);
                ns1 = read_sample<kPcm8>(SA + next_addr);
            } else {  // kAdpcm and kAdpcmStream
                u8 ad1 = read_nibble_byte(SA + (ca >> 1));
                u8 ad2 = read_nibble_byte(SA + (next_addr >> 1));
                ad1 = static_cast<u8>((ad1 >> ((ca & 1) * 4)) & 0xF);
                ad2 = static_cast<u8>((ad2 >> ((next_addr & 1) * 4)) & 0xF);
                s32 q = adpcm.last_quant;
                if constexpr (PCMS == kAdpcm) {
                    if (ca == loop.LSA) {
                        if (!adpcm.in_loop) {
                            adpcm.in_loop = true;
                            adpcm.loopstart_quant = q;
                            adpcm.loopstart_prev_sample = s0;
                        } else {
                            q = adpcm.loopstart_quant;
                            s0 = adpcm.loopstart_prev_sample;
                        }
                    }
                }
                ns0 = decode_adpcm(ad1, s0, q);
                adpcm.last_quant = q;
                if constexpr (Last) {
                    SampleType prev = ns0;
                    if constexpr (PCMS == kAdpcm) {
                        if (next_addr == loop.LSA && adpcm.in_loop) {
                            q = adpcm.loopstart_quant;
                            prev = adpcm.loopstart_prev_sample;
                        }
                    }
                    ns1 = decode_adpcm(ad2, prev, q);
                } else {
                    ns1 = 0;
                }
            }
            s0 = ns0;
            s1 = ns1;
        }
    }

    template <PcmsType PCMS, bool LPCTL, bool LPSLNK>
    void stream_step() {
        step.full += fp_mul(update_rate, lfo.plfo_step.full, 10);
        Fp22_10 sp = step;
        step.p.ip = 0;
        while (sp.p.ip > 0) {
            sp.p.ip--;
            u32 ca = CA + 1;
            // LEA/LSA are meant to be 4-sample aligned in stream mode: the end is the aligned LEA.
            const u32 lea = PCMS == kAdpcmStream ? ((loop.LEA + 3) & ~3u) : loop.LEA;
            if constexpr (LPSLNK) {
                if (AEG.state == kAttack && ca >= loop.LSA)
                    set_aeg_state(kDecay1);
            }
            if (ca >= lea) {
                if (loop.LSA > lea) {
                    // LSA > LEA: play on until LSA, then reset CA and stop, looping or not.
                    if (ca >= loop.LSA) {
                        loop.looped = 1;
                        ca = 0;
                        disable();
                    }
                } else {
                    loop.looped = 1;
                    if constexpr (!LPCTL) {
                        ca = 0;
                        disable();
                    } else {
                        ca = loop.LSA;
                    }
                }
            }
            CA = ca;
            if (sp.p.ip == 0)
                step_decode_sample<PCMS, true>(ca);
            else
                step_decode_sample<PCMS, false>(ca);
        }
    }

    using StepFn = void (Channel::*)();
    StepFn step_stream = nullptr, step_stream_initial = nullptr;

    template <PcmsType PCMS>
    void step_decode_initial() {
        step_decode_sample<PCMS, true>(0);
    }

    template <PcmsType PCMS>
    static StepFn stream_fn(bool lpctl, bool lpslnk) {
        if (lpctl)
            return lpslnk ? &Channel::stream_step<PCMS, true, true>
                          : &Channel::stream_step<PCMS, true, false>;
        return lpslnk ? &Channel::stream_step<PCMS, false, true>
                      : &Channel::stream_step<PCMS, false, false>;
    }
    static StepFn stream_fn_for(PcmsType fmt, bool lpctl, bool lpslnk) {
        switch (fmt) {
            case kPcm16:
                return stream_fn<kPcm16>(lpctl, lpslnk);
            case kPcm8:
                return stream_fn<kPcm8>(lpctl, lpslnk);
            case kAdpcm:
                return stream_fn<kAdpcm>(lpctl, lpslnk);
            case kAdpcmStream:
                return stream_fn<kAdpcmStream>(lpctl, lpslnk);
            default:
                return stream_fn<kNoise>(lpctl, lpslnk);
        }
    }
    static StepFn initial_fn_for(PcmsType fmt) {
        switch (fmt) {
            case kPcm16:
                return &Channel::step_decode_initial<kPcm16>;
            case kPcm8:
                return &Channel::step_decode_initial<kPcm8>;
            case kAdpcm:
                return &Channel::step_decode_initial<kAdpcm>;
            case kAdpcmStream:
                return &Channel::step_decode_initial<kAdpcmStream>;
            default:
                return &Channel::step_decode_initial<kNoise>;
        }
    }

    // ---- envelopes ----
    void aeg_step() {
        switch (AEG.state) {
            case kAttack:
                if (AEG.AttackRate != 0) {
                    if (aeg_attack_linear())
                        AEG.val -= static_cast<s32>(AEG.AttackLinear);
                    else
                        AEG.val -= static_cast<s32>(
                            ((static_cast<u64>(static_cast<u32>(AEG.val)) << kAegAttackShift) /
                             AEG.AttackRate) +
                            1);
                    if (AEG.value() <= 0) {
                        if (!ccd->LPSLNK)
                            set_aeg_state(kDecay1);
                        AEG.set(0);
                    }
                }
                break;
            case kDecay1:
                AEG.val += static_cast<s32>(AEG.Decay1Rate);
                if (static_cast<u32>(AEG.value()) >= AEG.Decay2Value)
                    set_aeg_state(kDecay2);
                break;
            case kDecay2:
                AEG.val += static_cast<s32>(AEG.Decay2Rate);
                if (AEG.value() >= 0x3FF) {
                    AEG.set(0x3FF);
                    set_aeg_state(kRelease);
                }
                break;
            case kRelease:
                AEG.val += static_cast<s32>(AEG.ReleaseRate);
                if (AEG.value() >= 0x3FF)
                    disable();
                break;
        }
    }

    void feg_step() {
        if (!FEG.active)
            return;
        u32 delta = 0, target = 0;
        switch (FEG.state) {
            case kAttack:
                delta = FEG.AttackRate;
                target = ccd->FLV1;
                break;
            case kDecay1:
                delta = FEG.Decay1Rate;
                target = ccd->FLV2;
                break;
            case kDecay2:
                delta = FEG.Decay2Rate;
                target = ccd->FLV3;
                break;
            case kRelease:
                delta = FEG.ReleaseRate;
                target = ccd->FLV4;
                break;
        }
        target <<= kEgStepBits;
        if (FEG.value < target) {
            const u32 maxd = target - FEG.value;
            FEG.value += std::min(delta, maxd);
        } else if (FEG.value > target) {
            const u32 maxd = FEG.value - target;
            FEG.value -= std::min(delta, maxd);
        } else if (FEG.state < kDecay2) {
            set_feg_state(static_cast<EgState>(static_cast<unsigned>(FEG.state) + 1));
        }
    }

    // ---- state ----
    void init(Mixer* m, int cn, u8* regs) {
        mixer = m;
        ccd = reinterpret_cast<ChannelRegs*>(regs + static_cast<std::size_t>(cn) * 0x80);
        number = cn;
        quiet = true;
        for (u32 i = 0; i < 0x80; i += 2) reg_write(i, 2);
        quiet = false;
        disable();
    }
    VoiceLog voice;  // DREAM_AICA_VOICES
    void voice_end() {
        if (!voice.open)
            return;
        voice.open = false;
        const auto rms = [](double sum, u64 n) { return n ? std::sqrt(sum / static_cast<double>(n)) : 0.0; };
        const u64 b = std::min<u64>(voice.n, VoiceLog::kBlock);
        double top[3];
        for (int i = 0; i < 3; ++i) top[i] = rms(std::max(voice.most[i], voice.block[i]), b);
        std::fprintf(voices_file(), "%llu %llu %d %06x %u %u %u %d %u | %u %u %u | %u %u %u %u | %u %u %u %x %x %x %x %x | %u %u %u %u %u | %.1f %.1f %.1f | %.1f %.1f %.1f",
                     static_cast<unsigned long long>(voice.from), static_cast<unsigned long long>(voice.n), number, voice.sa, unsigned(ccd->PCMS),
                     unsigned(ccd->LPCTL), unsigned(ccd->LEA), static_cast<int>(ccd->OCT ^ 8u) - 8, unsigned(ccd->FNS), voice.tl0, voice.tl_low, voice.tl_high,
                     unsigned(ccd->DISDL), unsigned(ccd->DIPAN), unsigned(ccd->IMXL), unsigned(ccd->ISEL), unsigned(ccd->VOFF), unsigned(ccd->LPOFF),
                     unsigned(ccd->Q), unsigned(ccd->FLV0), unsigned(ccd->FLV1), unsigned(ccd->FLV2), unsigned(ccd->FLV3), unsigned(ccd->FLV4),
                     unsigned(ccd->AR), unsigned(ccd->D1R), unsigned(ccd->D2R), unsigned(ccd->DL), unsigned(ccd->RR), top[0], top[1], top[2],
                     rms(voice.sum[0], voice.n), rms(voice.sum[1], voice.n), rms(voice.sum[2], voice.n));
        const u32* g = voice.regs;
        std::fprintf(voices_file(), " | %.1f %.1f | %u %u %x %x %x %x %x %u %u %u %u %u %x\n", rms(std::max(voice.raw_most, voice.raw_block), b), rms(voice.raw_sum, voice.n),
                     g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], FEG.active ? FEG.get() : 0xFFFFu);
    }
    void disable() {
        enabled = false;
        set_aeg_state(kRelease);
        AEG.set(0x3FF);
        CA = 0;
    }
    SampleType interpolate() const noexcept {
        const SampleType fp = static_cast<SampleType>(step.p.fp);
        return fp_mul(s0, 1024 - fp, 10) + fp_mul(s1, fp, 10);
    }
    SampleType low_pass(SampleType sample) {
        if (!FEG.active)
            return sample;
        if (yam_filter(other_filter)) {
            const u32 fv = FEG.get() & 0x1FFF;
            const u32 e = fv >> 8, m = (fv & 0xFF) | 0x100;
            const s64 f = static_cast<s64>((m << 4) >> (e ^ 0x1F));
            const s64 q = kYamQ[ccd->Q & 0x1F];
            const s64 acc = f * sample + (0x2000 - f + q) * FEG.prev1 - q * FEG.prev2;
            sample = static_cast<SampleType>(std::clamp<s64>(acc >> 13, -512 * 1024, 512 * 1024 - 1));
            FEG.prev2 = FEG.prev1;
            FEG.prev1 = sample;
            return sample;
        }
        constexpr u32 kCoefBits = 30;
        const u32 fv = FEG.get();
        const u32 exp = fv >> 9;
        const u32 mant = (fv & 0x1FF) | 0x200;
        u64 a0 = (static_cast<u64>(mant) << 30) >> ((15 - exp) * 2);
        a0 *= (mant - 1) / 8;
        a0 >>= (47 - kCoefBits);
        s64 f = (static_cast<s64>(mant) << exp) << (kCoefBits - 25);
        f += static_cast<s64>(FEG.q) * f / 4096;
        const s64 b1 = 128ll * 1024 * (1 << (kCoefBits - 16)) - (f + static_cast<s64>(a0));
        const s64 b2 = 64ll * 1024 * (1 << (kCoefBits - 16)) - f;
        if (exp == 0)
            FEG.fractSave = 0;  // avoid a residual signal
        const s64 mac =
            -static_cast<s64>(a0) * sample + b1 * FEG.prev1 - b2 * FEG.prev2 - FEG.fractSave;
        sample = static_cast<SampleType>(mac >> kCoefBits);
        FEG.fractSave = static_cast<s32>((static_cast<s64>(sample) << kCoefBits) - mac);
        FEG.prev2 = FEG.prev1;
        sample = std::clamp(sample, -512 * 1024, 512 * 1024 - 1);
        FEG.prev1 = sample;
        return sample;
    }
    bool step_channel(SampleType& oLeft, SampleType& oRight, SampleType& oDsp) {
        if (!enabled) {
            oLeft = oRight = oDsp = 0;
            return false;
        }
        SampleType sample = interpolate() << 4;
        sample = low_pass(sample);
        // DREAM_AICA_SMOOTH=K (testing, dreamcomp, 2026-12-22; not hardware behaviour): soften
        // 8-bit voices with two one-pole low-passes at K x the top of the pitched sample's band
        // (22.05 kHz x playback rate), so their quantisation grain is quieter. Off unless set.
        static const float smooth_env = [] {
            const char* e = std::getenv("DREAM_AICA_SMOOTH");
            return e ? static_cast<float>(std::atof(e)) : -1.0f;
        }();
        const float smooth_k =
            smooth_env >= 0.0f ? smooth_env : g_sample_smoothing.load(std::memory_order_relaxed);
        if (smooth_k > 0.0f && ccd->PCMS == 1) {
            const int oct = static_cast<int>((ccd->OCT ^ 8u)) - 8;
            const float rate = std::ldexp(1.0f + static_cast<float>(ccd->FNS) / 1024.0f, oct);
            const float fc = std::min(20000.0f, smooth_k * rate * 22050.0f);
            const float k = 1.0f - std::exp(-6.2831853f * fc / 44100.0f);
            smooth1 += k * (static_cast<float>(sample) - smooth1);
            smooth2 += k * (smooth1 - smooth2);
            sample = static_cast<SampleType>(smooth2);
        }
        // Attenuations add up, then are applied through the log table (>= 255 mutes).
        u32 ofsatt;
        if (ccd->VOFF == 1) {
            ofsatt = 0;
        } else {
            ofsatt = lfo.alfo + static_cast<u32>(AEG.value() >> 2);
            ofsatt = std::min(ofsatt, 255u);
        }
        const u32 max_att = ((16u << 4) - 1) - ofsatt;
        const s32* logtable = kTlLut + ofsatt;
        const u32 dl = std::min(VolMix.DLAtt, max_att);
        const u32 dr = std::min(VolMix.DRAtt, max_att);
        const u32 ds = std::min(VolMix.DSPAtt, max_att);
        oLeft = static_cast<SampleType>(fp_mul<s64>(sample, logtable[dl], 19));  // 16 bits
        oRight = static_cast<SampleType>(fp_mul<s64>(sample, logtable[dr], 19));
        // DREAM_AICA_DSP_IN=mame (testing, dreamcomp, 2026-12-22): feed the DSP 12 dB lower, as
        // MAME does ((sample * level) >> (SHIFT - 2): 18 bits, not Flycast's 20). Off unless set.
        static const int dsp_in_env = [] {
            const char* e = std::getenv("DREAM_AICA_DSP_IN");
            if (!e)
                return -1;
            if (std::string_view(e) == "mame")
                return 17;
            if (e[0] >= '0' && e[0] <= '9')  // a shift: 15 Flycast .. 17 MAME (testing)
                return std::clamp(std::atoi(e), 13, 19);
            return 15;
        }();
        const int dsp_set = g_dsp_input_shift.load(std::memory_order_relaxed);
        const int dsp_in_shift = dsp_in_env >= 0 ? dsp_in_env : dsp_set >= 0 ? dsp_set : 15;
        oDsp = static_cast<SampleType>(fp_mul<s64>(sample, logtable[ds], dsp_in_shift));  // 20 bits
        aeg_step();
        if (enabled) {
            feg_step();
            (this->*step_stream)();
            lfo.step_lfo();
        }
        return true;
    }
    void step_mix(SampleType& mixl, SampleType& mixr) {
        SampleType oLeft, oRight, oDsp;
        Probe& pr = probe();
        const bool probing = pr.on(mixer->samples - 1);
        const u32 ca0 = CA, fp0 = step.p.fp;
        const SampleType s00 = s0, s10 = s1;
        const int aeg0 = AEG.value(), st0 = static_cast<int>(AEG.state);
        if (voice.open)
            voice.raw(interpolate());
        step_channel(oLeft, oRight, oDsp);
        if (probing)
            std::fprintf(pr.f,
                         "  ch%02d fmt%u lp%u CA %5u LSA %5u LEA %5u s0 %6d s1 %6d fp %4u aeg %3d/%d "
                         "TL %3u flt%d L %6d R %6d dsp %7d\n",
                         number, static_cast<unsigned>(ccd->PCMS), static_cast<unsigned>(ccd->LPCTL),
                         ca0, loop.LSA, loop.LEA, s00, s10, fp0, aeg0, st0,
                         static_cast<unsigned>(ccd->TL), FEG.active ? 1 : 0, oLeft, oRight, oDsp);
        // set_muted_sample_range: a voice playing a sample from [lo, hi) of sound RAM is silent (dry
        // and effect send); its envelopes and registers run on unchanged.
        {
            const std::uint32_t lo = g_mute_lo.load(std::memory_order_relaxed);
            if (test_muted || (lo != 0 && SA >= lo && SA < g_mute_hi.load(std::memory_order_relaxed)))
                oLeft = oRight = oDsp = 0;
        }
        if (voice.open) {
            voice.add(oLeft, oRight, oDsp, ccd->TL);
            if (!enabled) voice_end();
        }
        *VolMix.DSPOut += oDsp;
        mixl += oLeft;
        mixr += oRight;
    }
    void set_aeg_state(EgState s) {
        AEG.state = s;
        if (s == kRelease)
            ccd->KYONB = 0;
    }
    void set_feg_state(EgState s) {
        FEG.state = s;
        if (s == kAttack) {
            FEG.set(ccd->FLV0);
            FEG.prev1 = FEG.prev2 = 0;
            FEG.fractSave = 0;
        }
    }
    void key_on() {
        if (AEG.state != kRelease)
            return;
        enabled = true;
        test_muted = muted_for_test(SA);
        const bool other = std::any_of(g_filter_other.begin(), g_filter_other.end(), [&](const auto& r) {
            const std::uint64_t v = r.load(std::memory_order_relaxed);
            return SA >= static_cast<u32>(v) && SA < static_cast<u32>(v >> 32);
        });
        if (other != other_filter) {
            other_filter = other;
            update_feg();
        }
        set_aeg_state(kAttack);
        AEG.set(0x280);  // start value taken from hardware traces (Flycast)
        set_feg_state(kAttack);
        CA = 0;
        step.full = 0;
        loop.looped = 0;
        adpcm.last_quant = 127;
        adpcm.loopstart_quant = 0;
        adpcm.loopstart_prev_sample = 0;
        adpcm.in_loop = false;
        s0 = 0;
        smooth1 = smooth2 = 0.0f;
        (this->*step_stream_initial)();
        ++mixer->key_ons;
        if (voices_file()) {
            voice_end();
            voice.start(mixer->samples, SA, ccd->TL);
            const u32 now[12] = {ccd->LPOFF, ccd->Q, ccd->FLV0, ccd->FLV1, ccd->FLV2, ccd->FLV3, ccd->FLV4, ccd->FAR, ccd->FD1R, ccd->FD2R, ccd->FRR, ccd->KRS};
            std::copy(std::begin(now), std::end(now), std::begin(voice.regs));
        }
        // DREAM_AICA_EVENTS=1 (testing, dreamcomp): each key-on on stderr, in order with the
        // other logs.
        static const bool events = std::getenv("DREAM_AICA_EVENTS") != nullptr;
        if (events)
            std::fprintf(stderr, "aica: t %llu key on ch %d AR %u D1R %u D2R %u DL %u RR %u KRS %u OCT %u FNS %u TL %u eff-AR %u LPSLNK %u\n",
                         static_cast<unsigned long long>(mixer->samples), number, unsigned(ccd->AR), unsigned(ccd->D1R), unsigned(ccd->D2R),
                         unsigned(ccd->DL), unsigned(ccd->RR), unsigned(ccd->KRS), unsigned(ccd->OCT),
                         unsigned(ccd->FNS), unsigned(ccd->TL), eg_eff_rate(ccd->AR), unsigned(ccd->LPSLNK));
    }
    void key_off() {
        if (AEG.state == kRelease)
            return;
        set_aeg_state(kRelease);
        set_feg_state(kRelease);
        ++mixer->key_offs;
    }
    void update_stream_step() {
        PcmsType fmt = static_cast<PcmsType>(ccd->PCMS);
        if (ccd->SSCTL)
            fmt = kNoise;
        step_stream = stream_fn_for(fmt, ccd->LPCTL != 0, ccd->LPSLNK != 0);
        step_stream_initial = initial_fn_for(fmt);
    }
    void update_sa() {
        SA = (ccd->SA_hi << 16) | ccd->SA_low;
        if (ccd->PCMS == kPcm16)
            SA &= ~1u;
    }
    void update_loop() {
        loop.LSA = ccd->LSA;
        loop.LEA = ccd->LEA;
    }
    u32 eg_eff_rate(u32 rate) const noexcept {
        // DREAM_AICA_KRS=mame (testing, dreamcomp; off unless set): key rate scaling as MAME's
        // AICA does it, 2*R + octave + 2*KRS + FNS bit 9 with the octave signed, so notes below
        // octave 0 get slower envelopes (Flycast's formula below never goes under 2*R).
        static const bool krs_mame = [] {
            const char* e = std::getenv("DREAM_AICA_KRS");
            return e && std::strcmp(e, "mame") == 0;
        }();
        if (krs_mame) {
            if (rate == 0)
                return 0;
            int r = static_cast<int>(rate) * 2;
            if (ccd->KRS < 0xF)
                r += ((static_cast<int>(ccd->OCT) ^ 8) - 8) + 2 * static_cast<int>(ccd->KRS) +
                     static_cast<int>((ccd->FNS >> 9) & 1);
            return static_cast<u32>(std::clamp(r, 0, 0x3f));
        }
        u32 effrate = rate * 2;
        if (ccd->KRS < 0xF) {
            effrate += (ccd->FNS >> 9) & 1;
            effrate += static_cast<u32>(std::max<int>(
                0, (static_cast<int>(ccd->KRS) + (static_cast<int>(ccd->OCT) ^ 8) - 8) * 2));
        }
        return std::min(effrate, 0x3fu);
    }
    void update_aeg() {
        AEG.AttackRate = kAegAttackSps[eg_eff_rate(ccd->AR)];
        AEG.AttackLinear = aeg_attack_linear_steps()[eg_eff_rate(ccd->AR)];
        AEG.Decay1Rate = kAegDsrSps[eg_eff_rate(ccd->D1R)];
        AEG.Decay2Value = ccd->DL << 5;
        AEG.Decay2Rate = kAegDsrSps[eg_eff_rate(ccd->D2R)];
        AEG.ReleaseRate = kAegDsrSps[eg_eff_rate(ccd->RR)];
    }
    void update_pitch() {
        const u32 oct = ccd->OCT;
        u32 rate = 1024 | ccd->FNS;
        if (oct & 8)
            rate >>= 16 - oct;
        else
            rate <<= oct;
        update_rate = rate;
    }
    void update_lfo(bool derived_state) {
        lfo.alfoType = static_cast<LfoType>(ccd->ALFOWS);
        lfo.plfoType = static_cast<LfoType>(ccd->PLFOWS);
        if (lfo.alfoType == kRandom && lfo.plfoType == kRandom) {
            lfo.start_value = 1;  // LFOF is ignored when both are random
            lfo.counter = 1;
        } else {
            const int N = static_cast<int>(ccd->LFOF);
            const int S = N >> 2;
            const int M = (~N) & 3;
            const int G = 128 >> S;
            const int L = (G - 1) << 2;
            const int O = L + G * (M + 1);
            lfo.start_value = static_cast<u32>(O);
            if (!derived_state)
                lfo.counter = static_cast<u32>(O);
        }
        lfo.alfo_shft = static_cast<u8>(8 - ccd->ALFOS);
        lfo.plfo_scale = kPlfoScales[ccd->PLFOS];
        if (ccd->LFORE && !derived_state) {
            lfo.reset();
        } else {
            lfo.calc_alfo();
            lfo.calc_plfo();
        }
    }
    void update_dsp_mix() { VolMix.DSPOut = &mixer->dsp_.MIXS[ccd->ISEL]; }
    void update_atts() {
        const u32 total_level = ccd->VOFF ? 0 : ccd->TL;
        const u32 attFull = total_level + kSendLevel[ccd->DISDL];
        const u32 attPan = attFull + kSendLevel[(~ccd->DIPAN) & 0xF];
        if (ccd->DIPAN & 0x10) {  // 0x1*: right decreases
            VolMix.DLAtt = attFull;
            VolMix.DRAtt = attPan;
        } else {  // 0x0*: left decreases
            VolMix.DLAtt = attPan;
            VolMix.DRAtt = attFull;
        }
        VolMix.DSPAtt = total_level + kSendLevel[ccd->IMXL];
    }
    void update_feg() {
        FEG.active =
            ccd->LPOFF == 0 && (yam_filter(other_filter) || ccd->FLV0 < 0x1ff8 || ccd->FLV1 < 0x1ff8 || ccd->FLV2 < 0x1ff8 ||
                                ccd->FLV3 < 0x1ff8 || ccd->FLV4 < 0x1ff8 || ccd->Q != 4);
        if (!FEG.active)
            return;
        FEG.q = kQTable[ccd->Q];
        FEG.AttackRate = kAegDsrSps[eg_eff_rate(ccd->FAR)];  // FEG_SPS == AEG_DSR_SPS in Flycast
        FEG.Decay1Rate = kAegDsrSps[eg_eff_rate(ccd->FD1R)];
        FEG.Decay2Rate = kAegDsrSps[eg_eff_rate(ccd->FD2R)];
        FEG.ReleaseRate = kAegDsrSps[eg_eff_rate(ccd->FRR)];
    }
    void reg_write(u32 offset, unsigned size) {
        switch (offset) {
            case 0x00:  // PCMS, SA
            case 0x01:  // KYONEX, KYONB, SSCTL, LPCTL, PCMS
                update_stream_step();
                if (offset == 0 || size == 2)
                    update_sa();
                if ((offset == 1 || size == 2) && ccd->KYONEX) {
                    ccd->KYONEX = 0;
                    for (unsigned i = 0; i < 64; ++i) {
                        Channel& ch = mixer->chans_[i];
                        if (ch.ccd->KYONB)
                            ch.key_on();
                        else
                            ch.key_off();
                    }
                }
                break;
            case 0x04:
            case 0x05:
                update_sa();
                break;
            case 0x08:
            case 0x09:
            case 0x0C:
            case 0x0D:
                update_loop();
                break;
            case 0x10:
            case 0x11:
                update_aeg();
                break;
            case 0x14:
            case 0x15:
                update_stream_step();
                update_aeg();
                break;
            case 0x18:
            case 0x19:
                update_pitch();
                update_aeg();
                update_feg();
                break;
            case 0x1C:
            case 0x1D:
                update_lfo(false);
                break;
            case 0x20:
                update_dsp_mix();
                update_atts();
                break;
            case 0x24:
            case 0x25:
                update_atts();
                break;
            case 0x28:
            case 0x29:
                if (size == 2 || offset == 0x28)
                    update_feg();
                update_atts();
                break;
            case 0x2C:
            case 0x2D:
            case 0x30:
            case 0x31:
            case 0x34:
            case 0x35:
            case 0x38:
            case 0x39:
            case 0x3C:
            case 0x3D:
            case 0x40:
            case 0x41:
            case 0x44:
            case 0x45:
                update_feg();
                break;
            default:
                break;
        }
    }
};

// ---- Mixer -------------------------------------------------------------------------------------

Mixer::Mixer(std::uint8_t* regs, std::uint8_t* aram) noexcept
    : regs_(regs), aram_(aram), chans_(nullptr) {
    chans_ = new Channel[64];
    reset();
}

void Mixer::channels_init() {
    for (int i = 0; i < 64; ++i) chans_[i].init(this, i, regs_);
}

// Save states: a voice is plain but for its pointers, which are set again from the chip's registers (they have to be read back first).
void Mixer::state(StateIo& s) {
    s(key_ons, key_offs, samples, nonzero_samples, dsp_state_writes, dsp_);
    for (int i = 0; i < 64; ++i) {
        Channel& c = chans_[i];
        Channel v = c;
        v.mixer = nullptr;
        v.ccd = nullptr;
        v.VolMix.DSPOut = nullptr;
        v.lfo.plfo_scale = nullptr;
        v.step_stream = v.step_stream_initial = nullptr;
        s.raw(static_cast<void*>(&v), sizeof v);
        if (!s.loading() || !s.ok())
            continue;
        v.mixer = c.mixer;
        v.ccd = c.ccd;
        c = v;
        c.lfo.plfo_scale = kPlfoScales[c.ccd->PLFOS];
        c.update_dsp_mix();
        c.update_stream_step();
    }
}

void Mixer::channels_free() {
    delete[] chans_;
    chans_ = nullptr;
}

Mixer::~Mixer() {
    channels_free();
}

void Mixer::reset() {
    std::memset(&dsp_, 0, sizeof dsp_);
    dsp_.RBL = 0x8000 - 1;
    dsp_.RBP = 0;
    dsp_.MDEC_CT = 1;
    dsp_.dirty = true;
    dsp_.stopped = true;
    for (int i = 0; i < 64; ++i) chans_[i] = Channel{};
    channels_init();
    key_ons = key_offs = samples = nonzero_samples = 0;
}

void Mixer::channel_reg_written(unsigned channel, unsigned reg, unsigned size) {
    if (probe().on(samples)) {
        u16 v;
        std::memcpy(&v, regs_ + (channel & 63) * 0x80 + (reg & 0x7E), 2);
        std::fprintf(probe().f, "    write ch%02u +%02X size %u -> %04X (before sample %llu)\n",
                     channel & 63, reg & 0x7F, size, v, static_cast<unsigned long long>(samples));
    }
    // DREAM_AICA_REGLOG=1 (testing, dreamcomp; off unless set): every write to a channel's level
    // and filter registers (+24..+47: DISDL/DIPAN, TL/Q/LPOFF, FLV0-4, FEG rates) on stderr with the
    // output sample it lands before, to see how the sound driver fades notes in and out.
    static const bool reglog = std::getenv("DREAM_AICA_REGLOG") != nullptr;
    if (reglog && (reg & 0x7E) >= 0x24 && (reg & 0x7E) <= 0x46) {
        u16 v;
        std::memcpy(&v, regs_ + (channel & 63) * 0x80 + (reg & 0x7E), 2);
        std::fprintf(stderr, "aica: t %llu ch %u +%02X = %04X\n", static_cast<unsigned long long>(samples),
                     channel & 63, reg & 0x7E, v);
    }
    chans_[channel & 63].reg_write(reg & 0x7F, size);
}

void Mixer::ring_buffer_written() {
    const CommonRegs* common = reinterpret_cast<const CommonRegs*>(regs_ + 0x2800);
    dsp_.RBL = (8192u << common->RBL) - 1;
    dsp_.RBP = (common->RBP * 2048u) & kAramMask;
}

std::uint32_t Mixer::dsp_state_read(std::uint32_t addr, unsigned size) const {
    u32 v;
    if (addr < 0x4500) {
        v = static_cast<u32>(addr < 0x4400 ? dsp_.TEMP[(addr - 0x4000) / 8]
                                           : dsp_.MEMS[(addr - 0x4400) / 8]);
        v = (addr & 4) ? (v >> 8) & 0xFFFFu : v & 0xFFu;
    } else {
        v = static_cast<u32>(dsp_.MIXS[(addr - 0x4500) / 8]);
        v = (addr & 4) ? (v >> 4) & 0xFFFFu : v & 0xFu;
    }
    if (size == 1)
        v = (addr & 1) ? v >> 8 : v & 0xFFu;
    return v;
}

void Mixer::dsp_state_write(std::uint32_t addr, std::uint32_t data, unsigned size) {
    ++dsp_state_writes;
    if (addr < 0x4500) {
        s32& v = addr < 0x4400 ? dsp_.TEMP[(addr - 0x4000) / 8] : dsp_.MEMS[(addr - 0x4400) / 8];
        if (addr & 4) {
            if (size == 1) {
                if (addr & 1)
                    v = (v & 0x0000FFFF) | ((static_cast<s32>(data << 24)) >> 8);
                else
                    v = static_cast<s32>((static_cast<u32>(v) & 0xFFFF00FFu) | ((data & 0xFFu) << 8));
            } else {
                v = (v & 0xFF) | ((static_cast<s32>(data << 16)) >> 8);
            }
        } else if (size != 1 || (addr & 1) == 0) {
            v = static_cast<s32>((static_cast<u32>(v) & ~0xFFu) | (data & 0xFFu));
        }
    } else {
        s32& v = dsp_.MIXS[(addr - 0x4500) / 8];
        if (addr & 4) {
            if (size == 1) {
                if (addr & 1)
                    v = (v & 0x00000FFF) | ((static_cast<s32>(data << 24)) >> 12);
                else
                    v = static_cast<s32>((static_cast<u32>(v) & 0xFFFFF00Fu) | ((data & 0xFFu) << 4));
            } else {
                v = (v & 0xF) | ((static_cast<s32>(data << 16)) >> 12);
            }
        } else if (size != 1 || (addr & 1) == 0) {
            v = static_cast<s32>((static_cast<u32>(v) & ~0xFu) | (data & 0xFu));
        }
    }
}

void Mixer::dsp_program_written() {
    dsp_.dirty = true;
}

void Mixer::common_reg_read(unsigned offset, bool byte) {
    CommonRegs* common = reinterpret_cast<CommonRegs*>(regs_ + 0x2800);
    switch (offset) {
        case 0x2808:
        case 0x2809:  // MIDI input FIFO: nothing is ever received
            common->MIEMP = 1;
            common->MIFUL = 0;
            common->MIOVF = 0;
            common->MOEMP = 1;
            common->MOFUL = 0;
            break;
        case 0x2810:
        case 0x2811: {  // EG, SGC, LP of the monitored slot
            Channel& ch = chans_[common->MSLC];
            common->LP = ch.loop.looped ? 1u : 0u;
            const s32 aeg = ch.AEG.value();
            // EG is 13 bits (the filter envelope's width); the amplitude envelope is 10, and a
            // value past its knee reads as full scale.
            common->EG = aeg > 0x3BF ? 0x1FFFu : (static_cast<u32>(aeg) & 0x1FFFu);
            common->SGC = static_cast<u32>(ch.AEG.state) & 3u;
            if (!byte || offset == 0x2811)
                ch.loop.looped = 0;
            break;
        }
        case 0x2814:
        case 0x2815: {  // CA of the monitored slot
            const Channel& ch = chans_[common->MSLC];
            u32 ca = ch.CA;
            // Titles that poll CA against LEA to detect the end of a sound need CA to stay a
            // few samples short of it (Flycast's observation on hardware).
            if (ch.loop.LEA > ch.loop.LSA && ch.loop.LEA > 3)
                ca = std::min(ca, ch.loop.LEA - 3);
            common->CA = ca & 0xFFFFu;
            break;
        }
        default:
            break;
    }
}

unsigned Mixer::active_channels() const noexcept {
    unsigned n = 0;
    for (int i = 0; i < 64; ++i)
        if (chans_[i].enabled)
            ++n;
    return n;
}

void Mixer::dsp_step() {
    DspData* dsp = reinterpret_cast<DspData*>(regs_ + 0x3000);
    if (dsp_.dirty) {
        dsp_.dirty = false;
        dsp_.stopped = true;
        dsp_.steps = 0;
        for (int step = 0; step < 128; ++step) {
            const u32* p = dsp->MPRO + step * 4;
            DspState::Op& op = dsp_.ops[step];
            op = DspState::Op{};
            if (!(p[0] | p[1] | p[2] | p[3])) {
                op.flags = kOpNop;
                continue;
            }
            dsp_.stopped = false;
            dsp_.steps = step + 1;
            op.tra = static_cast<std::uint8_t>((p[0] >> 9) & 0x7F);
            op.twa = static_cast<std::uint8_t>((p[0] >> 1) & 0x7F);
            op.ira = static_cast<std::uint8_t>((p[1] >> 7) & 0x3F);
            op.iwa = static_cast<std::uint8_t>((p[1] >> 1) & 0x1F);
            op.ysel = static_cast<std::uint8_t>((p[1] >> 13) & 3);
            op.ewa = static_cast<std::uint8_t>((p[2] >> 8) & 0x0F);
            op.shift = static_cast<std::uint8_t>((p[2] >> 4) & 3);
            op.masa = static_cast<std::uint8_t>((p[3] >> 9) & 0x3F);
            std::uint16_t f = 0;
            f |= (p[0] & 0x100) ? kOpTwt : 0;
            f |= (p[1] & 0x8000) ? kOpXsel : 0;
            f |= (p[1] & 0x40) ? kOpIwt : 0;
            f |= (p[2] & 0x1000) ? kOpEwt : 0;
            f |= (p[2] & 0x80) ? kOpAdrl : 0;
            f |= (p[2] & 0x40) ? kOpFrcl : 0;
            f |= (p[2] & 8) ? kOpYrl : 0;
            f |= (p[2] & 4) ? kOpNegb : 0;
            f |= (p[2] & 2) ? kOpZero : 0;
            f |= (p[2] & 1) ? kOpBsel : 0;
            f |= (p[2] & 0x4000) ? kOpMwt : 0;
            f |= (p[2] & 0x2000) ? kOpMrd : 0;
            f |= (p[2] & 0x8000) ? kOpTable : 0;
            f |= (p[3] & 0x100) ? kOpAdreb : 0;
            f |= (p[3] & 0x80) ? kOpNxadr : 0;
            op.flags = f;
        }
    }
    if (dsp_.stopped)
        return;
    s32 ACC = 0, SHIFTED = 0, X = 0, Y = 0, B = 0, INPUTS = 0;
    s32 MEMVAL[4] = {0, 0, 0, 0};
    s32 FRC_REG = 0, Y_REG = 0;
    u32 ADRS_REG = 0;
    DspState& st = dsp_;
    // Up to the last real instruction only (dreamcomp): Soulcalibur's programs use 18 or 38 of
    // the 128 steps, and the rest are all-zero steps that change nothing past the loop.
    for (int step = 0; step < st.steps; ++step) {
        const DspState::Op& op = st.ops[step];
        const std::uint16_t f = op.flags;
        if (f & kOpNop) {
            X = st.TEMP[st.MDEC_CT & 0x7F];
            Y = FRC_REG;
            ACC = static_cast<s32>((static_cast<s64>(X) * Y) >> 12) + X;
            continue;
        }
        const u32 IRA = op.ira;
        const u32 SHIFT = op.shift;
        if (IRA <= 0x1f)
            INPUTS = st.MEMS[IRA];
        else if (IRA <= 0x2F)
            INPUTS = st.MIXS[IRA - 0x20] << 4;  // MIXS is 20 bits
        else if (IRA <= 0x31)
            INPUTS = static_cast<s32>(dsp->EXTS[IRA - 0x30]) << 8;  // EXTS is 16 bits
        else
            INPUTS = 0;
        if (f & kOpIwt)
            st.MEMS[op.iwa] = MEMVAL[step & 3];
        if (!(f & kOpZero)) {
            B = (f & kOpBsel) ? ACC : st.TEMP[(op.tra + st.MDEC_CT) & 0x7F];
            if (f & kOpNegb)
                B = -B;
        } else {
            B = 0;
        }
        X = (f & kOpXsel) ? INPUTS : st.TEMP[(op.tra + st.MDEC_CT) & 0x7F];
        if (op.ysel == 0)
            Y = FRC_REG;
        else if (op.ysel == 1)
            Y = static_cast<s32>(static_cast<s16>(dsp->COEF[step])) >> 3;
        else if (op.ysel == 2)
            Y = Y_REG >> 11;
        else
            Y = (Y_REG >> 4) & 0x0FFF;
        if (f & kOpYrl)
            Y_REG = INPUTS;
        // One-step delay at the adder output: the shifter sees the previous ACC.
        SHIFTED = (SHIFT == 0 || SHIFT == 3) ? ACC : ACC << 1;
        if (SHIFT < 2)
            SHIFTED = std::min(std::max(SHIFTED, -0x00800000), 0x007FFFFF);
        ACC = static_cast<s32>((static_cast<s64>(X) * Y) >> 12) + B;
        if (f & kOpTwt)
            st.TEMP[(op.twa + st.MDEC_CT) & 0x7F] = SHIFTED;
        if (f & kOpFrcl)
            FRC_REG = SHIFT == 3 ? (SHIFTED & 0x0FFF) : (SHIFTED >> 11);
        if ((step & 1) && (f & (kOpMrd | kOpMwt))) {
            u32 ADDR = dsp->MADRS[op.masa];
            if (f & kOpAdreb)
                ADDR += ADRS_REG & 0x0FFF;
            if (f & kOpNxadr)
                ADDR++;
            if (!(f & kOpTable)) {
                ADDR += st.MDEC_CT;
                ADDR &= st.RBL;
            } else {
                ADDR &= 0xFFFF;
            }
            ADDR <<= 1;
            ADDR += st.RBP;
            if (f & kOpMrd) {
                u16 w;
                std::memcpy(&w, aram_ + (ADDR & kAramMask & ~1u), 2);
                MEMVAL[(step + 2) & 3] = dsp_unpack(w);
            }
            if (f & kOpMwt) {
                const u16 w = dsp_pack(SHIFTED);
                std::memcpy(aram_ + (ADDR & kAramMask & ~1u), &w, 2);
            }
        }
        if (f & kOpAdrl)
            ADRS_REG =
                SHIFT == 3 ? static_cast<u32>(SHIFTED >> 12) : static_cast<u32>(INPUTS >> 16);
        if (f & kOpEwt)
            dsp->EFREG[op.ewa] = static_cast<u32>(SHIFTED >> 8) & 0xFFFFu;
    }
    --st.MDEC_CT;
    if (st.MDEC_CT == 0)
        st.MDEC_CT = st.RBL + 1;
}

void Mixer::sample(std::int16_t& left, std::int16_t& right) {
    ++samples;
    if (probe().on(samples - 1)) {
        // Every byte of the channel registers that changed since the last probed sample: a change
        // with no "write" line above it came from a path that bypasses channel_reg_written.
        static u8 shadow[0x2000];
        static bool have = false;
        if (have)
            for (u32 i = 0; i < 0x2000; ++i)
                if (shadow[i] != regs_[i])
                    std::fprintf(probe().f, "    changed ch%02u +%02X: %02X -> %02X\n", i >> 7,
                                 i & 0x7F, shadow[i], regs_[i]);
        std::memcpy(shadow, regs_, sizeof shadow);
        have = true;
    }
    SampleType mixl = 0, mixr = 0;
    for (int i = 0; i < 16; i++)
        dsp_.MIXS_last[i] = dsp_.MIXS[i];
    std::memset(dsp_.MIXS, 0, sizeof dsp_.MIXS);
    // A disabled channel contributes exactly zero (step_channel's early-out); skipping it saves
    // 64 scattered calls per sample when few voices play (dreamcomp; perf study section 6.4).
    for (int i = 0; i < 64; ++i)
        if (chans_[i].enabled)
            chans_[i].step_mix(mixl, mixr);
    DspData* dsp = reinterpret_cast<DspData*>(regs_ + 0x3000);
    const DspOutVol* out_vol = reinterpret_cast<const DspOutVol*>(regs_ + 0x2000);
    // CDDA (dreamcomp): the drive's samples on both EXTS inputs (sign-extended, as the DSP reads
    // them), silence when no source is attached or nothing plays.
    std::int16_t cd_l = 0, cd_r = 0;
    if (cdda)
        cdda(cd_l, cd_r);
    dsp->EXTS[0] = static_cast<u32>(static_cast<s32>(cd_l));
    dsp->EXTS[1] = static_cast<u32>(static_cast<s32>(cd_r));
    dsp_step();
    const SampleType dry_l = mixl, dry_r = mixr;
    if (!dsp_.stopped)
        for (int i = 0; i < 16; i++)
            volume_pan(static_cast<s16>(dsp->EFREG[i]), out_vol[i].EFSDL,
                       efpan_force()[i] >= 0 ? static_cast<u32>(efpan_force()[i])
                       : g_efpan_set[i].load(std::memory_order_relaxed) >= 0
                           ? static_cast<u32>(g_efpan_set[i].load(std::memory_order_relaxed))
                           : out_vol[i].EFPAN,
                       mixl,
                       mixr);
    // The CD inputs also reach the output directly through EFSDL/EFPAN 16 and 17 (0x2040/0x2044),
    // whether or not the DSP runs (Flycast's aica.cpp does the same).
    if (cd_l | cd_r) {
        volume_pan(cd_l, out_vol[16].EFSDL, out_vol[16].EFPAN, mixl, mixr);
        volume_pan(cd_r, out_vol[17].EFSDL, out_vol[17].EFPAN, mixl, mixr);
    }
    if (probe().on(samples - 1)) {
        std::fprintf(probe().f, "sample %llu dry %d %d dsp %d %d ef",
                     static_cast<unsigned long long>(samples - 1), dry_l, dry_r, mixl - dry_l,
                     mixr - dry_r);
        // DREAM_AICA_PROBE (testing): the 16 DSP outputs and the 16 MIXS inputs, for reverb checks
        for (int i = 0; i < 16; i++)
            std::fprintf(probe().f, " %d", static_cast<int>(static_cast<s16>(dsp->EFREG[i])));
        std::fprintf(probe().f, " mixs");
        for (int i = 0; i < 16; i++)
            std::fprintf(probe().f, " %d", static_cast<int>(dsp_.MIXS_last[i]));
        std::fprintf(probe().f, "\n");
    }
    const CommonRegs* common = reinterpret_cast<const CommonRegs*>(regs_ + 0x2800);
    if (common->Mono)
        mixl = mixr = (mixl + mixr) >> 1;
    const s32 val = kVolumeLut[common->MVOL];
    mixl = static_cast<s32>(fp_mul<s64>(mixl, val, 15));
    mixr = static_cast<s32>(fp_mul<s64>(mixr, val, 15));
    if (common->DAC18B) {
        mixl >>= 2;
        mixr >>= 2;
    }
    // DREAM_AICA_GAIN_DB=N (dreamcomp, testing only, 2026-12-22): scale the final mix by N dB
    // before the clamp. MAME's AICA output stage is 6 dB below Flycast's (which this mixer follows),
    // and some games' mixes clip here; this lets an A/B with more headroom be recorded.
    static const s32 gain_q15 = [] {
        const char* e = std::getenv("DREAM_AICA_GAIN_DB");
        return e ? static_cast<s32>(32768.0 * std::pow(10.0, std::strtod(e, nullptr) / 20.0)) : 32768;
    }();
    if (gain_q15 != 32768) {
        mixl = static_cast<s32>((static_cast<s64>(mixl) * gain_q15) >> 15);
        mixr = static_cast<s32>((static_cast<s64>(mixr) * gain_q15) >> 15);
    }
    if (soft_clip && *soft_clip) {
        // A smooth knee: unchanged below 24576, then tanh into the remaining headroom.
        auto soften = [](s32 x) {
            constexpr float kKnee = 24576.0f, kRange = 32767.0f - 24576.0f;
            const float a = static_cast<float>(x < 0 ? -x : x);
            if (a <= kKnee)
                return x;
            const float y = kKnee + kRange * std::tanh((a - kKnee) / kRange);
            return static_cast<s32>(x < 0 ? -y : y);
        };
        mixl = soften(mixl);
        mixr = soften(mixr);
    }
    mixl = std::clamp(mixl, -32768, 32767);
    mixr = std::clamp(mixr, -32768, 32767);
    if (mixl | mixr)
        ++nonzero_samples;
    left = static_cast<std::int16_t>(mixl);
    right = static_cast<std::int16_t>(mixr);
}

}  // namespace dream::aica

namespace dream::aica {
void set_sample_smoothing(float k) noexcept {
    g_sample_smoothing.store(k, std::memory_order_relaxed);
}
void set_dsp_input_shift(int shift) noexcept {
    g_dsp_input_shift.store(shift < 0 ? -1 : std::clamp(shift, 13, 19), std::memory_order_relaxed);
}
void set_muted_sample_range(std::uint32_t lo, std::uint32_t hi) noexcept {
    g_mute_hi.store(hi, std::memory_order_relaxed);
    g_mute_lo.store(lo < hi ? lo : 0, std::memory_order_relaxed);
}
void set_channel_filter(bool yam) noexcept {
    g_yam_filter_set.store(yam ? 1 : 0, std::memory_order_relaxed);
}
void set_channel_filter_exceptions(const SampleRange* ranges, std::size_t count) noexcept {
    for (std::size_t i = 0; i < g_filter_other.size(); ++i)
        g_filter_other[i].store(i < count && ranges[i].lo < ranges[i].hi ? ranges[i].lo | static_cast<std::uint64_t>(ranges[i].hi) << 32 : 0,
                                std::memory_order_relaxed);
}
void set_effect_output_pan(unsigned output, int pan) noexcept {
    if (output < 16)
        g_efpan_set[output].store(pan < 0 ? -1 : (pan & 0x1F), std::memory_order_relaxed);
}
}  // namespace dream::aica
