#include "dream/runtime/modem/modem.h"

#include <cstdio>
#include <cstdlib>

namespace dream::modem {
namespace {

// Register numbers and bits (bit 0 = least significant).
enum : unsigned {
    kRbuffer = 0x00, kR01 = 0x01, kR02 = 0x02, kR03 = 0x03, kR04 = 0x04, kR08 = 0x08, kR09 = 0x09,
    kR0B = 0x0B, kR0C = 0x0C, kR0D = 0x0D, kR0E = 0x0E, kR0F = 0x0F, kTbuffer = 0x10, kConf = 0x12,
    kR13 = 0x13, kR15 = 0x15, kR1A = 0x1A, kMeaddL = 0x1C, kR1D = 0x1D, kR1E = 0x1E, kR1F = 0x1F,
    kMedaL = 0x18, kMedaM = 0x19, kResetReg = 0x20, kAbcode = 0x14,
};
constexpr std::uint8_t kRxhf = 1u << 1, kTxhf = 1u << 2;            // 01
constexpr std::uint8_t kTde = 1u << 6;                                // 02
constexpr std::uint8_t kRlsde = 1u << 4;                              // 03
constexpr std::uint8_t kFifoEn = 1u << 4;                             // 04
constexpr std::uint8_t kRts = 1u << 0;                                // 08
constexpr std::uint8_t kDtr = 1u << 0, kData = 1u << 2, kDtmf = 1u << 5;  // 09
constexpr std::uint8_t kToneA = 1u << 7, kToneB = 1u << 6, kToneC = 1u << 5, kAtv25 = 1u << 4;  // 0B
constexpr std::uint8_t kRxfne = 1u << 1;                              // 0C
constexpr std::uint8_t kTxfnf = 1u << 1;                              // 0D
constexpr std::uint8_t kRtsdt = 1u << 1, kRi = 1u << 3, kDsr = 1u << 4, kCts = 1u << 5,
                       kFed = 1u << 6, kRlsd = 1u << 7;               // 0F
constexpr std::uint8_t kAuto = 1u << 3;                               // 15
constexpr std::uint8_t kSfres = 1u << 7;                              // 1A
constexpr std::uint8_t kMemw = 1u << 5, kMeacc = 1u << 7;             // 1D
constexpr std::uint8_t kRdbf = 1u << 0, kRdbie = 1u << 2, kTdbe = 1u << 3, kTdbie = 1u << 5,
                       kRdbia = 1u << 6, kTdbia = 1u << 7;           // 1E
constexpr std::uint8_t kNewc = 1u << 0, kNcie = 1u << 2, kNews = 1u << 3, kNsie = 1u << 4,
                       kNcia = 1u << 6, kNsia = 1u << 7;              // 1F

// Bits the host may write, per register (the rest are status the chip owns).
constexpr std::uint8_t kWritable[0x21] = {
    0x00, 0xE0, 0xEF, 0xF3, 0x95, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x01, 0x00, 0x20, 0x03,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF7, 0x00, 0xFF, 0xBF, 0x24, 0x1D,
    0xFF,
};

constexpr std::uint64_t kMs = sched::kSh4Clock / 1000;

// Self-test results the chip shows in registers 0x11-0x1D (and 0x00) while it tests itself; titles
// poll 0x1A-0x1D for them after a reset. Controller stage first, then the DSP stage 50 ms later.
constexpr std::uint8_t kSelfTestController[0x1E] = {
    0x41, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0x42, 0x30, 0x37, 0x01, 0x08, 0x35, 0x38, 0x4C, 0x5F, 0x36, 0x55, 0x3C, 0xEA};
constexpr std::uint8_t kSelfTestDsp[0x1C] = {
    0x41, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0x20, 0x30, 0x37, 0x09, 0x0A, 0xFA, 0x00, 0xEE, 0x46, 0x83, 0xF0};

const char* line_name(Modem::Line l) {
    switch (l) {
    case Modem::Line::Off: return "off";
    case Modem::Line::SelfTest: return "self-test";
    case Modem::Line::Idle: return "idle";
    case Modem::Line::Dialling: return "dialling";
    case Modem::Line::Ringing: return "ringing";
    case Modem::Line::Handshake: return "handshake";
    case Modem::Line::Connected: return "connected";
    }
    return "?";
}

// What a CONF (mode) value means once connected: the line's sending rate in bit/s (0 = not a
// usable mode) and the chip's SPEED code for register 0E. V.90 and K56flex send at 33.6k
// (SPEED 0x10); V.34 modes C1-CE are 2.4k steps (SPEED = CONF - 0xC0 + 2); the older modes are
// fixed rates with their own codes.
struct LineRate {
    unsigned bps;
    std::uint8_t speed;
};
LineRate rate_for(std::uint8_t conf) {
    if (conf >= 0xE1 && conf <= 0xF6) return {33600, 0x10};       // V.90
    if (conf >= 0x91 && conf <= 0x9D) return {33600, 0x10};       // K56flex
    if (conf >= 0xC1 && conf <= 0xCE)                             // V.34
        return {2400u * (conf - 0xC0u), static_cast<std::uint8_t>(conf - 0xC0 + 2)};
    unsigned bps = 0;
    switch (conf) {
    case 0x31: case 0x76: case 0xB1: bps = 14400; break;          // V.33, V.32bis, V.17
    case 0x32: case 0x72: case 0xB2: bps = 12000; break;
    case 0x34: case 0x74: case 0x75: case 0xB4: case 0x14: bps = 9600; break;
    case 0x38: case 0x78: case 0xB8: case 0x12: bps = 7200; break;
    case 0x71: case 0x11: case 0x02: case 0x23: bps = 4800; break;
    case 0x01: case 0x84: bps = 2400; break;
    case 0x82: case 0x52: case 0x62: bps = 1200; break;
    case 0x51: bps = 600; break;
    default: return {0, 0};
    }
    std::uint8_t code = 0;
    switch (bps) {
    case 14400: code = 7; break;
    case 12000: code = 6; break;
    case 9600: code = 5; break;
    case 7200: code = 8; break;
    case 4800: code = 4; break;
    case 2400: code = 3; break;
    case 1200: code = 2; break;
    case 600: code = 1; break;
    }
    return {bps, code};
}

}  // namespace

Modem::Modem(sched::Scheduler& sched, holly::Intc& holly) : sched_(sched), holly_(holly) {
    const char* e = std::getenv("DREAM_MODEM_LOG");
    log_ = e && *e && *e != '0';
    event_ = sched_.add("modem", [this](std::uint64_t now, std::uint64_t) { step(now); });
}

void Modem::arm(std::uint64_t cycles) { sched_.request(event_, cycles); }

void Modem::reset_registers() {
    r_.fill(0);
    rx_.clear();
    v14_state_ = 0;
    v14_out_ = 0;
    v14_out_count_ = 0;
    tx_level_ = 0;
    dsp_wide_ = false;
}

void Modem::power_on_defaults() {
    reset_registers();
    r_[0x05] = 0x08;
    r_[0x07] = 0x80;
    r_[kR15] = 0x30;
    r_[kConf] = 0x76;
    r_[kR09] |= kData | kDtmf;
    r_[kR03] |= kRlsde;
    r_[kR02] |= kTde;
    r_[kR13] = 9;
    r_[kR1E] |= kTdbe;
}

void Modem::set_line(Line l) {
    if (l == line_)
        return;
    {
        char t[96];
        std::snprintf(t, sizeof t, "%s -> %s", line_name(line_), line_name(l));
        log_line(t);
    }
    const Line was = line_;
    line_ = l;
    if (was == Line::Connected && on_hangup)
        on_hangup();
    if (l == Line::Connected && on_connect)
        on_connect();
}

// Nothing is written down in normal play. With DREAM_MODEM_LOG=1 every line goes to modem-log.txt in the
// working folder and to stderr; what the title sends and gets is never in it (see log_access).
// The game polls a few registers thousands of times a second while it waits: a run of identical
// lines is written once with its count, so the log keeps what happened before and after.
void Modem::log_line(const char* text) {
    if (!log_)
        return;
    const double s = static_cast<double>(sched_.now()) / 200e6;
    if (text == last_line_) {
        if (repeats_++ == 0)
            first_repeat_s_ = s;
        return;
    }
    if (!log_file_tried_) {
        log_file_tried_ = true;
        log_file_ = std::fopen("modem-log.txt", "w");
    }
    char buf[192];
    int n = 0;
    if (repeats_ > 0)
        n = std::snprintf(buf, sizeof buf, "          (repeated %u more times, %.3f-%.3f s)\n", repeats_,
                          first_repeat_s_, s);
    if (logged_ < 200000) {
        ++logged_;
        char line[160];
        std::snprintf(line, sizeof line, "%10.3f modem: %s\n", s, text);
        if (log_file_) {
            if (n > 0) std::fputs(buf, log_file_);
            std::fputs(line, log_file_);
            std::fflush(log_file_);
        }
        if (log_) {
            if (n > 0) std::fputs(buf, stderr);
            std::fputs(line, stderr);
        }
    }
    last_line_ = text;
    repeats_ = 0;
}

void Modem::log_access(bool wr, unsigned reg, unsigned value) {
    ++accesses;
    if (downloading_ && (reg == kTbuffer || reg == kR0D))
        return;
    char t[64];
    // The two data registers carry all the title sends and gets (its login name, its requests, the
    // save it uploads): only that a byte went through is written down, never which.
    if (reg == kTbuffer || reg == kRbuffer)
        std::snprintf(t, sizeof t, "%s r%02X -- (%s)", wr ? "w" : "r", reg, line_name(line_));
    else
        std::snprintf(t, sizeof t, "%s r%02X %02X (%s)", wr ? "w" : "r", reg, value & 0xFF, line_name(line_));
    log_line(t);
}

std::uint8_t Modem::compose(unsigned reg) {
    std::uint8_t v = r_[reg];
    switch (reg) {
    case kR01: {
        v &= static_cast<std::uint8_t>(~(kRxhf | kTxhf));
        if (rx_.size() >= 8) v |= kRxhf;
        const bool fifo = (r_[kR04] & kFifoEn) != 0;
        if (fifo ? tx_level_ >= 8 : tx_level_ >= 1) v |= kTxhf;
        break;
    }
    case kR0B:
        v &= static_cast<std::uint8_t>(~(kToneA | kToneB | kToneC));
        if (line_ == Line::Idle) v |= kToneA | kToneB | kToneC;  // dial tone
        break;
    case kR0C:
        v &= static_cast<std::uint8_t>(~kRxfne);
        if ((r_[kR04] & kFifoEn) && !rx_.empty()) v |= kRxfne;
        break;
    case kR0D: {
        v &= static_cast<std::uint8_t>(~kTxfnf);
        const bool fifo = (r_[kR04] & kFifoEn) != 0;
        if (fifo ? tx_level_ <= 15 : tx_level_ == 0) v |= kTxfnf;
        break;
    }
    case kR0F:
        v &= static_cast<std::uint8_t>(~kCts);
        if ((r_[kR08] & kRts) && line_ == Line::Connected) v |= kCts;
        break;
    default:
        break;
    }
    return v;
}

std::uint32_t Modem::read(std::uint32_t addr, unsigned) {
    const unsigned word = (addr & 0x7FFu) >> 2;
    if (word < 0x100)
        return (word & 1u) ? 0x10u : 0x02u;  // ID: Rockwell 33.6k, USA
    const unsigned reg = word - 0x100;
    if (reg > kResetReg)
        return 0;
    std::uint8_t v;
    if (line_ == Line::Off) {
        v = 0;
    } else if (line_ == Line::SelfTest) {
        v = reg == kTbuffer ? 0 : r_[reg];
    } else if (reg == kRbuffer) {
        v = 0;
        if (!rx_.empty()) {
            v = rx_.front();
            rx_.pop_front();
        }
        r_[kR1E] = static_cast<std::uint8_t>(r_[kR1E] & ~kRdbf);
        if (!rx_.empty()) {
            const unsigned trig[4] = {1, 4, 8, 12};
            if (rx_.size() >= trig[dsp_[0x32C] >> 6]) r_[kR1E] |= kRdbf;
        }
        update_irq();
    } else {
        v = compose(reg);
    }
    log_access(false, reg, v);
    return v;
}

void Modem::write(std::uint32_t addr, std::uint32_t value, unsigned) {
    const unsigned word = (addr & 0x7FFu) >> 2;
    if (word < 0x100)
        return;
    const unsigned reg = word - 0x100;
    if (reg > kResetReg)
        return;
    const auto b = static_cast<std::uint8_t>(value);
    log_access(true, reg, b);
    if (reg == kResetReg) {
        if (b == 0) {
            reset_registers();
            set_line(Line::Off);
            sched_.cancel(event_);
        } else if (line_ == Line::Off) {
            reset_registers();
            for (unsigned i = 0; i < sizeof kSelfTestController; ++i)
                if (i == 0 || i >= 0x11) r_[i] = kSelfTestController[i];
            r_[kR1E] = kTdbe;
            selftest_step_ = 0;
            set_line(Line::SelfTest);
            arm(50 * kMs);
        }
        update_irq();
        return;
    }
    if (reg == 0x14 && line_ != Line::SelfTest && line_ != Line::Off) {
        // ABCODE: 0x4F / 0x5F start a module download into the chip, 0 ends it with its checksum
        // in SECRXB (0x16), SECTXB (0x17) = 0xFF; 0x1B shows the download code meanwhile.
        if (b == 0x4F || b == 0x5F) {
            if (!downloading_) saved_1b_ = r_[0x1B];
            downloading_ = true;
            sum_ = 0;
            download_bytes_ = 0;
            r_[0x1B] = b;
        } else if (b == 0 && downloading_) {
            downloading_ = false;
            if (log_)
                std::fprintf(stderr, "modem: module download done, %u bytes, checksum %02X\n",
                             download_bytes_, sum_);
            r_[0x17] = 0xFF;
            r_[0x16] = sum_;
            r_[0x1B] = saved_1b_;
        }
        r_[0x14] = b;
        update_irq();
        return;
    }
    if (reg == kTbuffer && downloading_) {
        sum_ = static_cast<std::uint8_t>(((sum_ << 1) | (sum_ >> 7)) + b);
        ++download_bytes_;
        return;
    }
    if (reg == kTbuffer) {
        if (line_ == Line::Idle) {
            set_line(Line::Dialling);
            dial_start_ = sched_.now();
            arm(100 * kMs);
        } else if (line_ == Line::Connected && (r_[kR08] & kRts)) {
            if (sync_mode())
                sync_bits_in(b);
            else if (send)
                send(b);
            ++bytes_out;
            ++tx_level_;
            r_[kR1E] = static_cast<std::uint8_t>(r_[kR1E] & ~kTdbe);
        }
        update_irq();
        return;
    }
    if (line_ == Line::SelfTest || line_ == Line::Off)
        return;  // the chip ignores the host while it is off or testing itself
    const std::uint8_t mask = kWritable[reg];
    r_[reg] = static_cast<std::uint8_t>((r_[reg] & ~mask) | (b & mask));
    switch (reg) {
    case kMedaM:
        dsp_wide_ = true;
        break;
    case kR1D:
        if (b & kMeacc) {
            const unsigned a = (r_[kMeaddL] | ((r_[kR1D] & 0x0Fu) << 8)) & 0xFFFu;
            if (b & kMemw) {
                dsp_[a] = r_[kMedaL];
                if (dsp_wide_ && a + 1 < dsp_.size()) dsp_[a + 1] = r_[kMedaM];
            } else {
                r_[kMedaL] = dsp_[a];
                r_[kMedaM] = a + 1 < dsp_.size() ? dsp_[a + 1] : 0;
            }
            dsp_wide_ = false;
            r_[kR1D] = static_cast<std::uint8_t>(r_[kR1D] & ~kMeacc);
        }
        break;
    case kR1A:
        if (b & kSfres) r_[kR1A] = static_cast<std::uint8_t>(r_[kR1A] & ~kSfres);
        break;
    case kR1F:
        if (b & kNewc) {
            // New configuration accepted.
            r_[kR1F] = static_cast<std::uint8_t>(r_[kR1F] & ~kNewc);
            if (r_[kR1F] & kNcie) r_[kR1F] |= kNcia;
        }
        if (!(r_[kR1F] & kNcie)) r_[kR1F] = static_cast<std::uint8_t>(r_[kR1F] & ~kNcia);
        if (!(r_[kR1F] & kNews)) r_[kR1F] = static_cast<std::uint8_t>(r_[kR1F] & ~kNsia);
        break;
    case kR09:
        if (line_ == Line::Connected && !(b & kDtr)) {
            r_[kR0F] = static_cast<std::uint8_t>(r_[kR0F] & ~(kDsr | kRlsd | kFed));
            set_line(Line::Idle);
            status_changed();
            sched_.cancel(event_);
        }
        maybe_handshake();
        break;
    case kR15:
        maybe_handshake();
        break;
    default:
        break;
    }
    update_irq();
}

void Modem::sync_bits_in(std::uint8_t b) {
    for (int i = 0; i < 8; ++i, b >>= 1) {
        const unsigned bit = b & 1u;
        switch (v14_state_) {
        case 0:  // stop bits / idle: a 0 starts a character
            if (!bit) {
                v14_state_ = 1;
                v14_bits_ = 0;
                v14_char_ = 0;
            }
            break;
        case 1:
            v14_char_ = static_cast<std::uint8_t>((v14_char_ >> 1) | (bit << 7));
            if (++v14_bits_ == 8) {
                if (send) send(v14_char_);
                v14_state_ = 2;
            }
            break;
        default:  // the stop bit (a 0 here is a missing stop bit: take it as the next start)
            if (!bit) {
                v14_state_ = 1;
                v14_bits_ = 0;
                v14_char_ = 0;
            } else {
                v14_state_ = 0;
            }
            break;
        }
    }
}

std::uint8_t Modem::sync_byte_out() {
    while (v14_out_count_ < 8) {
        const int ch = receive ? receive() : -1;
        if (ch < 0) {
            // Nothing to send: idle ones, enough to finish the byte.
            const unsigned fill = 8 - v14_out_count_;
            v14_out_ |= ((1ull << fill) - 1) << v14_out_count_;
            v14_out_count_ += fill;
            break;
        }
        ++bytes_in;
        // start bit 0, eight data bits, one stop bit 1
        const std::uint64_t framed = (static_cast<std::uint64_t>(ch & 0xFF) << 1) | (1ull << 9);
        v14_out_ |= framed << v14_out_count_;
        v14_out_count_ += 10;
    }
    const auto out = static_cast<std::uint8_t>(v14_out_ & 0xFFu);
    v14_out_ >>= 8;
    v14_out_count_ -= 8;
    return out;
}

void Modem::maybe_handshake() {
    if (line_ != Line::Ringing || offline)
        return;
    if ((r_[kR09] & kDtr) && ((r_[kR09] & kData) || (r_[kR15] & kAuto))) {
        set_line(Line::Handshake);
        // V.8 automatic mode (CONF 0xAA): the answer tone (ANSam) is heard first.
        if (r_[kConf] == 0xAA) dsp_[0x302] |= 1u << 3;
        r_[kR0F] = static_cast<std::uint8_t>(r_[kR0F] & ~kRi);
        r_[kR0B] = static_cast<std::uint8_t>(r_[kR0B] & ~kAtv25);
        arm(500 * kMs);
    }
}

void Modem::status_changed() {
    if (r_[kR1F] & kNsie) r_[kR1F] |= kNews | kNsia;
}

void Modem::update_irq() {
    std::uint8_t e = r_[kR1E];
    e = static_cast<std::uint8_t>(e & ~(kRdbia | kTdbia));
    if ((e & kRdbie) && (e & kRdbf)) e |= kRdbia;
    if ((e & kTdbie) && (e & kTdbe)) e |= kTdbia;
    r_[kR1E] = e;
    const bool on = (r_[kR1F] & (kNcia | kNsia)) || (e & (kRdbia | kTdbia));
    if (on && !holly_.raised(holly::Irq::ModemIrq))
        holly_.raise(holly::Irq::ModemIrq);
    else if (!on && holly_.raised(holly::Irq::ModemIrq))
        holly_.clear(holly::Irq::ModemIrq);
}

void Modem::step(std::uint64_t now) {
    switch (line_) {
    case Line::SelfTest:
        if (++selftest_step_ == 1) {
            for (unsigned i = 0; i < sizeof kSelfTestDsp; ++i)
                if (i == 0 || i >= 0x11) r_[i] = kSelfTestDsp[i];
            r_[kR1E] |= kTdbe;
            arm(50 * kMs);
        } else {
            power_on_defaults();
            set_line(Line::Idle);
        }
        break;
    case Line::Dialling:
        if (now - dial_start_ >= 1000 * kMs) {
            set_line(Line::Ringing);
            if (!(r_[kR09] & kData)) {
                r_[kR0F] |= kRi;
                r_[kR0B] |= kAtv25;
            }
            status_changed();
            maybe_handshake();
            if (line_ == Line::Ringing) arm(100 * kMs);
        } else {
            arm(100 * kMs);
        }
        break;
    case Line::Ringing:
        maybe_handshake();
        if (line_ == Line::Ringing) arm(100 * kMs);
        break;
    case Line::Handshake: {
        if (r_[kR03] & kRlsde) r_[kR0F] |= kRlsd;
        if (r_[kConf] == 0xAA) {
            // V.8 automatic mode ends with the modems agreeing a mode, which replaces 0xAA in CONF,
            // and leaves what was heard in DSP RAM: the game reads 0x301-0x303 and hangs up if
            // they are empty (Passport, 2026-12-21). The mode is the best one the game allowed:
            // V.90 when its V.8 settings enable it (0x6A3 bit 0, 0x6A2 bit 5; the low bits of
            // 0x6A2 give the V.90 rate), else the mode it set at 0x309.
            dsp_[0x302] = static_cast<std::uint8_t>(((dsp_[0x302] | (1u << 4)) & 0x1Fu) | (dsp_[0x304] & 0xE0u));
            dsp_[0x301] |= 1u << 4;   // JM (joint menu) received
            dsp_[0x303] |= 0xE1;      // protocol and GSTN octets received
            dsp_[0x2E3] = 5;          // symbol rate 3429
            if ((dsp_[0x6A3] & 1u) && (dsp_[0x6A2] & 0x20u)) {
                r_[kConf] = static_cast<std::uint8_t>(0xE0u | (dsp_[0x6A2] & 0x1Fu));
                dsp_[0x6C1] = 0xFF;   // V.90 server data rate mask
                dsp_[0x6C2] = 0xFF;
                dsp_[0x6C3] = 0x3F;
            } else {
                r_[kConf] = dsp_[0x309];
            }
            dsp_[0x239] = 12;         // round-trip delay at 3429 baud
        }
        const LineRate lr = rate_for(r_[kConf]);
        if (r_[kConf] >= 0xC0 && r_[kConf] <= 0xCE) {
            dsp_[0x2E4] = static_cast<std::uint8_t>(r_[kConf] - 0xC0);
            dsp_[0x2E5] = dsp_[0x2E4];
        } else if (r_[kConf] >= 0xE0 && r_[kConf] <= 0xF6) {
            dsp_[0x2E4] = static_cast<std::uint8_t>(r_[kConf] - 0xE0);
            dsp_[0x2E5] = 0x0D;
        }
        if (r_[kR15] & kAuto) {
            r_[kR09] |= kData;
            r_[kR15] = static_cast<std::uint8_t>(r_[kR15] & ~kAuto);
        }
        dsp_[0x208] = 0xFF;  // the far modem's V.34 rates: all, asymmetric allowed
        dsp_[0x209] = 0xBF;
        {
            char t[80];
            std::snprintf(t, sizeof t, "agreed mode CONF %02X, %u bit/s", r_[kConf], lr.bps);
            log_line(t);
        }
        if (lr.bps == 0) {
            r_[kAbcode] = 1;  // no usable mode: the handshake fails
            r_[kR1F] |= kNews;
            status_changed();
            set_line(Line::Idle);
            break;
        }
        r_[kAbcode] = 0;
        r_[kR0E] = static_cast<std::uint8_t>((r_[kR0E] & 0xE0u) | lr.speed);
        byte_cycles_ = sched::kSh4Clock * 8 / lr.bps;
        // DREAM_MODEM_SPEEDUP=N (1-64) moves bytes N times faster than the agreed rate while
        // the game is still told that rate. Nothing can be lost: a byte is taken from the PC
        // side only when the 16-byte receive buffer has room. Off (1) unless set; for testing.
        if (const char* e = std::getenv("DREAM_MODEM_SPEEDUP")) {
            const long n = std::strtol(e, nullptr, 10);
            if (n > 1 && n <= 64) {
                byte_cycles_ /= static_cast<std::uint64_t>(n);
                char t[64];
                std::snprintf(t, sizeof t, "line speed-up x%ld for testing", n);
                log_line(t);
            }
        }
        r_[kR0F] |= kDsr | kFed;
        if (r_[kR02] & (1u << 3)) r_[kR0F] |= kRtsdt;
        r_[kR1E] |= kTdbe;
        set_line(Line::Connected);
        status_changed();
        arm(byte_cycles_);
        break;
    }
    case Line::Connected: {
        if (tx_level_ > 0) --tx_level_;
        if (tx_level_ == 0) r_[kR1E] |= kTdbe;
        if (rx_.size() < 16 && sync_mode()) {
            rx_.push_back(sync_byte_out());  // a synchronous line always carries bits
        } else if (rx_.size() < 16 && receive) {
            const int c = receive();
            if (c >= 0) {
                rx_.push_back(static_cast<std::uint8_t>(c));
                ++bytes_in;
            }
        }
        const unsigned trig[4] = {1, 4, 8, 12};
        if (rx_.size() >= trig[dsp_[0x32C] >> 6]) r_[kR1E] |= kRdbf;
        arm(byte_cycles_);
        break;
    }
    default:
        break;
    }
    update_irq();
}

}  // namespace dream::modem
