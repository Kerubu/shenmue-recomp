// Testing the flash rule (dreamcomp, 2026-12-25): other forms of it, each with records and a measurement of its own, on the very pictures of a run. What a form lets
// through and keeps back is worked out beside the run and changes nothing in it, so one run tells what every form would have shown.
// DREAM_EXTRA_NET_TRY=FILE, DREAM_EXTRA_NET_TRY_RULES=few/strict/late/span[/quick/from[/swing/calm[/hard[/big[/limit[/apart[/near[/busy[/one[/none[/backs[/far]]]]]]]]]]]][,...], DREAM_EXTRA_NET_TRY_AT=V0:V1[,...] (stretches of vblanks: each begins afresh).
// The file: "FORM VBLANK third near more... red-third red-near" (per mille of the field, only where one is not 0; form 0: the game's own pictures alone, 1: every picture),
// and for each stretch and form "# FORM name V0 V1 tried left-out".
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "flash_check.h"
#include "flash_net.h"

namespace dream::boot {

class FlashTry {
public:
    using Small = FlashNet::Small;
    FlashTry(const char* file, const char* rules, const char* at) : out_(std::fopen(file, "w")) {
        unsigned long long v0 = 0, v1 = 0;
        for (int n = 0; std::sscanf(at, "%llu:%llu%n", &v0, &v1, &n) == 2; at += *at == ',') at_.push_back({v0, v1}), at += n;
        forms_.push_back(std::make_unique<Form>("own", FlashNetRule{}, 0));
        forms_.push_back(std::make_unique<Form>("all", FlashNetRule{}, 1));
        for (std::string all = rules; !all.empty();) {
            const std::string one = all.substr(0, all.find(','));
            all.erase(0, one.size() + (one.size() < all.size()));
            FlashNetRule r;
            unsigned a[18] = {r.few, r.strict, r.late, r.span, r.quick, r.from, r.swing, r.calm, r.hard, r.big, r.limit, r.apart, r.near, r.busy, r.one, r.none, r.backs, r.far};
            std::sscanf(one.c_str(), "%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u/%u", a, a + 1, a + 2, a + 3, a + 4, a + 5, a + 6, a + 7, a + 8, a + 9, a + 10, a + 11, a + 12, a + 13, a + 14, a + 15, a + 16, a + 17);
            r.few = a[0], r.strict = a[1], r.late = a[2], r.span = a[3], r.quick = a[4], r.from = a[5], r.swing = a[6], r.calm = a[7], r.hard = a[8] != 0, r.big = a[9], r.limit = a[10], r.apart = a[11], r.near = a[12], r.busy = a[13], r.one = a[14], r.none = a[15], r.backs = a[16] != 0, r.far = a[17];
            forms_.push_back(std::make_unique<Form>(one, r, 2));
        }
        for (std::size_t i = 0; i < forms_.size(); ++i) forms_[i]->worker = std::thread([this, i] { run(*forms_[i], i); });
    }
    ~FlashTry() {
        for (auto& f : forms_) {
            { std::lock_guard<std::mutex> k(f->m); f->end = true; }
            f->news.notify_all();
        }
        for (auto& f : forms_) f->worker.join();
        if (out_) std::fclose(out_);
    }
    FlashTry(const FlashTry&) = delete;
    FlashTry& operator=(const FlashTry&) = delete;

    bool wants(std::uint64_t vblank) const {
        return std::any_of(at_.begin(), at_.end(), [&](const auto& r) { return vblank >= r.first && vblank < r.second; });
    }
    // kind 0: a picture of the game's own; 1: an extra one; 2: the one expected after the extra one just before
    void put(std::uint64_t vblank, unsigned kind, const Small& s) {
        auto p = std::make_shared<Item>();
        p->v = static_cast<std::uint32_t>(vblank), p->kind = kind, p->s = s;
        if (kind < 2) {
            p->rgb.reserve(s.r.size() * 3);
            const auto byte = [](float v) {
                const float c = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
                return static_cast<std::uint8_t>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
            };
            for (std::size_t i = 0; i < s.r.size(); ++i) p->rgb.push_back(byte(s.r[i])), p->rgb.push_back(byte(s.g[i])), p->rgb.push_back(byte(s.b[i]));
        }
        for (auto& f : forms_) {
            std::unique_lock<std::mutex> k(f->m);
            f->room.wait(k, [&] { return f->todo.size() < 100; });
            f->todo.push_back(p);
            k.unlock();
            f->news.notify_one();
        }
    }

private:
    struct Item {
        std::uint32_t v = 0;
        unsigned kind = 0;
        Small s;
        std::vector<std::uint8_t> rgb;
    };
    using Ref = std::shared_ptr<const Item>;
    struct Form {
        Form(std::string n, FlashNetRule r, int w) : name(std::move(n)), rule(r), what(w) {}
        std::string name;
        FlashNetRule rule;
        int what;  // 0: no extra picture, 1: every one, 2: by the rule
        std::mutex m;
        std::condition_variable news, room;
        std::deque<Ref> todo;
        bool end = false;
        std::thread worker;
    };

    void run(Form& f, std::size_t number) {
        std::unique_ptr<FlashNet> net;
        std::unique_ptr<FlashCheck> check;
        Ref last, extra;
        std::uint32_t v0 = 0;
        long tried = 0, left = 0;
        std::string text;
        const auto write = [&] {
            std::lock_guard<std::mutex> k(file_);
            if (out_) std::fwrite(text.data(), 1, text.size(), out_), std::fflush(out_);
            text.clear();
        };
        const auto done = [&] {
            if (!last) return;
            text += "# " + std::to_string(number) + " " + f.name + " " + std::to_string(v0) + " " + std::to_string(last->v) + " " + std::to_string(tried) + " " + std::to_string(left) + "\n";
            tried = left = 0;
            write();
        };
        const auto show = [&](const Item& p) {
            const auto r = check->picture(p.rgb.data(), FlashCheck::kW, FlashCheck::kH, p.v);
            const std::array<unsigned, 8> q = {r.third.together.share, r.near.together.share, r.more[0].together.share, r.more[1].together.share,
                                               r.more[2].together.share, r.more[3].together.share, r.third.red_together.share, r.near.red_together.share};
            if (std::none_of(q.begin(), q.end(), [](unsigned x) { return x != 0; })) return;
            text += std::to_string(number) + " " + std::to_string(p.v);
            for (const unsigned x : q) text += " " + std::to_string(x);
            text += "\n";
        };
        const auto decide = [&](const Small& next) {
            if (!extra) return;
            ++tried;
            const bool fine = f.what == 1 || (f.what == 2 && (!net->matters(extra->s, extra->v) || net->look(extra->s, next, extra->v).why == FlashNet::Why::fine));
            if (fine) {
                if (f.what == 2) net->extra(extra->s, extra->v);
                show(*extra);
            } else ++left;
            extra.reset();
        };
        for (;;) {
            Ref p;
            {
                std::unique_lock<std::mutex> k(f.m);
                f.news.wait(k, [&] { return f.end || !f.todo.empty(); });
                if (f.todo.empty()) break;
                p = std::move(f.todo.front());
                f.todo.pop_front();
            }
            f.room.notify_one();
            if (p->kind == 0) {
                if (extra) decide(last->s);
                if (!last || p->v > last->v + 60 || p->v < last->v) {
                    done();
                    net = std::make_unique<FlashNet>(f.rule), check = std::make_unique<FlashCheck>(), v0 = p->v;
                }
                if (f.what == 2) net->real(p->s, p->v);
                show(*p);
                last = p;
            } else if (p->kind == 1 && last) {
                if (extra) decide(last->s);
                extra = p;
            } else if (p->kind == 2 && extra && extra->v + 1 == p->v) decide(p->s);
        }
        done();
    }

    std::FILE* out_ = nullptr;
    std::mutex file_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> at_;
    std::vector<std::unique_ptr<Form>> forms_;
};

}  // namespace dream::boot
