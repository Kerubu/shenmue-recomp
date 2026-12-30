// F9 (dreamcomp, 2026-12-26): everything about three pictures that follow each other, in one folder: the game's own one, the extra one between, the next own one.
// For each: the picture as the window showed it, every strip as the game sent it (sent.txt), every draw call as it was made (draws.txt), what each draw call changed
// (steps.bin), and a picture for every piece the frame was built from (pieces/). Beside them the console's memory at the first of the three, the settings and the last
// ten seconds of the run. A tool for finding faults: a port offers it only with its debug keys on.
//
// The game stands still while a picture is taken: the frame has just been drawn, nothing of the console has moved on, and what is drawn in single steps goes into a target
// of its own (render/vk/step_target.h). So a run with a capture in it is the same run as one without. Writing the files is a thread's work of its own.
//
// Never in it: the memory card, the console's settings memory, its ID (zeros in main memory), names, whole paths, clock times.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "dream/render/png.h"
#include "dream/render/vk/offscreen.h"
#include "dream/render/vk/step_target.h"
#include "dream/runtime/host_ext.h"

namespace dream::boot {

class Capture {
public:
    using Frame = dream::render::Frame;
    using Polygon = dream::render::Polygon;
    using Step = dream::render::vk::StepTarget::Step;
    struct Blob {
        std::string name;
        std::vector<std::uint8_t> data;
    };
    static constexpr std::uint64_t kMostTogether = 5ull << 30;  // none is taken while the folder holds more: nothing of the player's is deleted
    static constexpr unsigned kPictures = 3;

    std::string dir;  // empty: the key does nothing
    std::function<void(std::vector<Blob>&)> memory;  // the console's memories and registers, now
    std::function<void(std::FILE*)> about;           // settings.txt
    std::function<void()> done;                      // the files are written (from the writing thread)

    ~Capture() { finish(); }

    // DREAM_CAPTURE_AT=V[,V...] with DREAM_CAPTURE_DIR=DIR (testing): as if F9 were pressed at these vblanks.
    void from_environment() {
        if (const char* d = std::getenv("DREAM_CAPTURE_DIR"); d && *d)
            dir = d;
        for (const char* p = std::getenv("DREAM_CAPTURE_AT"); p && *p;) {
            char* e = nullptr;
            const unsigned long long v = std::strtoull(p, &e, 10);
            if (e == p)
                break;
            at_.push_back(v);
            p = *e == ',' ? e + 1 : e;
        }
    }
    void vblank(std::uint64_t v) {
        now_ = v;
        if (!at_.empty() && v >= at_.front() && !open_ && !writing_) {
            at_.erase(at_.begin());
            ask();
        }
        if (open_ && pictures_.size() == kPictures && v > pictures_.back().vblank + 4)  // the last one was never shown
            close();
        else if (open_ && v > asked_ + 600) {  // ten seconds without three new pictures (a loading time): what there is
            if (!pictures_.empty()) return close();
            open_ = false;
            std::error_code ec;
            std::filesystem::remove(folder_, ec);  // made for this one and still empty: remove() takes nothing else
            std::printf("capture %s: given up, no picture was drawn in ten seconds\n", name_.c_str());
        }
    }
    // A line for the last ten seconds (recent.txt).
    void note(std::string line) {
        recent_.push_back({now_, std::move(line)});
        while (!recent_.empty() && recent_.front().first + 600 < now_) recent_.pop_front();
    }
    // F9. False: not now.
    bool ask() {
        if (dir.empty() || open_)
            return false;
        if (writing_) {
            std::printf("capture: the files of the last one are still being written\n");
            return false;
        }
        finish();
        std::error_code ec;
        std::uint64_t there = 0;
        unsigned last = 0;
        for (const auto& e : std::filesystem::recursive_directory_iterator(dir, ec))
            if (e.is_regular_file(ec))
                there += e.file_size(ec);
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            last = std::max(last, static_cast<unsigned>(std::strtoul(e.path().filename().string().c_str(), nullptr, 10)));
        if (there > kMostTogether) {
            std::fprintf(stderr, "capture: the folder captures holds %.1f GB: none is taken until some are moved away or deleted\n", static_cast<double>(there) / 1073741824.0);
            return false;
        }
        char n[16];
        std::snprintf(n, sizeof n, "%03u", last + 1);
        name_ = n;
        folder_ = std::filesystem::path(dir) / name_;
        std::filesystem::create_directories(folder_, ec);
        if (ec) {
            std::fprintf(stderr, "capture: cannot make a folder for it\n");
            return false;
        }
        there_ = there;
        asked_ = now_;
        pictures_.clear();
        blobs_.clear();
        stood_ = 0;
        open_ = true;
        std::printf("capture %s: asked for at vblank %llu\n", n, static_cast<unsigned long long>(now_));
        std::fflush(stdout);
        return true;
    }
    bool wants() const { return open_ && pictures_.size() < kPictures; }
    bool open() const { return open_; }

    // Right after a picture has been drawn (extra: the one between two of the game's own). `id` is the number under which the window will show it.
    void picture(bool extra, std::uint64_t id, const std::vector<std::uint32_t>& stream, const Frame& drawn_frame, const dream::render::vk::FrameGeometry& geometry,
                 dream::render::vk::Renderer& renderer, dream::render::vk::Context& context, const std::uint8_t* vram, std::size_t vram_size,
                 dream::render::vk::Offscreen& drawn) {
        if (!wants() || (extra && pictures_.empty()))  // an own one comes first
            return;
        if (!steps_.width() && !steps_.create(context, 640, 480)) {
            std::fprintf(stderr, "capture: %s\n", steps_.error().c_str());
            open_ = false;
            return;
        }
        const auto t0 = std::chrono::steady_clock::now();
        Picture p;
        p.extra = extra;
        p.id = id;
        p.vblank = now_;
        static const char* const bad = std::getenv("DREAM_CAPTURE_BAD");  // testing: this strip of the first list is left out of the picture drawn in steps
        Frame spoiled;
        if (bad) {
            spoiled = drawn_frame;
            if (const auto n = static_cast<std::size_t>(std::strtoul(bad, nullptr, 10)); n < spoiled.lists[0].size()) spoiled.lists[0].erase(spoiled.lists[0].begin() + static_cast<std::ptrdiff_t>(n));
        }
        const Frame& frame = bad ? spoiled : drawn_frame;
        if (!steps_.render(renderer, frame, geometry)) {
            std::fprintf(stderr, "capture: %s\n", steps_.error().c_str());
            open_ = false;
            return;
        }
        p.stream = stream;
        walk(stream.data(), stream.size(), p.sent);
        p.frame = frame;
        p.steps = steps_.steps;
        // the frame is copied: its polygons lie somewhere else in the copy
        for (Step& s : p.steps)
            if (s.poly)
                for (std::size_t l = 0; l < frame.lists.size(); ++l)
                    if (!frame.lists[l].empty() && s.poly >= frame.lists[l].data() && s.poly < frame.lists[l].data() + frame.lists[l].size())
                        s.poly = reinterpret_cast<const Polygon*>(l * 1000000 + static_cast<std::size_t>(s.poly - frame.lists[l].data()) + 1);
        p.rgb = steps_.rgb;
        p.last = steps_.last();
        if (drawn.width() == steps_.width() && drawn.height() == steps_.height())
            if (const std::uint32_t* px = drawn.pixels()) {
                p.other = 0;
                for (std::size_t i = 0; i < p.last.size(); ++i) p.other += ((p.last[i] ^ px[i]) & 0xFFFFFFu) != 0;
            }
        for (const auto& l : p.frame.lists)
            for (const Polygon& q : l)
                if (q.pcw & 8u)
                    p.textures.emplace(texture_key(q), texture_sum(q, vram, vram_size));
        if (!extra)
            for (auto* e : dream::host::extensions())
                e->list_owners([&](const std::uint32_t* w, std::size_t n, const dream::host::DrawOwner& o) {
                    std::vector<Sent> s;
                    walk(w, n, s);
                    for (const Sent& i : s) p.owners.emplace(i.key, o);
                });
        if (pictures_.empty() && memory)
            memory(blobs_);
        pictures_.push_back(std::move(p));
        stood_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    // After every picture the window has shown: true when its points are wanted.
    bool wants_window(std::uint64_t id) const {
        if (open_)
            for (const Picture& p : pictures_)
                if (p.id == id && p.window.empty())
                    return true;
        return false;
    }
    void window(std::uint64_t id, std::uint64_t v, std::vector<std::uint8_t>&& rgb, std::uint32_t w, std::uint32_t h) {
        for (Picture& p : pictures_)
            if (p.id == id && p.window.empty()) {
                p.window = std::move(rgb), p.window_w = w, p.window_h = h, p.shown_at = v;
                break;
            }
        if (pictures_.size() == kPictures && !pictures_.back().window.empty())
            close();
    }
    // The extra picture that was drawn last is not shown: why.
    void held(std::uint64_t id, const std::string& why) {
        for (Picture& p : pictures_)
            if (p.id == id)
                p.held = why;
    }
    void finish() {
        if (writer_.joinable())
            writer_.join();
    }

private:
    struct Sent {  // a strip as the game sent it
        std::uint32_t list = 0, pcw = 0, isp = 0, tsp = 0, tcw = 0, vertices = 0, word = 0;
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, fx = 0, fy = 0;  // its box; its first corner
        std::uint64_t key = 0;  // of its header and its first corner's words
        const char* kind = "strip";
    };
    struct Picture {
        bool extra = false;
        std::uint64_t id = 0, vblank = 0, shown_at = 0;
        std::vector<std::uint32_t> stream;
        std::vector<Sent> sent;
        Frame frame;
        std::vector<Step> steps;
        std::vector<std::uint8_t> rgb, window;
        std::uint32_t window_w = 0, window_h = 0;
        std::vector<std::uint32_t> last;
        std::map<std::uint64_t, std::uint64_t> textures;  // texture_key -> sum of its content
        std::unordered_map<std::uint64_t, dream::host::DrawOwner> owners;
        std::string held;
        long other = -1;  // points of the finished picture that are not as in the one drawn for the window; -1: that one has another size
    };

    // Whatever else runs on the PC, the game first, gets the processor before the writing of files does.
    static void below_normal() {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    }
    // Three channels, 8 bits, each row with whichever of the five filters leaves the least; compressed by the engine's own encoder (render/png.h), whose pictures have four channels.
    static void save_png(const std::filesystem::path& file, const std::uint8_t* rgb, std::uint32_t w, std::uint32_t h) {
        const std::size_t row = std::size_t{w} * 3;
        std::vector<std::uint8_t> raw((row + 1) * h), line[5];
        for (auto& l : line) l.resize(row);
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t *c = rgb + y * row, *u = y ? c - row : nullptr;
            unsigned best = 0;
            std::uint64_t least = ~std::uint64_t{0};
            for (unsigned k = 0; k < 5; ++k) {
                std::uint64_t sum = 0;
                for (std::size_t x = 0; x < row; ++x) {
                    const int l = x >= 3 ? c[x - 3] : 0, o = u ? u[x] : 0, d = u && x >= 3 ? u[x - 3] : 0;
                    const int pl = std::abs(o - d), po = std::abs(l - d), pd = std::abs(l + o - 2 * d);
                    const int guess = k == 0 ? 0 : k == 1 ? l : k == 2 ? o : k == 3 ? (l + o) / 2 : pl <= po && pl <= pd ? l : po <= pd ? o : d;
                    const std::uint8_t v = static_cast<std::uint8_t>(c[x] - guess);
                    line[k][x] = v;
                    sum += v < 128 ? v : 256u - v;
                }
                if (sum < least) least = sum, best = k;
            }
            raw[y * (row + 1)] = static_cast<std::uint8_t>(best);
            std::memcpy(&raw[y * (row + 1) + 1], line[best].data(), row);
        }
        std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        const auto be = [&out](std::uint32_t v) { for (int i = 24; i >= 0; i -= 8) out.push_back(static_cast<std::uint8_t>(v >> i)); };
        const auto chunk = [&](const char* type, const std::vector<std::uint8_t>& d) {
            be(static_cast<std::uint32_t>(d.size()));
            const std::size_t from = out.size();
            out.insert(out.end(), type, type + 4);
            out.insert(out.end(), d.begin(), d.end());
            be(dream::render::png::crc32(out.data() + from, out.size() - from));
        };
        std::vector<std::uint8_t> head;
        for (const std::uint32_t v : {w, h})
            for (int i = 24; i >= 0; i -= 8) head.push_back(static_cast<std::uint8_t>(v >> i));
        head.insert(head.end(), {8, 2, 0, 0, 0});  // 8 bits, RGB
        chunk("IHDR", head);
        chunk("IDAT", dream::render::png::zlib_compress(raw.data(), raw.size()));
        chunk("IEND", {});
        if (std::FILE* o = std::fopen(file.string().c_str(), "wb")) {
            std::fwrite(out.data(), 1, out.size(), o);
            std::fclose(o);
        }
    }
    static float f(std::uint32_t w) {
        float v;
        std::memcpy(&v, &w, 4);
        return v;
    }
    static std::uint64_t mix(std::uint64_t h, std::uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

    // The list as it was sent, read here once more and on its own, so that a strip which the decoder drops is still seen. Sizes as in display_list.cpp.
    static void walk(const std::uint32_t* w, std::size_t n, std::vector<Sent>& out) {
        std::uint32_t list = 5, head[4] = {};
        enum { kNone, kPolygon, kSprite, kVolume } what = kNone;
        bool opened = false;
        Sent s;
        for (std::size_t i = 0; i + 8 <= n;) {
            const std::uint32_t p = w[i], para = p >> 29;
            if (para == 0) {
                list = 5, what = kNone, opened = false, i += 8;
            } else if (para == 4 || para == 5) {
                if (list == 5) list = (p >> 24) & 7u;
                for (int k = 0; k < 4; ++k) head[k] = w[i + static_cast<std::size_t>(k)];
                what = list == 1 || list == 3 ? kVolume : para == 5 ? kSprite : kPolygon;
                const bool wide = what == kPolygon && ((p >> 4) & 3u) == 2 && ((p & 0x40u) || (p & 0xCu) == 0xCu);
                i += wide ? 16 : 8;
                opened = false;
            } else if (para == 7 && what != kNone) {
                const std::uint32_t h = head[0];
                const bool wide = what != kPolygon || ((h & 0x40u) ? (h & 8u) != 0 : (h & 8u) && ((h >> 4) & 3u) == 1);
                if (i + (wide ? 16 : 8) > n) break;
                if (!opened) {
                    s = Sent{};
                    s.list = list, s.pcw = head[0], s.isp = head[1], s.tsp = head[2], s.tcw = head[3], s.word = static_cast<std::uint32_t>(i);
                    s.kind = what == kVolume ? "volume" : what == kSprite ? "sprite" : "strip";
                    s.fx = f(w[i + 1]), s.fy = f(w[i + 2]);
                    s.key = 0xcbf29ce484222325ull;
                    for (const std::uint32_t k : head) s.key = mix(s.key, k);
                    for (int k = 1; k < 8; ++k) s.key = mix(s.key, w[i + static_cast<std::size_t>(k)]);
                    opened = true;
                }
                const auto corner = [&](std::size_t at) {
                    const float x = f(w[at]), y = f(w[at + 1]);
                    s.x0 = std::min(s.x0, x), s.x1 = std::max(s.x1, x), s.y0 = std::min(s.y0, y), s.y1 = std::max(s.y1, y);
                    ++s.vertices;
                };
                corner(i + 1);
                if (what != kPolygon) corner(i + 4), corner(i + 7);
                if (what == kSprite) corner(i + 10);
                if ((p >> 28) & 1u || what != kPolygon) {
                    out.push_back(s);
                    opened = false;
                }
                i += wide ? 16 : 8;
            } else {
                i += 8;
            }
        }
    }
    static std::uint64_t texture_key(const Polygon& p) { return std::uint64_t{p.tcw} << 32 | (p.tsp & 0x3Fu); }
    static std::uint32_t texture_bytes(const Polygon& p) {
        const std::uint32_t w = 8u << ((p.tsp >> 3) & 7u), h = 8u << (p.tsp & 7u), format = (p.tcw >> 27) & 7u;
        const std::uint32_t one = (p.tcw & 0x40000000u) ? 2048 + w * h / 4 : format == 5 ? w * h / 2 : format == 6 ? w * h : w * h * 2;
        return (p.tcw & 0x80000000u) ? one + one / 3 : one;
    }
    static std::uint64_t texture_sum(const Polygon& p, const std::uint8_t* vram, std::size_t size) {
        std::uint64_t h = 0xcbf29ce484222325ull;
        const std::size_t from = (p.tcw & 0x1FFFFFu) * std::size_t{8}, to = std::min(size, from + texture_bytes(p));
        for (std::size_t i = from; i + 8 <= to; i += 8) {
            std::uint64_t v;
            std::memcpy(&v, vram + i, 8);
            h = mix(h, v);
        }
        return h;
    }
    static const Polygon& poly(const Picture& p, const Step& s) {
        const std::size_t k = reinterpret_cast<std::size_t>(s.poly) - 1;
        return p.frame.lists[k / 1000000][k % 1000000];
    }

    void close() {
        open_ = false;
        std::printf("capture %s: %zu pictures taken, the game stood still for %.1f s; writing the files\n", name_.c_str(), pictures_.size(), stood_);
        std::fflush(stdout);
        std::vector<std::pair<std::uint64_t, std::string>> recent(recent_.begin(), recent_.end());
        if (std::FILE* s = open("settings.txt")) {
            if (about) about(s);
            std::fclose(s);
        }
        writing_ = true;
        writer_ = std::thread([this, pictures = std::move(pictures_), blobs = std::move(blobs_), recent = std::move(recent)] {
            write(pictures, blobs, recent);
            if (done) done();
            writing_ = false;
        });
        pictures_.clear();
        blobs_.clear();
    }
    std::FILE* open(const std::string& name) const {
        const auto p = folder_ / name;
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        return std::fopen(p.string().c_str(), "wb");
    }
    void bytes(const std::string& name, const void* data, std::size_t n) const {
        if (std::FILE* o = open(name)) {
            std::fwrite(data, 1, n, o);
            std::fclose(o);
        }
    }

    void write(const std::vector<Picture>& pictures, const std::vector<Blob>& blobs, const std::vector<std::pair<std::uint64_t, std::string>>& recent) const {
        below_normal();
        if (std::FILE* o = open("READ ME.txt")) {
            std::fputs("This folder holds three pictures of the game that follow each other: 1 and 3 are the game's own, 2 is the extra one between them (without the 60 version: the\n"
                       "next own ones). It was made with F9 and is for finding faults. Nothing in it leaves this PC by itself; it can be deleted whenever it isn't needed any more.\n\n"
                       "window.png is the picture as it stood in the window, finished.png the same as the console draws it (640 x 480).\n"
                       "In \"pieces\" the picture is put together piece by piece: what is drawn so far is bright, the rest is still dark. The first of them that looks wrong names the piece.\n"
                       "Please go through them one at a time and don't hold the key down: at speed the pictures would flicker.\n\n"
                       "draws.txt: every draw call, in order. sent.txt: every strip as the game sent it. steps.bin: what each draw call changed. memory: the console's memory.\n", o);
            std::fclose(o);
        }
        for (const Blob& b : blobs) bytes("memory/" + b.name, b.data.data(), b.data.size());
        if (std::FILE* o = open("recent.txt")) {
            for (const auto& [v, line] : recent) std::fprintf(o, "%llu %s\n", static_cast<unsigned long long>(v), line.c_str());
            std::fclose(o);
        }
        unsigned n = 0;
        const Picture* own = nullptr;  // the last own picture before this one
        for (const Picture& p : pictures) {
            const std::string at = std::to_string(++n) + (p.extra ? " extra/" : " own/");
            one(p, own, at, n < kPictures);
            if (!p.extra) own = &p;
        }
        std::uint64_t size = 0;
        std::error_code ec;
        for (const auto& e : std::filesystem::recursive_directory_iterator(folder_, ec))
            if (e.is_regular_file(ec)) size += e.file_size(ec);
        std::printf("capture %s: written, %.0f MB; all captures together %.1f GB\n", name_.c_str(), static_cast<double>(size) / 1048576.0,
                    static_cast<double>(there_ + size) / 1073741824.0);
        std::fflush(stdout);
    }

    void one(const Picture& p, const Picture* own, const std::string& at, bool pieces) const {
        bytes(at + "list.ta", p.stream.data(), p.stream.size() * 4);
        if (!p.window.empty()) save_png(folder_ / (at + "window.png"), p.window.data(), p.window_w, p.window_h);
        // the strips of the frame in the order they came, and which of the sent ones each is
        struct Strip { unsigned list, index; std::uint32_t first; std::int64_t sent; };
        std::vector<Strip> strips;
        for (unsigned l = 0; l < p.frame.lists.size(); ++l)
            for (unsigned i = 0; i < p.frame.lists[l].size(); ++i) strips.push_back({l, i, p.frame.lists[l][i].first, -1});
        std::sort(strips.begin(), strips.end(), [](const Strip& a, const Strip& b) { return a.first < b.first; });
        std::vector<std::int64_t> number(p.sent.size(), -1);  // of a sent strip: its number in the frame
        std::array<std::size_t, 5> from{};
        for (std::size_t k = 0; k < strips.size(); ++k) {
            const Polygon& q = p.frame.lists[strips[k].list][strips[k].index];
            for (std::size_t i = from[strips[k].list]; i < p.sent.size(); ++i) {
                const Sent& s = p.sent[i];
                if (s.list != strips[k].list || (s.kind[1] == 'p' ? s.isp ^ (1u << 27) : s.isp) != q.isp ||  // "sprite": the decoder turns its winding
                    s.tsp != q.tsp || s.tcw != q.tcw || s.vertices != q.count) continue;
                strips[k].sent = static_cast<std::int64_t>(i);
                number[i] = static_cast<std::int64_t>(k);
                from[strips[k].list] = i + 1;
                break;
            }
        }
        std::map<std::uint32_t, std::size_t> by_first;
        for (std::size_t k = 0; k < strips.size(); ++k) by_first[strips[k].first] = k;
        // who drew it: the port says it for the game's own picture; an extra one's strips are found by their header, the k-th with it there is the k-th with it here
        struct Who { dream::host::DrawOwner o; float x = 0, y = 0; bool known = false; };
        const auto head = [](const Sent& s) { return mix(mix(mix(mix(mix(0xcbf29ce484222325ull, s.list), s.pcw & 0xEFFFFFFFu), s.isp), s.tsp), s.tcw); };
        std::map<std::uint64_t, std::vector<Who>> before;
        if (own)
            for (const Sent& s : own->sent) {
                const auto o = own->owners.find(s.key);
                before[head(s)].push_back({o != own->owners.end() ? o->second : dream::host::DrawOwner{}, s.fx, s.fy, o != own->owners.end()});
            }
        std::map<std::uint64_t, std::size_t> seen;
        std::vector<Who> who(p.sent.size());
        std::vector<float> moved(p.sent.size(), -1.0f);
        for (std::size_t i = 0; i < p.sent.size(); ++i) {
            const Sent& s = p.sent[i];
            const auto b = before.find(head(s));
            const std::size_t k = seen[head(s)]++;
            if (b != before.end() && k < b->second.size()) {
                who[i] = b->second[k];
                moved[i] = std::hypot(s.fx - b->second[k].x, s.fy - b->second[k].y);
            }
            if (const auto o = p.owners.find(s.key); o != p.owners.end()) who[i].o = o->second, who[i].known = true;
        }
        std::vector<std::uint32_t> drawn(strips.size(), 0);
        const std::size_t shadows = static_cast<std::size_t>(std::count_if(p.sent.begin(), p.sent.end(), [](const Sent& i) { return i.kind[1] == 'o'; }));  // "volume"
        if (std::FILE* o = open(at + "draws.txt")) {
            const std::string shown = !p.window.empty() ? "in the window at vblank " + std::to_string(p.shown_at) : p.held.empty() ? "not in the window while this was taken" : p.held;
            std::fprintf(o, "# %s picture, drawn after vblank %llu, %s; %zu strips and %zu shadow triangles sent, %zu strips in the picture with the plane behind it, %zu draw calls; %u x %u points a step\n# drawn in steps and drawn for the window: %ld points differ (-1: not compared, the window's is drawn at another size)\n",
                         p.extra ? "the extra" : "the game's own", static_cast<unsigned long long>(p.vblank), shown.c_str(), p.sent.size() - shadows, shadows, strips.size(), p.steps.size(), 640u, 480u, p.other);
            std::fputs("# draw pass strip corners | box of the strip x0 y0 x1 y1 | changed x y w h points | nearest farthest (1/w) | depth writes cull | blend from to | shade fog use-alpha no-texture-alpha clip | "
                       "texture address format size filter sum | words | task record function object | px since the last own picture\n", o);
            for (std::size_t d = 0; d < p.steps.size(); ++d) {
                const Step& s = p.steps[d];
                if (!s.poly) {
                    std::fprintf(o, "%zu shadow - - | - | %u %u %u %u %u\n", d, s.x, s.y, s.w, s.h, s.changed);
                    continue;
                }
                const Polygon& q = poly(p, s);
                const auto k = by_first.find(q.first);
                const std::size_t strip = k == by_first.end() ? 0 : k->second;
                ++drawn[strip];
                const std::int64_t i = strips.empty() ? -1 : strips[strip].sent;
                float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
                for (std::uint32_t v = s.first; v < s.first + s.count; ++v) {
                    const auto& c = p.frame.vertices[v];
                    x0 = std::min(x0, c.x), x1 = std::max(x1, c.x), y0 = std::min(y0, c.y), y1 = std::max(y1, c.y), z0 = std::min(z0, c.z), z1 = std::max(z1, c.z);
                }
                static const char* const depth[] = {"never", "less", "equal", "less-equal", "greater", "not-equal", "greater-equal", "always"};
                static const char* const cull[] = {"both", "small", "negative", "positive"};
                static const char* const factor[] = {"0", "1", "other", "1-other", "sa", "1-sa", "da", "1-da"};
                static const char* const shade[] = {"decal", "modulate", "decal-alpha", "modulate-alpha"};
                static const char* const fog[] = {"table", "vertex", "none", "table2"};
                static const char* const format[] = {"1555", "565", "4444", "yuv", "bump", "pal4", "pal8", "?"};
                std::fprintf(o, "%zu %s %zu %u | %.1f %.1f %.1f %.1f | %u %u %u %u %u | %.6f %.6f | ", d, s.occluder ? "depth-first" : s.blended ? "see-through" : s.alpha_test ? "cut-out" : "solid", strip,
                             s.count, static_cast<double>(x0), static_cast<double>(y0), static_cast<double>(x1), static_cast<double>(y1), s.x, s.y, s.w, s.h, s.changed, static_cast<double>(z1),
                             static_cast<double>(z0));
                std::fprintf(o, "%s %s %s | %s %s | %s %s %u %u %u | ", depth[q.isp >> 29], (q.isp >> 26) & 1u ? "no" : "yes", cull[(q.isp >> 27) & 3u], factor[q.tsp >> 29], factor[(q.tsp >> 26) & 7u],
                             shade[(q.tsp >> 6) & 3u], fog[(q.tsp >> 22) & 3u], (q.tsp >> 20) & 1u, (q.tsp >> 19) & 1u, q.tile_clip & 3u);
                if (q.pcw & 8u) {
                    const auto t = p.textures.find(texture_key(q));
                    std::fprintf(o, "%06x %s%s%s %ux%u %s %016llx | ", (q.tcw & 0x1FFFFFu) * 8u, format[(q.tcw >> 27) & 7u], (q.tcw & 0x40000000u) ? "-vq" : "", (q.tcw & 0x80000000u) ? "-mip" : "",
                                 8u << ((q.tsp >> 3) & 7u), 8u << (q.tsp & 7u), ((q.tsp >> 13) & 3u) ? "smooth" : "point",
                                 static_cast<unsigned long long>(t == p.textures.end() ? 0 : t->second));
                } else {
                    std::fputs("none | ", o);
                }
                std::fprintf(o, "%08x %08x %08x %08x | ", q.pcw, q.isp, q.tsp, q.tcw);
                if (i < 0) std::fputs("background - - - | -\n", o);
                else {
                    const Who& w = who[static_cast<std::size_t>(i)];
                    if (w.o.task) std::fprintf(o, "%08x %08x %08x %08x", w.o.task, w.o.record, w.o.function, w.o.object);
                    else std::fputs("- - - -", o);
                    if (moved[static_cast<std::size_t>(i)] >= 0) std::fprintf(o, " | %.2f\n", static_cast<double>(moved[static_cast<std::size_t>(i)]));
                    else std::fputs(own ? " | new\n" : " | -\n", o);
                }
            }
            std::string gone;
            unsigned missing = 0;
            for (std::size_t i = 0; i < p.sent.size(); ++i) {
                if (std::strcmp(p.sent[i].kind, "volume") == 0) continue;
                const char* why = number[i] < 0 ? "not in the picture" : drawn[static_cast<std::size_t>(number[i])] == 0 ? "in the picture, but no draw call" : nullptr;
                if (!why) continue;
                ++missing;
                char b[160];
                std::snprintf(b, sizeof b, "# sent, but not drawn: line %zu of sent.txt, strip %lld, list %u, texture word %08x: %s\n", i, static_cast<long long>(number[i]), p.sent[i].list, p.sent[i].tcw, why);
                gone += b;
            }
            std::fprintf(o, "# %u strips were sent and not drawn\n%s", missing, gone.c_str());
            std::fclose(o);
        }
        if (std::FILE* o = open(at + "sent.txt")) {
            std::fputs("# line list kind corners | box x0 y0 x1 y1 | words | place in the list, in words | strip number in draws.txt | task record function object\n", o);
            for (std::size_t i = 0; i < p.sent.size(); ++i) {
                const Sent& s = p.sent[i];
                const Who& w = who[i];
                std::fprintf(o, "%zu %u %s %u | %.1f %.1f %.1f %.1f | %08x %08x %08x %08x | %u | %lld | %08x %08x %08x %08x\n", i, s.list, s.kind, s.vertices, static_cast<double>(s.x0), static_cast<double>(s.y0),
                             static_cast<double>(s.x1), static_cast<double>(s.y1), s.pcw, s.isp, s.tsp, s.tcw, s.word, static_cast<long long>(number[i]), w.o.task, w.o.record, w.o.function, w.o.object);
            }
            std::fclose(o);
        }
        // steps.bin: "DREAMSTP", width, height, number of steps; for each step x y w h (16 bit), points changed, bytes that follow in the second part (32 bit); then the points, three bytes each
        if (std::FILE* o = open(at + "steps.bin")) {
            const std::uint32_t n = static_cast<std::uint32_t>(p.steps.size()), size[3] = {640, 480, n};
            std::fwrite("DREAMSTP", 1, 8, o);
            std::fwrite(size, 4, 3, o);
            for (const Step& s : p.steps) {
                const std::uint16_t r[4] = {s.x, s.y, s.w, s.h};
                const std::uint32_t c[2] = {s.changed, 3u * s.w * s.h};
                std::fwrite(r, 2, 4, o);
                std::fwrite(c, 4, 2, o);
            }
            std::fwrite(p.rgb.data(), 1, p.rgb.size(), o);
            std::fclose(o);
        }
        if (p.last.size() == std::size_t{640} * 480) {
            std::vector<std::uint32_t> px = p.last;
            for (std::uint32_t& c : px) c |= 0xFF000000u;
            dream::render::png::write_file(folder_ / (at + "finished.png"), px.data(), 640, 480);
        }
        if (pieces) flipbook(p, at);
    }

    // A picture for every piece: neighbouring draw calls with the same header words. Everything starts dark (the finished picture at a third of its brightness) and each point becomes bright
    // when something is drawn there, so that nothing goes from bright to black and back.
    void flipbook(const Picture& p, const std::string& at) const {
        struct Piece { std::size_t from, to; };
        std::vector<Piece> pieces;
        const auto same = [&](const Step& a, const Step& b) {
            if (!a.poly || !b.poly) return !a.poly && !b.poly;
            const Polygon &x = poly(p, a), &y = poly(p, b);
            return a.blended == b.blended && a.occluder == b.occluder && x.isp == y.isp && x.tsp == y.tsp && x.tcw == y.tcw;
        };
        for (std::size_t i = 0; i < p.steps.size(); ++i) {
            if (p.steps[i].occluder) continue;  // depth only: nothing to see
            if (!pieces.empty() && pieces.back().to == i && same(p.steps[i - 1], p.steps[i])) pieces.back().to = i + 1;
            else pieces.push_back({i, i + 1});
        }
        constexpr std::size_t kPoints = 640 * 480;
        std::vector<std::uint8_t> now(kPoints * 3, 0), show(kPoints * 3);
        for (std::size_t i = 0; i < kPoints; ++i)
            for (int c = 0; c < 3; ++c) show[i * 3 + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>((((p.last[i] >> (8 * c)) & 0xFFu) * 35 / 100) & ~7u);  // in steps of 8: a third smaller files
        struct Job { std::string file; std::vector<std::uint8_t> rgb; };
        std::vector<Job> jobs;
        const auto flush = [&] {
            std::atomic<std::size_t> next{0};
            std::vector<std::thread> t;
            for (int k = 0; k < 4; ++k)
                t.emplace_back([&] {
                    below_normal();
                    for (std::size_t j; (j = next++) < jobs.size();) save_png(jobs[j].file, jobs[j].rgb.data(), 640, 480);
                });
            for (auto& i : t) i.join();
            jobs.clear();
        };
        std::error_code ec;
        std::filesystem::create_directories(folder_ / (at + "pieces"), ec);
        unsigned n = 0;
        for (const Piece& q : pieces) {
            bool changed = false;
            for (std::size_t i = q.from; i < q.to; ++i) {
                const Step& s = p.steps[i];
                const std::uint8_t* px = p.rgb.data() + s.at;
                for (std::uint32_t y = 0; y < s.h; ++y)
                    for (std::uint32_t x = 0; x < s.w; ++x, px += 3) {
                        const std::size_t a = (static_cast<std::size_t>(s.y + y) * 640 + s.x + x) * 3;
                        if (std::memcmp(&now[a], px, 3) == 0) continue;
                        std::memcpy(&now[a], px, 3);
                        std::memcpy(&show[a], px, 3);
                        changed = true;
                    }
            }
            ++n;
            if (!changed) continue;  // nothing to see of it: its number is missing among the files
            char name[96];
            std::snprintf(name, sizeof name, "%04u draws %zu to %zu.png", n, q.from, q.to - 1);
            jobs.push_back({(folder_ / (at + "pieces") / name).string(), show});
            if (jobs.size() == 64) flush();
        }
        flush();
    }

    dream::render::vk::StepTarget steps_;
    std::vector<std::uint64_t> at_;
    std::uint64_t now_ = 0, there_ = 0, asked_ = 0;
    std::atomic<bool> writing_{false};
    double stood_ = 0;  // seconds
    std::deque<std::pair<std::uint64_t, std::string>> recent_;
    std::string name_;
    std::filesystem::path folder_;
    bool open_ = false;
    std::vector<Picture> pictures_;
    std::vector<Blob> blobs_;
    std::thread writer_;
};

}  // namespace dream::boot
