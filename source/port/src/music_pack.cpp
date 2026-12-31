// Music pack (Shenmue I, PAL disc 1 v1.001): the player's own rip of the "Shenmue Orchestra
// Version" CD replaces the opening's streamed music. Nothing of the CD is in this repository: the
// port reads the player's FLAC files from the folder given with --music DIR (or DREAM_MUSIC_DIR)
// at run time, and plays them only on this PC.
//
// The opening streams two songs from SCENE/01/STREAM/BGM01.AFS (entries 0 and 1: SPSD, 4-bit
// ADPCM, mono 22 050 Hz, 41.2 s and 124.5 s). With the CD's track 6 found:
//  - the two songs' audio data is served as silence: bytes of 0x80, i.e. nibbles 0 and 8, the
//    smallest step up then down, so the AICA's ADPCM decoder stays at zero (all-zero data would be
//    the smallest step up every sample: a ramp to full scale, measured 2026-12-21: the output
//    clipped and the limiter drowned the dialogue). Each entry's 0x40-byte SPSD header is kept,
//    so the game's own timing is unchanged;
//  - track 6 starts once, from its beginning, when the game starts reading song 1, and plays on
//    through the gap and through song 2 (the player's choice, 2026-12-21: song 1 ending does
//    nothing, song 2 is only muted and starts nothing);
//  - it fades out over one second at the end of the opening's music: song 2 read to its end (plus
//    the stream's few seconds of buffer), a song that stops being read part way (the opening
//    skipped), song 2 not starting within 120 s of song 1's end (measured gap: about 35 s), or
//    the game streaming another song of the archive.
// Without the folder or the track, nothing changes.
//
// Tracks are found by tag, never by title. Albums known (kAlbums): the Orchestra Version
// (POCX-1116: ALBUM containing "Orchestra Version") and the 2-disc Original Sound Track
// (TYCY-10034~5: ALBUM containing "Original Sound Track"/"Original Soundtrack" and "Yokosuka",
// disc from "Disc N" in the tag). A folder named after the catalogue number also identifies the
// album, and a "discN" folder the disc. TRACKNUMBER gives the track; a file without it falls back
// to a "Track NN" file name, and a file with neither is skipped with a warning. Every track is
// checked against the album's listed length (kLengthToleranceSeconds); out of range = skipped.
// The opening's two songs are handled as above (Orchestra Version track 6, built in). Every other
// streamed song of BGM01/02/03.AFS (discs 1-3) follows music-map.ini, written by the player with
// the music mapper (tools/s1mapper): see StreamMap below. Sequenced (.SND) songs: see seq_vblank
// (2026-12-22): the bank's notes are muted in the sound chip and the track follows the game's
// own song volume.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <iterator>
#include <tuple>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dream/runtime/aica/aica.h"
#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/gdrom/mod_disc.h"
#include "dream/runtime/host_ext.h"
#include "dream/runtime/system.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
static void name_this_thread() {  // the name a debugger or a profiler shows; from Windows 10 on
    using SetName = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    if (const HMODULE m = GetModuleHandleW(L"kernel32.dll"))
        if (const auto set = reinterpret_cast<SetName>(reinterpret_cast<void*>(GetProcAddress(m, "SetThreadDescription")))) set(GetCurrentThread(), L"songs");
}
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace {

namespace fs = std::filesystem;

// BGM01.AFS on PAL disc 1 (v1.001): absolute LBAs of the two entries and their sizes in sectors.
constexpr std::uint32_t kSong1Lba = 315547, kSong1Sectors = 444;    // 909 312 bytes
constexpr std::uint32_t kSong2Lba = 315991, kSong2Sectors = 1341;   // 2 746 368 bytes
constexpr std::uint32_t kArchiveLba = 315291, kArchiveSectors = 2465;
constexpr std::uint32_t kHeaderBytes = 0x40;
constexpr int kTrack = 6;
constexpr std::uint64_t kRate = 44100;
// Silence between the game's first opening song starting and track 6 starting from its own 0:00
// (2026-12-21: 0.5 s; 2026-12-22: 0.25 s). Tweak here.
constexpr double kStartDelaySeconds = 0.25;

// Soundtrack albums and their track lengths as the public album listings give them
// (squareenixmusic.com, read 2026-12-22), "m:ss" per track, per disc. A rip whose track is further
// than kLengthToleranceSeconds from this is not used (2026-12-22: +-3 s).
struct Album {
    const char* catalogue;       // also matched against folder names (lower case)
    const char* folder_alt;      // second folder spelling, or nullptr
    const char* title;
    const char* tag_all[2];      // ALBUM tag must contain all of these (lower case; nullptr = unused)
    const char* tag_any[2];      // ... and one of these (nullptr = unused)
    const char* discs[2];        // per disc: space-separated m:ss
};
constexpr Album kAlbums[] = {
    {"pocx-1116", nullptr, "Shenmue Orchestra Version", {"orchestra version", nullptr}, {nullptr, nullptr},
     {"5:10 3:54 4:12 3:06 5:13 6:01 6:29 3:51", nullptr}},
    {"tycy-10034", "tycy-10035", "Shenmue chapter 1 -yokosuka- Original Sound Track",
     {"yokosuka", nullptr}, {"original sound track", "original soundtrack"},
     {"3:59 3:01 6:19 3:29 2:15 2:53 1:40 3:17 3:56 1:03 2:18 2:07 3:01 2:34 2:18 1:31 0:54 6:21 8:08 6:18",
      "3:34 3:33 2:27 4:50 3:33 3:50 2:25 3:05 4:10 1:54 3:40 2:02 1:35 1:18 2:03 2:21 2:42 5:02 4:58"}},
};
constexpr int kOrchestra = 0;
constexpr double kLengthToleranceSeconds = 3.0;

// Listed length of a track in seconds, or -1 if the album/disc has no such track.
int listed_seconds(int album, int disc, int track) {
    if (disc < 1 || disc > 2 || !kAlbums[album].discs[disc - 1]) return -1;
    const char* p = kAlbums[album].discs[disc - 1];
    for (int n = 1; *p; ++n) {
        int m = 0, sec = 0, used = 0;
        if (std::sscanf(p, "%d:%d%n", &m, &sec, &used) != 2) return -1;
        if (n == track) return m * 60 + sec;
        p += used;
        while (*p == ' ') ++p;
    }
    return -1;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// FLAC STREAMINFO length (seconds, -1 if unknown) and Vorbis comments ALBUM and TRACKNUMBER
// ("6" or "6/12"). False if not a FLAC file.
bool flac_tags(const fs::path& p, std::string& album, int& track, double& seconds) {
    seconds = -1;
    std::ifstream f(p, std::ios::binary);
    char magic[4];
    if (!f.read(magic, 4) || std::memcmp(magic, "fLaC", 4) != 0) return false;
    for (;;) {
        unsigned char h[4];
        if (!f.read(reinterpret_cast<char*>(h), 4)) return true;
        const bool last = h[0] & 0x80;
        const unsigned type = h[0] & 0x7F;
        const std::uint32_t len = (h[1] << 16) | (h[2] << 8) | h[3];
        if (type == 0 && len >= 18) {
            unsigned char si[18];
            if (!f.read(reinterpret_cast<char*>(si), 18)) return true;
            const std::uint32_t rate = (si[10] << 12) | (si[11] << 4) | (si[12] >> 4);
            const std::uint64_t total = (static_cast<std::uint64_t>(si[13] & 0x0F) << 32) |
                                        (static_cast<std::uint64_t>(si[14]) << 24) | (si[15] << 16) |
                                        (si[16] << 8) | si[17];
            if (rate && total) seconds = static_cast<double>(total) / rate;
            f.seekg(len - 18, std::ios::cur);
            if (last) return true;
            continue;
        }
        if (type == 4 && len < (1u << 24)) {
            std::vector<unsigned char> b(len);
            if (!f.read(reinterpret_cast<char*>(b.data()), len)) return true;
            auto le32 = [&](std::size_t o) -> std::uint32_t {
                return o + 4 <= b.size() ? b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) |
                                               (static_cast<std::uint32_t>(b[o + 3]) << 24)
                                         : 0xFFFFFFFFu;
            };
            std::size_t o = 0;
            const std::uint32_t vlen = le32(o);
            if (vlen > b.size()) return true;
            o += 4 + vlen;
            const std::uint32_t n = le32(o);
            o += 4;
            for (std::uint32_t i = 0; i < n && o + 4 <= b.size(); ++i) {
                const std::uint32_t l = le32(o);
                o += 4;
                if (l > b.size() - o) break;
                const std::string kv(reinterpret_cast<const char*>(&b[o]), l);
                o += l;
                const auto eq = kv.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = lower(kv.substr(0, eq)), val = kv.substr(eq + 1);
                if (key == "album") album = val;
                if (key == "tracknumber") track = std::atoi(val.c_str());
            }
            return true;
        }
        f.seekg(len, std::ios::cur);
        if (last) return true;
    }
}

// "Track 06.flac" -> 6; 0 if the name has no "track NN".
int track_from_name(const fs::path& p) {
    const std::string n = lower(p.stem().string());
    const auto at = n.find("track");
    if (at == std::string::npos) return 0;
    std::size_t i = at + 5;
    while (i < n.size() && (n[i] == ' ' || n[i] == '_' || n[i] == '-')) ++i;
    return (i < n.size() && std::isdigit(static_cast<unsigned char>(n[i]))) ? std::atoi(&n[i]) : 0;
}

#ifdef _WIN32
// Decodes a whole file to 16-bit stereo 44.1 kHz with Windows' own decoders (Media Foundation
// decodes FLAC on Windows 10 and later). Empty on failure, with `why` set.
std::vector<std::int16_t> decode(const fs::path& p, std::string& why) {
    std::vector<std::int16_t> out;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    if (FAILED(MFStartup(MF_VERSION))) {
        why = "Media Foundation is not available";
        return out;
    }
    IMFSourceReader* r = nullptr;
    IMFMediaType* t = nullptr;
    if (FAILED(MFCreateSourceReaderFromURL(p.wstring().c_str(), nullptr, &r))) {
        why = "Windows could not open it";
    } else if (SUCCEEDED(MFCreateMediaType(&t))) {
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
        t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        r->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        r->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
        IMFMediaType* got = nullptr;
        UINT32 rate = 0, ch = 0, bits = 0;
        if (FAILED(r->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                          nullptr, t)) ||
            FAILED(r->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                          &got))) {
            why = "Windows cannot decode it to 16-bit PCM";
        } else {
            got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
            got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
            got->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
            got->Release();
            if (rate != 44100 || ch != 2 || bits != 16) {
                why = "it is not 44.1 kHz stereo (a CD rip is)";
            } else {
                for (;;) {
                    DWORD flags = 0;
                    IMFSample* s = nullptr;
                    if (FAILED(r->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                             0, nullptr, &flags, nullptr, &s))) {
                        why = "decoding failed part way";
                        out.clear();
                        break;
                    }
                    if (s) {
                        IMFMediaBuffer* b = nullptr;
                        if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) {
                            BYTE* d = nullptr;
                            DWORD n = 0;
                            if (SUCCEEDED(b->Lock(&d, nullptr, &n))) {
                                const auto* p16 = reinterpret_cast<const std::int16_t*>(d);
                                out.insert(out.end(), p16, p16 + n / 2);
                                b->Unlock();
                            }
                            b->Release();
                        }
                        s->Release();
                    }
                    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
                }
            }
        }
    }
    if (t) t->Release();
    if (r) r->Release();
    MFShutdown();
    return out;
}
#else
std::vector<std::int16_t> decode(const fs::path&, std::string& why) {
    why = "music packs are Windows-only for now";
    return {};
}
#endif

// ---- music-map.ini: streamed songs -----------------------------------------------------------
// The player's mapping, read once at start: "[discN /SCENE/0N/STREAM/BGM0N.AFS E]" sections with
// track (FLAC below the music folder), start/loop/end_sample, mode (loop|fade|once), volume,
// jumpN = FROM > TO, TIMES, or keep = 1. Played as the mapper plays it (same rules, same 50 ms
// crossfades, same 3 s fade), at kMapGain x volume.
//
// The archives are found by content: a disc read whose sector is an AFS table with exactly the
// entry count and sizes of BGM01/02/03.AFS (below) is that disc's music archive, wherever it lies.
// While the game streams a mapped entry its ADPCM data is served as silence (header kept, as for
// the opening), and the mapped CD section plays instead:
//  - starts when the game reads the entry's first sector (a re-read of the playing entry, e.g. the
//    game's own loop, continues it);
//  - loop mode: fades out over 1 s once the game has not read the entry for 8 s (it stopped);
//  - once/fade: plays to its end once the game has read the whole entry; stopped part way (8 s
//    without reads before the end of the entry): fades out;
//  - the game starting any other entry of the archive fades it out (1 s); a mapped one starts.
// Disc 1's entries 0 and 1 stay with the opening code above.
struct ArchiveId {
    int disc;
    const char* name;
    std::uint32_t count;
    std::uint32_t sizes[7];
};
// Entry counts and sizes of the PAL discs' (v1.001) music archives.
constexpr ArchiveId kArchives[] = {
    {1, "/SCENE/01/STREAM/BGM01.AFS", 7, {909312, 2746368, 745472, 36864, 45056, 36864, 96}},
    {2, "/SCENE/02/STREAM/BGM02.AFS", 5, {745472, 36864, 45056, 36864, 64}},
    {3, "/SCENE/03/STREAM/BGM03.AFS", 7, {1726464, 745472, 36864, 45056, 36864, 1376256, 96}},
};
constexpr double kMapGain = 0.6;      // as the opening's track: about the game's own music level
constexpr std::uint64_t kXfade = 2205;  // 50 ms, as the mapper
constexpr double kModeFadeSeconds = 3.0;

struct MapJump { std::int64_t from, to; int times; };

// Sequenced songs (2026-12-22): the player's mapped .SND songs play their soundtrack track
// instead of the game's notes, at the game's own song volume. Settings (shenmue1.cpp):
// ost_songs = on | off, ost_follow_fades = on | off.
std::atomic<bool> g_seq_on{true}, g_seq_follow{true};
// The custom songs' level, 0..1, on top of each song's own volume and the game's fades: fixed by the port at 85 percent for the
// opening's track and at 80 for every other song. The game's own sound is not touched.
std::atomic<double> g_ost_volume{0.80}, g_ost_opening{0.85};
// The sound driver's work memory (the driver of September 1999, version 1.74a, found 2026-12-22 from sound-RAM
// snapshots through a fade on the player's play route): bank slots of 0x40 bytes from +0xDB00 (u32 bank
// base in sound RAM, u8 bank music volume 0..127 at +6); song players with u8 0x80 at +0, the song
// id at +0x0A, u8 8 at +0x0B, a u32 pointer into the bank's data at +0x0C and the song volume
// 0..127 at +0x1E (seen at +0xE450). A fade steps the volume 127 -> 0 in even steps; the chip's
// level of the loud notes follows at about 0.1875 dB a step (TL +0.5 a step, measured).
constexpr std::uint32_t kBankSlots = 0xDB00, kBankSlotSize = 0x40, kBankSlotCount = 8;
constexpr std::uint32_t kPlayersLo = 0xC000, kPlayersHi = 0x10000;
constexpr double kDbPerVolumeStep = 0.1875;
double game_volume_gain(int v) {
    if (v <= 0) return 0.0;
    if (v >= 127) return 1.0;
    return std::pow(10.0, -kDbPerVolumeStep * (127 - v) / 20.0);
}
struct MapEntry {
    std::string track;
    std::int64_t start = 0, loop = 0, end = 0;
    int mode = 0;  // 0 loop, 1 fade, 2 once
    double volume = 1.0;
    bool keep = false;
    std::vector<MapJump> jumps;
};

class StreamMap {
public:
    // file: music-map.ini; music_dir: the --music folder; usable: tracks that passed the length
    // check, by lower-case path below music_dir ("pocx-1116/track 01.flac") -> full path.
    void init(const fs::path& file, const fs::path& music_dir, std::map<std::string, fs::path> usable) {
        std::ifstream f(file);
        if (!f) {
            std::fprintf(stderr, "music: no music map (%s): only the opening is replaced\n", file.string().c_str());
            return;
        }
        usable_ = std::move(usable);
        std::string line, sec;
        int skipped_seq = 0;
        MapEntry* cur = nullptr;
        auto trim = [](std::string x) {
            const auto sc = x.find(';');
            if (sc != std::string::npos) x.erase(sc);
            while (!x.empty() && std::isspace(static_cast<unsigned char>(x.front()))) x.erase(x.begin());
            while (!x.empty() && std::isspace(static_cast<unsigned char>(x.back()))) x.pop_back();
            return x;
        };
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == ';') continue;
            if (line[0] == '[') {
                cur = nullptr;
                sec = line.substr(1, line.find(']') - 1);
                int disc = 0, entry = -1;
                char path[200] = {};
                if (std::sscanf(sec.c_str(), "disc%d %199s %d", &disc, path, &entry) == 3 &&
                    lower(path).find("/stream/") != std::string::npos) {
                    for (const ArchiveId& a : kArchives)
                        if (a.disc == disc && lower(a.name) == lower(path) && entry >= 0 &&
                            entry < static_cast<int>(a.count))
                            cur = &map_[{disc, entry}];
                    if (!cur) std::fprintf(stderr, "music: map: unknown stream [%s], skipped\n", sec.c_str());
                } else {
                    unsigned id = 0;
                    char p2[200] = {};
                    int d2 = 0;
                    const std::string lp = lower(sec);
                    if (std::sscanf(sec.c_str(), "disc%d %199s %x", &d2, p2, &id) == 3 && id < 256 &&
                        lp.find(".snd") != std::string::npos)
                        cur = &seq_map_[{d2, lower(p2), static_cast<int>(id)}];
                    else
                        ++skipped_seq;
                }
                continue;
            }
            if (!cur) continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
            if (k == "track") cur->track = v;
            else if (k == "start_sample") cur->start = std::atoll(v.c_str());
            else if (k == "loop_sample") cur->loop = std::atoll(v.c_str());
            else if (k == "end_sample") cur->end = std::atoll(v.c_str());
            else if (k == "start") cur->start = std::llround(std::atof(v.c_str()) * kRate);
            else if (k == "loop") cur->loop = std::llround(std::atof(v.c_str()) * kRate);
            else if (k == "end") cur->end = std::llround(std::atof(v.c_str()) * kRate);
            else if (k == "mode") cur->mode = v == "fade" ? 1 : v == "once" ? 2 : 0;
            else if (k == "volume") cur->volume = std::atof(v.c_str());
            else if (k == "keep") cur->keep = v == "1";
            else if (k.rfind("jump", 0) == 0) {
                long long a = 0, b = 0;
                int t = 0;
                if (std::sscanf(v.c_str(), "%lld > %lld , %d", &a, &b, &t) >= 2) cur->jumps.push_back({a, b, t});
            }
        }
        int used = 0, kept = 0;
        for (auto it = map_.begin(); it != map_.end();) {
            MapEntry& m = it->second;
            const bool opening = it->first.first == 1 && it->first.second <= 1;
            if (opening) {
                std::fprintf(stderr, "music: map: disc 1 stream %d is the opening, which keeps its built-in track\n",
                             it->first.second);
                it = map_.erase(it);
                continue;
            }
            if (m.keep) { ++kept; it = map_.erase(it); continue; }
            const auto u = usable_.find(lower(fs::path(m.track).generic_string()));
            if (u == usable_.end()) {
                std::fprintf(stderr, "music: map: disc %d stream %d: %s not found or failed the length check; "
                                     "the game's own music plays\n", it->first.first, it->first.second, m.track.c_str());
                it = map_.erase(it);
                continue;
            }
            if (m.end <= m.start) m.end = std::numeric_limits<std::int64_t>::max();
            ++used;
            ++it;
        }
        int seq_used = 0;
        for (auto it = seq_map_.begin(); it != seq_map_.end();) {
            MapEntry& m = it->second;
            if (m.keep) { ++kept; it = seq_map_.erase(it); continue; }
            const auto u = usable_.find(lower(fs::path(m.track).generic_string()));
            if (u == usable_.end()) {
                std::fprintf(stderr, "music: map: disc %d %s song %02x: %s not found or failed the length check; "
                                     "the game's own music plays\n", std::get<0>(it->first), std::get<1>(it->first).c_str(),
                             std::get<2>(it->first), m.track.c_str());
                it = seq_map_.erase(it);
                continue;
            }
            if (m.end <= m.start) m.end = std::numeric_limits<std::int64_t>::max();
            ++seq_used;
            ++it;
        }
        std::fprintf(stderr, "music: map: %d streamed songs replaced, %d sequenced songs replaced, %d kept as the game's%s\n",
                     used, seq_used, kept, skipped_seq ? " (some sections not understood)" : "");
        (void)music_dir;
        enabled_ = used > 0 || seq_used > 0;
    }

    bool enabled() const { return enabled_; }

    // The disc's .SND files (ISO9660 listing) that the map names: their first sector, read when
    // the game loads them, identifies them in sound RAM.
    // Again after a disc change: the banks of the disc that is gone are forgotten, a song still playing ends by itself.
    void set_disc(const std::string& path) {
        seq_files_.clear();
        disc_num_ = 0;
        if (seq_map_.empty() || path.empty()) return;
        std::string err;
        auto disc = dream::gdrom::open_disc(path, err);
        std::vector<dream::gdrom::IsoEntry> list;
        if (!disc || !dream::gdrom::list_iso9660(*disc, list)) {
            std::fprintf(stderr, "music: map: could not list the disc's files (%s): sequenced songs keep the game's music\n",
                         err.c_str());
            return;
        }
        // Its number stands in the disc's header ("GD-ROM2/4"); every disc holds the scene folders of all three, so they do not tell.
        std::uint8_t ip[2048];
        if (disc->read_user(45000, ip) && std::memcmp(ip + 0x25, "GD-ROM", 6) == 0 && ip[0x2B] >= '1' && ip[0x2B] <= '4') disc_num_ = ip[0x2B] - '0';
        for (const auto& e : list) {
            const std::string lp = lower(e.path);
            if (disc_num_ == 0 && lp.rfind("scene/0", 0) == 0 && lp.size() > 8 && lp[7] >= '1' && lp[7] <= '4')
                disc_num_ = lp[7] - '0';
        }
        int n = 0;
        for (const auto& e : list) {
            if (e.dir) continue;
            const std::string lp = "/" + lower(e.path);
            for (const auto& [k, m] : seq_map_)
                if (std::get<0>(k) == disc_num_ && std::get<1>(k) == lp) {
                    SeqFile& f = seq_files_[e.lba];
                    f.path = lp;
                    f.size = e.size;
                    ++n;
                    break;
                }
        }
        std::fprintf(stderr, "music: map: disc %d: %d mapped sequenced song banks found on the disc\n", disc_num_, n);
    }

    // Each vblank: is a mapped song playing (its bank loaded, its song player running)? Start,
    // follow the game's volume, stop.
    void seq_vblank(dream::System& sys) {
        if (seq_files_.empty() && seq_.state == Voice::Idle && !muted_) return;
        auto rd8 = [&](std::uint32_t o) { return sys.memory.read8(0xa0800000u + o); };
        auto rd32 = [&](std::uint32_t o) { return sys.memory.read32(0xa0800000u + o); };
        const MapEntry* hit = nullptr;
        std::tuple<int, std::string, int> key;
        std::uint32_t base = 0, size = 0, slot_hit = 0;
        int vol = 0;
        for (std::uint32_t i = 0; i < kBankSlotCount && !hit && g_seq_on; ++i) {
            const std::uint32_t slot = kBankSlots + kBankSlotSize * i, b = rd32(slot);
            if (b < 0x10000 || b >= 0x200000 || rd32(b) != 0x4B505444u) continue;  // "DTPK"
            const SeqFile* f = nullptr;
            for (const auto& [lba, sf] : seq_files_) {
                if (sf.head.size() != 256) continue;
                bool same = true;
                for (std::uint32_t w = 0; w < 64 && same; ++w)
                    same = rd32(b + 4 * w) == u32(sf.head.data(), static_cast<int>(4 * w));
                if (same) { f = &sf; break; }
            }
            if (!f) continue;
            const std::uint32_t sz = rd32(b + 8);
            const int bank_vol = std::min<int>(rd8(slot + 6), 127);
            for (std::uint32_t a = kPlayersLo; a < kPlayersHi && !hit; a += 4) {
                if (rd8(a) != 0x80 || rd8(a + 0x0B) != 8) continue;
                const std::uint32_t ptr = rd32(a + 0x0C);
                const int song_vol = rd8(a + 0x1E);
                if (ptr <= b || ptr >= b + sz || song_vol > 0x7F) continue;
                const auto k = std::make_tuple(disc_num_, f->path, static_cast<int>(rd8(a + 0x0A)));
                const auto it = seq_map_.find(k);
                if (it == seq_map_.end()) continue;
                hit = &it->second;
                key = k;
                base = b;
                size = sz;
                slot_hit = slot;
                vol = std::min(bank_vol, song_vol);
            }
        }
        // DREAM_S1_SEQ_LOG=1 (testing): the bank slots and song players, when they change.
        static const bool dbg = std::getenv("DREAM_S1_SEQ_LOG") != nullptr;
        if (dbg) {
            std::string line;
            char t[160];
            for (std::uint32_t i = 0; i < kBankSlotCount; ++i) {
                const std::uint32_t slot = kBankSlots + kBankSlotSize * i, b = rd32(slot);
                if (b < 0x10000 || b >= 0x200000 || rd32(b) != 0x4B505444u) continue;
                std::snprintf(t, sizeof t, " slot%u %05x+%x v%d", i, b, rd32(b + 8), rd8(slot + 6));
                line += t;
            }
            for (std::uint32_t a = kPlayersLo; a < kPlayersHi; a += 4)
                if (rd8(a) == 0x80 && rd8(a + 0x0B) == 8) {
                    std::snprintf(t, sizeof t, " player%05x id%02x ptr%05x v%d f%02x", a, rd8(a + 0x0A), rd32(a + 0x0C),
                                  rd8(a + 0x1E), rd8(a + 1));
                    line += t;
                }
            static std::string last;
            if (line != last) std::fprintf(stderr, "music: seq-log t %.2f:%s\n", static_cast<double>(clock_) / kRate, line.c_str());
            last = line;
        }
        if (hit && seq_.state == Voice::Playing && seq_key_ != key) {
            fade(seq_, "another mapped song started", kRate / 4);
            return;
        }
        if (hit && seq_.state == Voice::Idle) {
            seq_ = Voice{};
            seq_.state = Voice::Playing;
            seq_.disc = disc_num_;
            seq_.entry = std::get<2>(key);
            seq_.m = hit;
            seq_.pos = hit->start;
            seq_.fired.assign(hit->jumps.size() + 1, 0);
            seq_.gain_now = seq_.gain_target = g_seq_follow ? game_volume_gain(vol) : 1.0;
            seq_key_ = key;
            seq_base_ = base;
            seq_size_ = size;
            seq_slot_ = slot_hit;
            seq_missing_ = 0;
            seq_vol_logged_ = vol;
            dream::aica::set_muted_sample_range(base, base + size);
            muted_ = true;
            std::fprintf(stderr, "music: map: %s song %02x started: playing %s from sample %lld (game volume %d)\n",
                         std::get<1>(key).c_str(), std::get<2>(key), hit->track.c_str(),
                         static_cast<long long>(hit->start), vol);
        } else if (hit && seq_.state == Voice::Playing) {
            seq_missing_ = 0;
            seq_.gain_target = g_seq_follow ? game_volume_gain(vol) : 1.0;
            if (vol != seq_vol_logged_ && (vol == 0 || vol == 127 || std::abs(vol - seq_vol_logged_) >= 16)) {
                std::fprintf(stderr, "music: map: %s song %02x: game volume %d\n", std::get<1>(key).c_str(),
                             std::get<2>(key), vol);
                seq_vol_logged_ = vol;
            }
        } else if (!hit && seq_.state == Voice::Playing) {
            // A fade drops the song player at once; the bank's music volume then steps down to 0.
            const bool resident = g_seq_on && rd32(seq_slot_) == seq_base_ && rd32(seq_base_) == 0x4B505444u;
            const int bv = resident ? std::min<int>(rd8(seq_slot_ + 6), 127) : 0;
            if (resident && bv > 0 && bv < 127) {
                seq_missing_ = 0;
                seq_.gain_target = g_seq_follow ? game_volume_gain(bv) : 1.0;
                if (std::abs(bv - seq_vol_logged_) >= 16) {
                    std::fprintf(stderr, "music: map: %s song %02x: the game fades it, volume %d\n",
                                 std::get<1>(seq_key_).c_str(), std::get<2>(seq_key_), bv);
                    seq_vol_logged_ = bv;
                }
            } else if (!resident || bv == 0) {
                // After the game's own fade reaches 0 its music still rings for about a second (note
                // releases, reverb): the track's last step down takes 1 s (measured on the title fade).
                fade(seq_, !g_seq_on ? "ost_songs = off" : resident ? "the game faded the song out" : "its bank was unloaded",
                     resident && g_seq_on ? kRate : kRate / 4);
            } else if (++seq_missing_ >= 6) {
                fade(seq_, "the game stopped the song", kRate / 4);
            }
        }
        if (seq_.state == Voice::Idle && muted_) {
            dream::aica::set_muted_sample_range(0, 0);
            muted_ = false;
        }
    }

    void stop() {
        if (worker_.joinable()) worker_.join();
    }

    void on_disc_sector(std::uint32_t lba, std::uint8_t* user) {
        if (!enabled_) return;
        if (!seq_files_.empty()) {
            const auto sf = seq_files_.find(lba);
            if (sf != seq_files_.end() && std::memcmp(user, "DTPK", 4) == 0) {
                const bool first = sf->second.head.empty();
                sf->second.head.assign(user, user + 256);
                if (first) std::fprintf(stderr, "music: map: the game loads %s\n", sf->second.path.c_str());
                for (const auto& [k, m] : seq_map_)
                    if (std::get<1>(k) == sf->second.path) {
                        const std::string t = lower(fs::path(m.track).generic_string());
                        if (std::find(seq_want_.begin(), seq_want_.end(), t) == seq_want_.end()) {
                            seq_want_.push_back(t);
                            prefetch(arc_disc_);
                        }
                    }
            }
        }
        if (std::memcmp(user, "AFS", 4) == 0) {
            const ArchiveId* found = nullptr;
            for (const ArchiveId& a : kArchives) {
                if (u32(user, 4) != a.count) continue;
                bool ok = true;
                for (std::uint32_t i = 0; i < a.count && ok; ++i)
                    ok = u32(user, 12 + 8 * i) == a.sizes[i] && u32(user, 8 + 8 * i) % 2048 == 0;
                if (ok) found = &a;
            }
            if (found) {
                if (arc_lba_ != lba || arc_disc_ != found->disc) {
                    arc_lba_ = lba;
                    arc_disc_ = found->disc;
                    arc_ = found;
                    for (std::uint32_t i = 0; i < found->count; ++i) {
                        ent_lba_[i] = lba + u32(user, 8 + 8 * i) / 2048;
                        ent_sectors_[i] = (found->sizes[i] + 2047) / 2048;
                    }
                    std::fprintf(stderr, "music: map: disc %d's music archive found\n", found->disc);
                    prefetch(found->disc);
                }
            } else if (lba == arc_lba_) {
                arc_ = nullptr;  // something else at that sector now: another disc
                arc_lba_ = 0;
            }
            return;
        }
        if (!arc_ || lba < arc_lba_) return;
        int e = -1;
        for (std::uint32_t i = 0; i < arc_->count; ++i)
            if (lba >= ent_lba_[i] && lba < ent_lba_[i] + ent_sectors_[i]) e = static_cast<int>(i);
        if (e < 0) return;
        const bool first = lba == ent_lba_[e];
        const auto it = map_.find({arc_disc_, e});
        if (it == map_.end()) {
            // The game's own music (unmapped, kept, or the opening): ours stops.
            if (first) for (Voice& v : voices_) fade(v, "the game started its own music");
            return;
        }
        if (first) std::memset(user + kHeaderBytes, 0x80, 2048 - kHeaderBytes);
        else std::memset(user, 0x80, 2048);
        Voice* playing = nullptr;
        for (Voice& v : voices_)
            if (v.state == Voice::Playing && v.disc == arc_disc_ && v.entry == e) playing = &v;
        if (first && !playing) {
            for (Voice& v : voices_) fade(v, "another streamed song started");
            start(arc_disc_, e, it->second);
        }
        for (Voice& v : voices_)
            if (v.state == Voice::Playing && v.disc == arc_disc_ && v.entry == e) {
                v.last_read = clock_;
                if (lba == ent_lba_[e] + ent_sectors_[e] - 1) v.read_all = true;
            }
    }

    void mix(std::int32_t& l, std::int32_t& r) {
        ++clock_;
        for (Voice& v : voices_) {
            if (v.state == Voice::Idle) continue;
            if (v.state == Voice::Playing) {
                const std::uint64_t quiet = clock_ - v.last_read;
                if (quiet > 8 * kRate && (v.m->mode == 0 || !v.read_all))
                    fade(v, v.m->mode == 0 ? "the game stopped the song" : "the song stopped part way");
            }
            float out[2];
            if (!render(v, out)) continue;
            l += static_cast<std::int32_t>(out[0]);
            r += static_cast<std::int32_t>(out[1]);
        }
        if (seq_.state != Voice::Idle) {
            float out[2];
            if (render(seq_, out)) {
                l += static_cast<std::int32_t>(out[0]);
                r += static_cast<std::int32_t>(out[1]);
            }
        }
    }

    // Save states (dream/runtime/state_io.h): which songs play and where in them. The tracks are read from the player's folder again;
    // loading waits for them, so that a song goes on at its place at once. A state made with the soundtrack loads without it, too.
    void state_io(dream::StateIo& s) {
        std::int32_t arc = arc_ ? static_cast<std::int32_t>(arc_ - kArchives) : -1, arc_disc = arc_disc_;
        std::uint32_t arc_lba = arc_lba_;
        std::uint64_t clock = clock_;
        std::uint32_t lba[8], sectors[8];
        std::copy(std::begin(ent_lba_), std::end(ent_lba_), lba);
        std::copy(std::begin(ent_sectors_), std::end(ent_sectors_), sectors);
        s(arc, arc_disc, arc_lba, clock, lba, sectors);
        std::uint32_t heads = 0;  // the banks the game has read so far: they are known by their first bytes
        for (const auto& [at, f] : seq_files_) heads += f.head.size() == 256;
        s(heads);
        if (!s.loading()) {
            for (auto& [at, f] : seq_files_)
                if (f.head.size() == 256) {
                    std::uint32_t a = at;
                    s(a);
                    s.raw(f.head.data(), 256);
                }
        } else {
            for (auto& [at, f] : seq_files_) f.head.clear();
            for (std::uint32_t i = 0; i < heads && s.ok(); ++i) {
                std::uint32_t a = 0;
                std::vector<std::uint8_t> head(256);
                s(a);
                s.raw(head.data(), 256);
                if (const auto f = seq_files_.find(a); f != seq_files_.end()) f->second.head = head;
            }
        }
        std::uint32_t wanted = static_cast<std::uint32_t>(seq_want_.size());
        s(wanted);
        std::vector<std::string> want = seq_want_;
        want.resize(s.ok() ? std::min<std::uint32_t>(wanted, 1000) : 0);
        for (std::string& t : want) s.text(t);
        std::int32_t key_disc = std::get<0>(seq_key_), key_song = std::get<2>(seq_key_);
        std::string key_file = std::get<1>(seq_key_);
        std::uint32_t base = seq_base_, size = seq_size_, slot = seq_slot_;
        std::int32_t missing = seq_missing_, logged = seq_vol_logged_;
        std::uint8_t muted = muted_;
        s(key_disc, key_song, base, size, slot, missing, logged, muted);
        s.text(key_file);
        Voice v[3] = {voices_[0], voices_[1], seq_};
        for (Voice& x : v) voice_io(s, x);
        if (!s.loading() || !s.ok()) return;
        arc_ = arc >= 0 && arc < static_cast<std::int32_t>(std::size(kArchives)) && enabled_ ? &kArchives[arc] : nullptr;
        arc_disc_ = arc_disc, arc_lba_ = arc_lba, clock_ = clock;
        std::copy(std::begin(lba), std::end(lba), ent_lba_);
        std::copy(std::begin(sectors), std::end(sectors), ent_sectors_);
        seq_want_.clear();
        for (const std::string& t : want)
            if (usable_.count(t)) seq_want_.push_back(t);
        seq_key_ = {key_disc, key_file, key_song};
        seq_base_ = base, seq_size_ = size, seq_slot_ = slot, seq_missing_ = missing, seq_vol_logged_ = logged;
        for (int i = 0; i < 2; ++i) {
            const auto m = map_.find({v[i].disc, v[i].entry});
            voices_[i] = m == map_.end() ? Voice{} : v[i];
            if (m != map_.end()) voices_[i].m = &m->second;
        }
        const auto m = seq_map_.find(seq_key_);
        seq_ = m == seq_map_.end() ? Voice{} : v[2];
        if (m != seq_map_.end()) seq_.m = &m->second;
        muted_ = muted && seq_.state != Voice::Idle;
        dream::aica::set_muted_sample_range(muted_ ? base : 0, muted_ ? base + size : 0);
        if (enabled_ && (arc_ || !seq_want_.empty())) {
            prefetch(arc_disc_);
            if (worker_.joinable()) worker_.join();
        }
    }

    // Test: play the mapped song for disc d entry e as if the game streamed it (reads at the
    // ADPCM data rate, looping as the game does), write `secs` of the result as a WAV. No game.
    bool self_test(int d, int e, double secs, const char* wav) {
        const ArchiveId* a = nullptr;
        for (const ArchiveId& x : kArchives) if (x.disc == d) a = &x;
        if (!a) return false;
        std::uint8_t sec[2048] = {};
        std::memcpy(sec, "AFS", 4);
        put32(sec, 4, a->count);
        std::uint32_t off = 524288;
        for (std::uint32_t i = 0; i < a->count; ++i) {
            put32(sec, 8 + 8 * i, off);
            put32(sec, 12 + 8 * i, a->sizes[i]);
            off += (a->sizes[i] + 2047) / 2048 * 2048;
        }
        const std::uint32_t base = 100000;
        on_disc_sector(base, sec);
        if (worker_.joinable()) worker_.join();
        const std::uint32_t first = ent_lba_[e], n = ent_sectors_[e];
        // SPSD: 4-bit mono at 22 050 Hz = 11 025 bytes a second.
        const double per_sector = 2048.0 / 11025.0 * kRate;
        std::vector<std::int16_t> outv;
        double next_read = 0;
        std::uint32_t k = 0;
        const auto total = static_cast<std::uint64_t>(secs * kRate);
        for (std::uint64_t i = 0; i < total; ++i) {
            while (static_cast<double>(i) >= next_read) {
                std::uint8_t data[2048] = {};
                on_disc_sector(first + k, data);
                k = (k + 1) % n;
                next_read += per_sector;
            }
            std::int32_t l = 0, r = 0;
            mix(l, r);
            outv.push_back(static_cast<std::int16_t>(std::clamp(l, -32768, 32767)));
            outv.push_back(static_cast<std::int16_t>(std::clamp(r, -32768, 32767)));
        }
        std::ofstream w(wav, std::ios::binary);
        auto le = [&](std::uint32_t x, int b) { for (int i = 0; i < b; ++i) w.put(static_cast<char>(x >> (8 * i))); };
        const std::uint32_t bytes = static_cast<std::uint32_t>(outv.size() * 2);
        w.write("RIFF", 4); le(36 + bytes, 4); w.write("WAVEfmt ", 8); le(16, 4); le(1, 2); le(2, 2);
        le(kRate, 4); le(kRate * 4, 4); le(4, 2); le(16, 2); w.write("data", 4); le(bytes, 4);
        w.write(reinterpret_cast<const char*>(outv.data()), bytes);
        return true;
    }

private:
    struct Voice {
        enum State { Idle, Playing, Fading } state = Idle;
        int disc = 0, entry = -1;
        const MapEntry* m = nullptr;
        std::shared_ptr<const std::vector<std::int16_t>> pcm;
        std::int64_t pos = 0;
        std::vector<int> fired;
        std::uint64_t last_read = 0, fade_left = 0, fade_len = kRate;
        bool read_all = false, waiting_logged = false;
        double gain_now = 1.0, gain_target = 1.0;  // sequenced songs: the game's song volume
    };
    // The numbers of a voice, not its song: that is found again by disc and entry, or by the sequenced song's key.
    static void voice_io(dream::StateIo& s, Voice& v) {
        std::int32_t state = v.state, disc = v.disc, entry = v.entry;
        std::uint8_t read_all = v.read_all, waiting = v.waiting_logged;
        s(state, disc, entry, read_all, waiting, v.pos, v.last_read, v.fade_left, v.fade_len, v.gain_now, v.gain_target);
        s.list(v.fired);
        if (!s.loading()) return;
        v.state = state == Voice::Playing ? Voice::Playing : state == Voice::Fading ? Voice::Fading : Voice::Idle;
        v.disc = disc, v.entry = entry, v.read_all = read_all != 0, v.waiting_logged = waiting != 0;
        v.m = nullptr;
        v.pcm.reset();
    }
    struct SeqFile {
        std::string path;  // "/scene/01/sound/bgm015.snd"
        std::uint32_t size = 0;
        std::vector<std::uint8_t> head;  // first 256 bytes, once the game has read the file
    };

    static std::uint32_t u32(const std::uint8_t* p, int o) {
        return p[o] | p[o + 1] << 8 | p[o + 2] << 16 | static_cast<std::uint32_t>(p[o + 3]) << 24;
    }
    static void put32(std::uint8_t* p, int o, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) p[o + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }

    // Decode this disc's mapped tracks in the background; other discs' tracks are let go.
    void prefetch(int disc) {
        std::vector<std::string> want;
        for (auto& [k, m] : map_)
            if (k.first == disc) want.push_back(lower(fs::path(m.track).generic_string()));
        for (const std::string& t : seq_want_)
            if (std::find(want.begin(), want.end(), t) == want.end()) want.push_back(t);
        if (worker_.joinable()) worker_.join();
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto it = pcm_.begin(); it != pcm_.end();)
                it = std::find(want.begin(), want.end(), it->first) == want.end() ? pcm_.erase(it) : std::next(it);
        }
        worker_ = std::thread([this, want] {
            name_this_thread();
            for (const std::string& t : want) {
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (pcm_.count(t)) continue;
                }
                std::string why;
                auto v = std::make_shared<std::vector<std::int16_t>>(decode(usable_[t], why));
                if (v->empty()) std::fprintf(stderr, "music: map: could not read %s (%s)\n", t.c_str(), why.c_str());
                std::lock_guard<std::mutex> lk(mu_);
                pcm_[t] = v;
            }
        });
    }

    void start(int disc, int e, const MapEntry& m) {
        Voice* v = &voices_[0];
        for (Voice& x : voices_) if (x.state == Voice::Idle) { v = &x; break; }
        *v = Voice{};
        v->state = Voice::Playing;
        v->disc = disc;
        v->entry = e;
        v->m = &m;
        v->pos = m.start;
        v->fired.assign(m.jumps.size() + 1, 0);
        v->last_read = clock_;
        std::fprintf(stderr, "music: map: disc %d stream %d started: playing %s from sample %lld (%s)\n", disc, e,
                     m.track.c_str(), static_cast<long long>(m.start),
                     m.mode == 0 ? "loop" : m.mode == 1 ? "once, fade" : "once");
    }
    void fade(Voice& v, const char* why, std::uint64_t len = kRate) {
        if (v.state != Voice::Playing) return;
        v.state = Voice::Fading;
        v.fade_left = v.fade_len = len;
        std::fprintf(stderr, "music: map: disc %d stream %d fading out: %s\n", v.disc, v.entry, why);
    }

    float at(const std::vector<std::int16_t>& p, std::int64_t i, int c) const {
        return i >= 0 && static_cast<std::size_t>(i) * 2 + 1 < p.size() ? static_cast<float>(p[i * 2 + c]) : 0.0f;
    }

    // One output frame of a voice, the mapper's playback rules (s1mapper audio_cb).
    bool render(Voice& v, float out[2]) {
        if (!v.pcm) {
            std::lock_guard<std::mutex> lk(mu_);
            const auto it = pcm_.find(lower(fs::path(v.m->track).generic_string()));
            if (it != pcm_.end()) v.pcm = it->second;
        }
        if (!v.pcm) {
            if (!v.waiting_logged) std::fprintf(stderr, "music: map: still decoding; the song starts late\n");
            v.waiting_logged = true;
            return false;
        }
        const auto& p = *v.pcm;
        const MapEntry& m = *v.m;
        const std::int64_t len = static_cast<std::int64_t>(p.size() / 2);
        const std::int64_t end = std::min(m.end, len);
        std::vector<MapJump> js = m.jumps;
        if (m.mode == 0 && end > m.loop) js.push_back({end, m.loop, 0});
        auto allowed = [&](std::size_t k) { return js[k].times == 0 || v.fired[k] < js[k].times; };
        for (std::size_t k = 0; k < js.size(); ++k)
            if (allowed(k) && v.pos == js[k].from) {
                v.pos = js[k].to;
                ++v.fired[k];
                break;
            }
        if ((m.mode != 0 && v.pos >= end) || v.pos >= len) {
            std::fprintf(stderr, "music: map: disc %d stream %d: the song ended\n", v.disc, v.entry);
            v = Voice{};
            return false;
        }
        float l = at(p, v.pos, 0), r = at(p, v.pos, 1);
        for (std::size_t k = 0; k < js.size(); ++k) {
            const std::int64_t f = js[k].from;
            if (allowed(k) && v.pos >= f - static_cast<std::int64_t>(kXfade) && v.pos < f) {
                const std::int64_t q = v.pos - (f - static_cast<std::int64_t>(kXfade));
                const float t = static_cast<float>(q) / kXfade;
                const std::int64_t src = js[k].to - static_cast<std::int64_t>(kXfade) + q;
                l = l * (1 - t) + at(p, src, 0) * t;
                r = r * (1 - t) + at(p, src, 1) * t;
                break;
            }
        }
        double g = kMapGain * m.volume * g_ost_volume.load(std::memory_order_relaxed);
        const double fade_len = kModeFadeSeconds * kRate;
        if (m.mode == 1 && v.pos > end - fade_len) g *= std::max(0.0, static_cast<double>(end - v.pos) / fade_len);
        if (v.state == Voice::Fading) {
            if (v.fade_left == 0) { v = Voice{}; return false; }
            g *= static_cast<double>(v.fade_left) / static_cast<double>(v.fade_len);
            --v.fade_left;
        }
        v.gain_now += (v.gain_target - v.gain_now) * (1.0 / 441.0);  // 10 ms smoothing
        g *= v.gain_now;
        out[0] = static_cast<float>(l * g);
        out[1] = static_cast<float>(r * g);
        ++v.pos;
        return true;
    }

    bool enabled_ = false;
    std::map<std::pair<int, int>, MapEntry> map_;
    std::map<std::string, fs::path> usable_;
    std::mutex mu_;
    std::map<std::string, std::shared_ptr<const std::vector<std::int16_t>>> pcm_;
    std::thread worker_;
    // Guest thread only.
    const ArchiveId* arc_ = nullptr;
    std::uint32_t arc_lba_ = 0;
    int arc_disc_ = 0;
    std::uint32_t ent_lba_[8] = {}, ent_sectors_[8] = {};
    Voice voices_[2];
    std::uint64_t clock_ = 0;
    // Sequenced songs.
    std::map<std::tuple<int, std::string, int>, MapEntry> seq_map_;
    std::map<std::uint32_t, SeqFile> seq_files_;  // by first LBA
    std::vector<std::string> seq_want_;            // tracks to keep decoded
    int disc_num_ = 0;
    Voice seq_;
    std::tuple<int, std::string, int> seq_key_;
    std::uint32_t seq_base_ = 0, seq_size_ = 0, seq_slot_ = 0;
    int seq_missing_ = 0, seq_vol_logged_ = -1;
    bool muted_ = false;
};

class MusicPack final : public dream::host::Extension {
public:
    const char* name() const override { return "music-pack"; }

    // The disc image path, for the list of its .SND files (the engine takes --disc itself).
    void adjust_args(std::vector<std::string>& args) override {
        for (std::size_t i = 0; i + 1 < args.size(); ++i)
            if (args[i] == "--disc") disc_path_ = args[i + 1];
    }

    int parse_arg(int i, int argc, char** argv) override {
        if (std::strcmp(argv[i], "--music") == 0 && i + 1 < argc) {
            dir_ = argv[i + 1];
            return 2;
        }
        if (std::strcmp(argv[i], "--disc") == 0 && i + 1 < argc) disc_path_ = argv[i + 1];  // not consumed
        return 0;
    }
    void usage(std::FILE* out) override {
        std::fprintf(out,
                     "  --music DIR            the player's own rip of the Shenmue Orchestra Version "
                     "CD\n"
                     "                         (FLAC); its track 6 replaces the opening's music\n");
    }

    void on_start(dream::System&) override {
        if (dir_.empty())
            if (const char* e = std::getenv("DREAM_MUSIC_DIR")) dir_ = e;
        if (dir_.empty()) return;
        std::error_code ec;
        if (!fs::is_directory(dir_, ec)) {
            std::fprintf(stderr, "music: folder not found, the game's own music plays: %s\n",
                         dir_.c_str());
            return;
        }
        fs::path found;
        int checked_ok = 0;
        std::map<std::string, fs::path> usable;
        // the player (2026-12-22): a disc's folder is used only with exactly its listed number of tracks.
        // Key: album * 2 + disc - 1; value: every file found for it, passed or not.
        std::map<int, std::vector<std::string>> per_disc;
        std::map<int, std::string> disc_folder;
        for (auto it = fs::recursive_directory_iterator(dir_, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec) || lower(it->path().extension().string()) != ".flac")
                continue;
            std::string album;
            int track = 0;
            double seconds = -1;
            if (!flac_tags(it->path(), album, track, seconds)) continue;
            if (track <= 0) track = track_from_name(it->path());
            if (track <= 0) {
                std::fprintf(stderr,
                             "music: warning: skipped %s: no track number tag and no \"Track NN\" "
                             "in its name\n",
                             it->path().filename().string().c_str());
                continue;
            }
            // Which album and disc: ALBUM tag first, then the folder names.
            const std::string tag = lower(album);
            const std::string rel = lower(fs::relative(it->path(), dir_, ec).generic_string());
            int which = -1, disc = 1;
            for (int a = 0; a < static_cast<int>(std::size(kAlbums)) && which < 0; ++a) {
                const Album& al = kAlbums[a];
                bool ok = !tag.empty();
                for (const char* w : al.tag_all) if (w && tag.find(w) == std::string::npos) ok = false;
                bool any = !al.tag_any[0];
                for (const char* w : al.tag_any) if (w && tag.find(w) != std::string::npos) any = true;
                if ((ok && any) || rel.find(al.catalogue) != std::string::npos ||
                    (al.folder_alt && rel.find(al.folder_alt) != std::string::npos))
                    which = a;
            }
            if (which < 0) continue;  // not a known Shenmue album
            for (const std::string& t : {tag, rel}) {  // "disc 2", "disc2", "(disc 2)", "~disc 2~"
                const auto d = t.find("disc");
                if (d == std::string::npos) continue;
                std::size_t i = d + 4;
                while (i < t.size() && (t[i] == ' ' || t[i] == '_' || t[i] == '-')) ++i;
                if (i < t.size() && t[i] >= '1' && t[i] <= '2') { disc = t[i] - '0'; break; }
            }
            if (rel.find("tycy-10035") != std::string::npos) disc = 2;
            per_disc[which * 2 + disc - 1].push_back(rel);
            disc_folder.emplace(which * 2 + disc - 1, fs::path(rel).parent_path().generic_string());
            const int want = listed_seconds(which, disc, track);
            if (want < 0 || std::fabs(seconds - want) > kLengthToleranceSeconds) {
                if (want < 0)
                    std::fprintf(stderr, "music: warning: skipped %s: %s disc %d has no track %d\n",
                                 rel.c_str(), kAlbums[which].title, disc, track);
                else
                    std::fprintf(stderr,
                                 "music: warning: skipped %s: %.1f s long, %s disc %d track %d is %d s "
                                 "(a different track or an incomplete rip?)\n",
                                 rel.c_str(), seconds, kAlbums[which].title, disc, track, want);
                continue;
            }
            ++checked_ok;
            usable[rel] = it->path();
            if (which == kOrchestra && track == kTrack && found.empty()) found = it->path();
        }
        std::string problems;  // for the player (the player's wording, 2026-12-22)
        for (const auto& [key, files] : per_disc) {
            const int album = key / 2, disc = key % 2 + 1;
            int listed = 0;
            while (listed_seconds(album, disc, listed + 1) >= 0) ++listed;
            if (static_cast<int>(files.size()) == listed) continue;
            // the player (2026-12-22): too many tracks is used anyway; each track still has to pass the
            // length check above.
            if (static_cast<int>(files.size()) > listed) {
                std::fprintf(stderr,
                             "music: note: %s (%s disc %d) has %zu tracks, the album has %d; using it "
                             "anyway\n",
                             disc_folder[key].c_str(), kAlbums[album].title, disc, files.size(), listed);
                continue;
            }
            if (static_cast<int>(files.size()) < listed) {  // too many: log line only for now
                std::string name = kAlbums[album].title;
                if (kAlbums[album].discs[1]) name += " disc " + std::to_string(disc);
                const int n = static_cast<int>(files.size());
                const int diff = listed - n;
                problems += "Your " + name + " folder is missing " + std::to_string(diff) +
                            (diff == 1 ? " track" : " tracks") + ".\n";
            }
            std::fprintf(stderr,
                         "music: warning: not using %s (%s disc %d): %zu tracks found, the album "
                         "has %d; that disc keeps the game's own music\n",
                         disc_folder[key].c_str(), kAlbums[album].title, disc, files.size(), listed);
            for (const std::string& rel : files) {
                const auto u = usable.find(rel);
                if (u == usable.end()) continue;
                if (u->second == found) found.clear();
                usable.erase(u);
                --checked_ok;
            }
        }
        std::fprintf(stderr, "music: %d soundtrack tracks passed the length and track count checks\n",
                     checked_ok);
        if (!problems.empty()) {
            problems += "\nPlease re-rip the discs and reinstall to the audio folder.";
            // Test runs (DREAM_S1_NO_DIALOGS) log it instead: no window on the player's screen.
            if (std::getenv("DREAM_S1_NO_DIALOGS")) {
                std::fprintf(stderr, "music: message for the player: %s\n", problems.c_str());
            } else {
#ifdef _WIN32
                MessageBoxA(nullptr, problems.c_str(), "Shenmue - soundtrack",
                            MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
#else
                std::fprintf(stderr, "music: %s\n", problems.c_str());
#endif
            }
        }
        if (const char* data = std::getenv("DREAM_DATA_DIR")) {  // an album with every track right, for the first time: said once
            const fs::path seen_file = fs::path(data) / "soundtracks-seen.txt";
            std::string seen;
            if (std::ifstream in(seen_file); in) seen.assign(std::istreambuf_iterator<char>(in), {});
            for (int a = 0; a < static_cast<int>(std::size(kAlbums)); ++a) {
                int listed = 0, right = 0;
                for (int d = 1; d <= 2; ++d) {
                    for (int n = 1; listed_seconds(a, d, n) >= 0; ++n) ++listed;
                    if (const auto it = per_disc.find(a * 2 + d - 1); it != per_disc.end())
                        for (const std::string& rel : it->second) right += static_cast<int>(usable.count(rel));
                }
                const std::string id = a == kOrchestra ? "POCX-1116" : "TYCY-10034~5";
                if (right < listed || seen.find(id) != std::string::npos) continue;
                const std::string text = std::string(kAlbums[a].title) + " - " + id +
                                         " was detected in the audio folder!\nThe game will now utilise that soundtrack for both "
                                         "Shenmue and Shenmue II.";
                std::ofstream(seen_file, std::ios::app) << id << "\n";
                std::fprintf(stderr, "music: message for the player: %s\n", text.c_str());
#ifdef _WIN32
                if (!std::getenv("DREAM_S1_NO_DIALOGS"))
                    MessageBoxA(nullptr, text.c_str(), "Shenmue Recompiled", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
#endif
            }
        }
        {
            fs::path mapfile = fs::absolute(dir_, ec).parent_path() / "music-map.ini";
            if (const char* e = std::getenv("DREAM_MUSIC_MAP")) mapfile = e;
            map_.init(mapfile, dir_, usable);
            map_.set_disc(disc_path_);
            if (const char* t = std::getenv("DREAM_S1_MAP_SELFTEST")) {  // "disc,entry,seconds,out.wav"
                int d = 0, e = 0;
                double secs = 0;
                char wav[400] = {};
                if (std::sscanf(t, "%d,%d,%lf,%399[^\n]", &d, &e, &secs, wav) == 4) {
                    const bool ok = map_.self_test(d, e, secs, wav);
                    std::fprintf(stderr, "music: map self-test %s\n", ok ? "written" : "failed");
                }
                std::exit(0);
            }
        }
        if (found.empty()) {
            std::fprintf(stderr,
                         "music: Shenmue Orchestra Version track %d not found in the music folder; "
                         "the opening plays its own music\n",
                         kTrack);
            return;
        }
        std::fprintf(stderr, "music: the opening will play %s\n",
                     found.filename().string().c_str());
        enabled_ = true;  // from here the opening's songs are silenced; the track is decoded below
        worker_ = std::thread([this, found] {
            name_this_thread();
            std::string why;
            auto pcm = decode(found, why);
            if (pcm.empty()) {
                std::fprintf(stderr, "music: could not read %s (%s)\n",
                             found.filename().string().c_str(), why.c_str());
                failed_ = true;
                return;
            }
            pcm_ = std::move(pcm);
            ready_ = true;
        });
    }

    void on_stop(dream::System&, const char*) override {
        if (worker_.joinable()) worker_.join();
        map_.stop();
    }

    void on_vblank(dream::System& sys) override {
        // The console holds another disc than before (s1disc): the map needs that one's list of files. Looked at twice a second.
        const auto& hc = dream::host::host_controls();
        if (++disc_look_ % 30 == 0 && hc.disc_image) {
            std::string now = hc.disc_image();
            if (disc_now_.empty()) disc_now_ = now;
            if (!now.empty() && now != disc_now_) {
                map_.set_disc(disc_now_ = std::move(now));
                disc_ok_ = false;  // the opening's songs lie on disc 1 alone: on another one these sectors hold rooms and models, which must reach the game as they are. Its table, read again, says so anew
            }
        }
        map_.seq_vblank(sys);
    }

    void on_disc_sector(std::uint32_t lba, std::uint8_t* user) override {
        map_.on_disc_sector(lba, user);
        if (!enabled_ || failed_) return;
        if (lba < kArchiveLba || lba >= kArchiveLba + kArchiveSectors) return;
        // Discs 2-4 hold other data at these sectors: act only after the archive's own table was
        // read here and is BGM01.AFS of disc 1 (AFS, 7 entries, the two songs where expected).
        // The game reads the table before any song. Every read of the table checks again, so a
        // disc change is followed.
        if (lba == kArchiveLba) {
            auto u32 = [&](int o) {
                return static_cast<std::uint32_t>(user[o]) | static_cast<std::uint32_t>(user[o + 1]) << 8 |
                       static_cast<std::uint32_t>(user[o + 2]) << 16 | static_cast<std::uint32_t>(user[o + 3]) << 24;
            };
            const bool ok = std::memcmp(user, "AFS", 4) == 0 && u32(4) == 7 &&
                            u32(8) == (kSong1Lba - kArchiveLba) * 2048u && u32(12) <= kSong1Sectors * 2048u &&
                            u32(16) == (kSong2Lba - kArchiveLba) * 2048u && u32(20) <= kSong2Sectors * 2048u;
            if (ok != disc_ok_)
                std::fprintf(stderr, "music: %s\n", ok ? "disc 1's opening music archive found"
                                                       : "not disc 1's opening music archive: music pack idle");
            disc_ok_ = ok;
            return;
        }
        if (!disc_ok_) return;
        const int song = (lba >= kSong1Lba && lba < kSong1Lba + kSong1Sectors)   ? 1
                         : (lba >= kSong2Lba && lba < kSong2Lba + kSong2Sectors) ? 2
                                                                                  : 0;
        const bool header_sector = lba == kSong1Lba || lba == kSong2Lba;
        if (song == 0) {
            // Another part of the archive: the archive's table, or another song (the opening's
            // music is over).
            if (lba >= kSong1Lba && state_ == State::Playing) fade("the game started other music");
            return;
        }
        // Silence: keep the SPSD header; the 4-bit ADPCM data becomes +/- the smallest step.
        if (header_sector)
            std::memset(user + kHeaderBytes, 0x80, 2048 - kHeaderBytes);
        else
            std::memset(user, 0x80, 2048);

        last_read_ = clock_;
        if (song == 1) {
            // Only song 1's start starts the track, and only once per opening (a new opening needs
            // the track to have finished or faded first).
            if (state_ == State::Idle && header_sector) start();
            if (lba == kSong1Lba + kSong1Sectors - 1) {
                song1_done_ = true;
                song1_end_ = clock_;
            }
        } else {
            song2_started_ = true;  // muted; starts and restarts nothing
            if (lba == kSong2Lba + kSong2Sectors - 1) song2_done_at_ = clock_;
        }
        current_ = song;
    }

    // Save states: where the opening's track and the mapped songs are.
    void state_io(dream::StateIo& s) override {
        map_.state_io(s);
        std::int32_t state = static_cast<std::int32_t>(state_), current = current_;
        std::uint8_t done = song1_done_, second = song2_started_, disc = disc_ok_;
        s(state, current, done, second, disc, clock_, last_read_, pos_, fade_left_, delay_left_, started_at_, song1_end_, song2_done_at_);
        if (!s.loading() || !s.ok()) return;
        state_ = state == 1 ? State::Playing : state == 2 ? State::Fading : State::Idle;
        current_ = current, song1_done_ = done != 0, song2_started_ = second != 0, disc_ok_ = disc != 0;
        if (enabled_ && state_ != State::Idle && worker_.joinable()) worker_.join();  // the track has to be there when the first sample is asked for
    }

    bool wants_audio() override { return enabled_ || map_.enabled(); }

    void mix_audio(std::int32_t& l, std::int32_t& r) override {
        map_.mix(l, r);
        if (!enabled_) return;
        ++clock_;
        if (state_ == State::Idle) return;
        // When the opening's music has stopped (see the file comment).
        if (state_ == State::Playing) {
            const std::uint64_t quiet = clock_ - last_read_;
            if (song2_done_at_ && clock_ - song2_done_at_ > 3 * kRate)
                fade("the opening's second song ended");
            else if (song1_done_ && !song2_started_ && clock_ - song1_end_ > 120 * kRate)
                fade("the second song did not start");
            else if (current_ == 1 && !song1_done_ && quiet > 8 * kRate)
                fade("the first song stopped part way");
            else if (current_ == 2 && !song2_done_at_ && quiet > 8 * kRate)
                fade("the second song stopped part way");
        }
        if (!ready_) return;  // still decoding: starts late rather than not at all
        if (delay_left_ > 0 && state_ == State::Playing) {
            --delay_left_;
            return;
        }
        if (pos_ * 2 + 1 >= pcm_.size()) {
            if (state_ != State::Idle) {
                std::fprintf(stderr, "music: track %d ended\n", kTrack);
                reset();
            }
            return;
        }
        float g = kGain * static_cast<float>(g_ost_opening.load(std::memory_order_relaxed));
        if (state_ == State::Fading) {
            g *= static_cast<float>(fade_left_) / static_cast<float>(kRate);
            if (fade_left_ == 0) {
                reset();
                return;
            }
            --fade_left_;
        }
        if (pos_ == 0)
            std::fprintf(stderr, "music: track %d first sample at %.3f s of game audio (opening started at %.3f s)\n",
                         kTrack, static_cast<double>(clock_) / kRate, static_cast<double>(started_at_) / kRate);
        l += static_cast<std::int32_t>(pcm_[pos_ * 2] * g);
        r += static_cast<std::int32_t>(pcm_[pos_ * 2 + 1] * g);
        ++pos_;
    }

private:
    enum class State { Idle, Playing, Fading };
    // Track 6 at 0.6 is about as loud as the game's own music with dialogue over it (RMS ~2 900
    // against ~3 000-4 000 for the original opening, measured 2026-12-21).
    static constexpr float kGain = 0.6f;

    void start() {
        state_ = State::Playing;
        pos_ = 0;
        delay_left_ = static_cast<std::uint64_t>(kStartDelaySeconds * kRate + 0.5);
        started_at_ = clock_;
        std::fprintf(stderr, "music: opening started: playing track %d%s\n", kTrack,
                     ready_ ? "" : " (still decoding)");
    }
    void fade(const char* why) {
        if (state_ != State::Playing) return;
        state_ = State::Fading;
        fade_left_ = kRate;
        std::fprintf(stderr, "music: fading out at %.1f s of track %d: %s\n",
                     static_cast<double>(pos_) / kRate, kTrack, why);
    }
    void reset() {
        state_ = State::Idle;
        pos_ = 0;
        current_ = 0;
        song1_done_ = song2_started_ = false;
        song1_end_ = song2_done_at_ = 0;
    }

    std::string dir_, disc_path_, disc_now_;
    unsigned disc_look_ = 0;
    StreamMap map_;
    bool enabled_ = false;
    std::atomic<bool> ready_{false}, failed_{false};
    std::thread worker_;
    std::vector<std::int16_t> pcm_;

    // Guest thread only.
    State state_ = State::Idle;
    std::uint64_t clock_ = 0, last_read_ = 0, pos_ = 0, fade_left_ = 0, delay_left_ = 0, started_at_ = 0;
    std::uint64_t song1_end_ = 0, song2_done_at_ = 0;
    bool song1_done_ = false, song2_started_ = false;
    bool disc_ok_ = false;  // the archive table read at kArchiveLba is disc 1's BGM01.AFS
    int current_ = 0;
};

MusicPack g_music;
dream::host::Register g_music_reg(g_music);

}  // namespace

namespace s1music {
// ost_songs / ost_follow_fades (settings, applied each vblank by shenmue1.cpp).
void set_options(bool sequenced, bool follow_fades, double volume, double opening) {
    g_seq_on = sequenced;
    g_seq_follow = follow_fades;
    g_ost_volume = volume;
    g_ost_opening = opening;
}
}  // namespace s1music
