// Dreamcast modem (dreamcomp): the Rockwell-type 33.6k chip on the G2 bus at 0x00600000, emulated at
// the register level well enough for dial-up software to "dial" and get a connected data line.
// Behaviour follows the register description of Flycast's modem emulation (GPL-2.0; written anew
// here, not copied): an ID area, 33 byte-wide registers four bytes apart from +0x400, a 4 KB DSP
// RAM reached through registers 0x18-0x1D, and the external interrupt ModemIrq.
//
// The game dials by writing the transmit register while the line is idle (no AT commands); about a
// second later the line "rings", the handshake runs once the game raises DTR, and the line is
// connected. Connected bytes go to `send` and come from `receive`: the network side (PPP) plugs in
// there. With nothing plugged in the line connects and stays silent.
//
// DREAM_MODEM_LOG=1 logs line states and every register access (capped) to modem-log.txt and stderr; never the data.
#pragma once

#include <array>
#include <cstdio>
#include <string>
#include <cstdint>
#include <deque>
#include <functional>

#include "dream/runtime/holly/intc.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sched/scheduler.h"

namespace dream::modem {

class Modem final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x00600000u, kEnd = 0x00600800u;

    Modem(sched::Scheduler& sched, holly::Intc& holly);

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    // The network side. `send` gets each byte the game transmits while connected; `receive` returns
    // the next byte for the game, or -1 when none is waiting. `on_connect` / `on_hangup` bracket a
    // call.
    std::function<void(std::uint8_t)> send;
    std::function<int()> receive;
    std::function<void()> on_connect, on_hangup;
    // Offline (dreamcomp): the line rings but is never answered, so the title shows its own
    // "could not connect" and nothing is ever sent. Set when the player declines online play.
    bool offline = false;

    enum class Line { Off, SelfTest, Idle, Dialling, Ringing, Handshake, Connected };
    Line line() const noexcept { return line_; }
    std::uint64_t bytes_out = 0, bytes_in = 0, accesses = 0;

    // Save states: the chip as it lies there. A call under way can't be taken up again: the line's bytes are not in it.
    void state(StateIo& s) {
        s(r_, dsp_, line_, selftest_step_, dsp_wide_, downloading_, sum_, saved_1b_, download_bytes_, byte_cycles_, dial_start_, tx_level_);
        s(v14_state_, v14_bits_, v14_char_, v14_out_, v14_out_count_, bytes_out, bytes_in, accesses);
        if (s.loading())
            rx_.clear();
    }

private:
    void reset_registers();
    void power_on_defaults();
    void set_line(Line l);
    void step(std::uint64_t now);
    void arm(std::uint64_t cycles);
    void maybe_handshake();
    void status_changed();
    void update_irq();
    std::uint8_t compose(unsigned reg);
    void log_access(bool wr, unsigned reg, unsigned value);
    void log_line(const char* text);  // with DREAM_MODEM_LOG=1: to modem-log.txt and stderr

    sched::Scheduler& sched_;
    holly::Intc& holly_;
    int event_ = -1;
    std::array<std::uint8_t, 0x21> r_{};
    std::array<std::uint8_t, 0x1000> dsp_{};
    std::deque<std::uint8_t> rx_;
    // Synchronous mode (08 bit 7 clear): the line carries a bit stream and characters travel in
    // it with start and stop bits (V.14), least significant bit first. The game frames and
    // unframes them itself; the PC's end sends and expects plain characters, so the modem
    // converts both ways.
    void sync_bits_in(std::uint8_t b);   // the game's bits -> characters for the line
    std::uint8_t sync_byte_out();         // the line's characters -> bits for the game
    bool sync_mode() const { return !(r_[0x08] & 0x80u); }
    int v14_state_ = 0;         // 0 idle (ones), 1 data bits, 2 waiting for the stop bit
    unsigned v14_bits_ = 0;
    std::uint8_t v14_char_ = 0;
    std::uint64_t v14_out_ = 0; // bits for the game, next one lowest
    unsigned v14_out_count_ = 0;
    unsigned tx_level_ = 0;  // bytes in the transmit FIFO not yet "sent" down the line
    Line line_ = Line::Off;
    unsigned selftest_step_ = 0;
    bool dsp_wide_ = false;
    bool downloading_ = false;  // a module download into the chip is running (ABCODE)
    std::uint8_t sum_ = 0, saved_1b_ = 0;
    unsigned download_bytes_ = 0;
    std::uint64_t byte_cycles_ = 0;
    std::uint64_t dial_start_ = 0;
    bool log_ = false;  // DREAM_MODEM_LOG
    unsigned logged_ = 0;
    std::FILE* log_file_ = nullptr;
    bool log_file_tried_ = false;
    std::string last_line_;
    unsigned repeats_ = 0;
    double first_repeat_s_ = 0;
};

}  // namespace dream::modem
