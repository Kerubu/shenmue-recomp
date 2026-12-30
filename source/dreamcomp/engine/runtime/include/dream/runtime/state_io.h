// Save states (dreamcomp, 2026-12-26): one object that either writes values into a buffer or reads them back out of one, in the
// same order. Every part of the machine has a `state(StateIo&)` that hands over what it holds; the same function serves both ways,
// so the two can't drift apart. A debugging tool: a port offers it only when its debug keys are on (boot/save_state.h).
//
// Named parts: `part("tmu", [&]{ tmu.state(s); })` writes the name and the length in front. When reading, a part that takes another
// length than it wrote, or another name than is expected, is an error, and nothing after it is read: `error` says which part.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace dream {

class StateIo {
public:
    // Writes into `out`.
    explicit StateIo(std::vector<std::uint8_t>& out) : out_(&out) {}
    // Reads from [data, data + size).
    StateIo(const std::uint8_t* data, std::size_t size) : in_(data), end_(data + size) {}

    bool loading() const noexcept { return out_ == nullptr; }
    bool ok() const noexcept { return error.empty(); }
    std::string error;
    std::string forget;  // testing, when reading: the parts with these names (",name,name,") are gone past, so what they hold is not taken over

    void raw(void* p, std::size_t n) {
        if (out_) {
            const auto* b = static_cast<const std::uint8_t*>(p);
            out_->insert(out_->end(), b, b + n);
        } else if (!ok()) {
        } else if (static_cast<std::size_t>(end_ - in_) < n) {
            error = "part " + name_ + " is too short";
        } else {
            std::memcpy(p, in_, n);
            in_ += n;
        }
    }
    // Plain values, arrays of them, plain structures. No pointers: they mean nothing in another run.
    template <typename T>
    void operator()(T& v) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        raw(&v, sizeof v);
    }
    template <typename T, typename... More>
    void operator()(T& v, More&... more) {
        (*this)(v);
        (*this)(more...);
    }
    template <typename T>
    void list(std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        std::uint32_t n = static_cast<std::uint32_t>(v.size());
        (*this)(n);
        if (loading()) {
            if (!ok() || static_cast<std::size_t>(end_ - in_) / sizeof(T) < n) {
                if (ok())
                    error = "a list in part " + name_ + " is too short";
                return;
            }
            v.resize(n);
        }
        if (n)
            raw(v.data(), n * sizeof(T));
    }
    void text(std::string& v) {
        std::uint32_t n = static_cast<std::uint32_t>(v.size());
        (*this)(n);
        if (loading()) {
            if (!ok() || static_cast<std::size_t>(end_ - in_) < n) {
                if (ok())
                    error = "a text in part " + name_ + " is too short";
                return;
            }
            v.assign(n, ' ');
        }
        if (n)
            raw(v.data(), n);
    }
    // A named part with its length in front.
    template <typename F>
    void part(const char* name, F&& f) {
        if (!ok())
            return;
        std::string n = name;
        text(n);
        std::uint64_t size = 0;
        if (out_) {
            const std::size_t at = out_->size();
            raw(&size, sizeof size);
            f();
            size = out_->size() - at - sizeof size;
            std::memcpy(out_->data() + at, &size, sizeof size);
            return;
        }
        (*this)(size);
        if (ok() && (n != name || static_cast<std::uint64_t>(end_ - in_) < size)) {
            error = "part " + std::string(name) + " expected, " + n + " found";
            return;
        }
        if (!ok())
            return;
        name_ = name;
        const std::uint8_t* const whole = end_;
        const std::uint8_t* const next = in_ + size;
        if (!forget.empty() && forget.find("," + n + ",") != std::string::npos) {
            in_ = next;
            return;
        }
        end_ = next;
        f();
        if (ok() && in_ != next)
            error = "part " + std::string(name) + " has another length in this version";
        end_ = whole;
    }

    // Reading only: goes past a part that this run has no use for.
    void skip_part(const char* name) {
        std::string n;
        std::uint64_t size = 0;
        text(n);
        (*this)(size);
        if (ok() && (n != name || static_cast<std::uint64_t>(end_ - in_) < size))
            error = "part " + std::string(name) + " expected, " + n + " found";
        if (ok())
            in_ += size;
    }

private:
    std::vector<std::uint8_t>* out_ = nullptr;
    const std::uint8_t *in_ = nullptr, *end_ = nullptr;
    std::string name_ = "the beginning";
};

}  // namespace dream
