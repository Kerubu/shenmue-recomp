// Test aid for the sound-test export (off unless the variable is set; never in normal play).
//
// DREAM_S1_SND_SWAP="LBA,SECTORS,FILE": while the game reads disc sectors LBA..LBA+SECTORS-1,
// hand it the bytes of FILE (one of the player's own disc files, extracted locally) instead,
// zero-padded. Used to make the title screen load and play another sequenced (DTPK .SND) song
// bank through the game's own loading and start code, so a hidden run can record it.
#include <dream/runtime/host_ext.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

class SndSwap final : public dream::host::Extension {
public:
    const char* name() const override { return "snd-swap"; }

    SndSwap() {
        const char* v = std::getenv("DREAM_S1_SND_SWAP");
        if (!v) return;
        char path[1024] = {};
        if (std::sscanf(v, "%u,%u,%1023[^\n]", &lba_, &sectors_, path) != 3) {
            std::fprintf(stderr, "snd-swap: bad DREAM_S1_SND_SWAP (want LBA,SECTORS,FILE)\n");
            return;
        }
        std::ifstream in(path, std::ios::binary);
        data_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (data_.empty()) {
            std::fprintf(stderr, "snd-swap: cannot read %s\n", path);
            return;
        }
        if (data_.size() > std::size_t(sectors_) * 2048)
            std::fprintf(stderr, "snd-swap: %s is %zu bytes, more than the %u sectors read: cut\n",
                         path, data_.size(), sectors_);
        std::fprintf(stderr, "snd-swap: lba %u (+%u sectors) <- %s (%zu bytes)\n", lba_, sectors_,
                     path, data_.size());
        on_ = true;
    }

    void on_disc_sector(std::uint32_t lba, std::uint8_t* user) override {
        if (!on_ || lba < lba_ || lba >= lba_ + sectors_) return;
        const std::size_t at = std::size_t(lba - lba_) * 2048;
        std::memset(user, 0, 2048);
        if (at < data_.size())
            std::memcpy(user, data_.data() + at, std::min<std::size_t>(2048, data_.size() - at));
    }

private:
    bool on_ = false;
    std::uint32_t lba_ = 0, sectors_ = 0;
    std::vector<char> data_;
};

SndSwap g_swap;
dream::host::Register g_swap_reg(g_swap);

}  // namespace
