// What a player has bound to each of the Dreamcast pad's inputs.
//
// Device-independent on purpose, like the rest of this layer: no SDL here, so the model, the
// defaults and the file format are unit-tested on every CI runner. Physical inputs are held as
// portable *names* ("Return", "righttrigger") rather than as SDL's numeric codes, because a
// binding file outlives the SDL version that wrote it and a renumbered enum would silently rebind
// somebody's controls. The SDL layer resolves names to codes once, when the bindings change.
//
// Two devices are bound independently and both are live at once, which is what players expect: the
// keyboard still works with a pad plugged in. The device list in the UI chooses which set you are
// *editing*, not which one is active.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace dream::render {

// The pad's inputs as things a player binds. The stick directions are separate entries because a
// keyboard binds four keys to them while a pad binds one axis; the binding layer is where that
// difference belongs, not the launcher.
enum class PadControl : unsigned {
    A,
    B,
    X,
    Y,
    Start,
    Up,
    Down,
    Left,
    Right,
    LeftTrigger,
    RightTrigger,
    StickUp,
    StickDown,
    StickLeft,
    StickRight,
    Count
};
constexpr unsigned kPadControlCount = static_cast<unsigned>(PadControl::Count);

// For the UI. Upper case because the overlay font is.
const char* pad_control_label(PadControl c);
// For the file. Stable forever once written: changing one silently drops that binding.
const char* pad_control_key(PadControl c);
bool pad_control_from_key(std::string_view key, PadControl& out);

enum class BindSource : unsigned { None, Key, Button, Axis };

struct Binding {
    BindSource source = BindSource::None;
    std::string code;  // SDL's own name for the scancode, button or axis
    int sign = 1;      // which half of an axis; ignored for the others

    bool bound() const noexcept { return source != BindSource::None; }
    bool operator==(const Binding& o) const noexcept {
        return source == o.source && code == o.code &&
               (source != BindSource::Axis || sign == o.sign);
    }
    bool operator!=(const Binding& o) const noexcept { return !(*this == o); }

    // "key:Return", "button:a", "axis:righttrigger+". Empty when unbound.
    std::string text() const;
    static bool parse(std::string_view text, Binding& out);
    // What the UI shows: the code alone, upper-cased, or "--" when unbound.
    std::string label() const;
};

// Two slots per input (dreamcomp), as the N64 recomp frontends have: either one drives the
// control. operator[] is the first slot, which is all the engine's own binding screen edits.
constexpr unsigned kBindingSlots = 2;

struct DeviceBindings {
    std::array<Binding, kPadControlCount> b{};
    std::array<Binding, kPadControlCount> alt{};  // the second slot
    const Binding& operator[](PadControl c) const { return b[static_cast<unsigned>(c)]; }
    Binding& operator[](PadControl c) { return b[static_cast<unsigned>(c)]; }
    const Binding& slot(PadControl c, unsigned s) const {
        return (s == 0 ? b : alt)[static_cast<unsigned>(c)];
    }
    Binding& slot(PadControl c, unsigned s) { return (s == 0 ? b : alt)[static_cast<unsigned>(c)]; }
};

// D-pad from a stick (dreamcomp). x, y: the stick, -1..1 (SDL's sense: +y is down). A radial dead
// zone (`dead`, 0..1 of the stick's travel, measured as the distance from the centre), then eight
// 45-degree directions, so a push that is mostly up is only up. Bits: 1 up, 2 down, 4 left, 8 right.
unsigned dpad_from_stick(float x, float y, float dead);
// The same for a stick that stands for the d-pad from poll to poll (dreamcomp, 2026-12-24): a direction that is on goes off only
// kRelease below the edge where it came on, and gives way to the one beside it only kTurn past the line between the two. Without
// that, a stick held near an edge switches on and off by its own noise.
class StickDpad {
public:
    static constexpr float kRelease = 0.08f;  // of the stick's travel; half the dead zone where that is less
    static constexpr float kTurn = 0.09f;     // of the 45 degrees between two directions: 4 degrees
    unsigned step(float x, float y, float dead);  // bits as above
    void clear() { sector_ = -1; }

private:
    int sector_ = -1;  // the direction that is on; -1: none
};

struct Bindings {
    DeviceBindings keyboard;
    DeviceBindings gamepad;
    // Percent of an axis's travel ignored around the centre. A worn stick steers on its own
    // without one, which reads as a physics bug rather than as a hardware fault.
    int deadzone_percent = 20;
    // Ramp a digital trigger to full over about 150 ms rather than jumping. A keyboard accelerator
    // is otherwise fully down or fully up, which for a driving game is most of why a pad matters.
    bool trigger_ramp = true;

    static Bindings defaults();
    std::string to_text() const;
    // Never fails destructively: an unreadable or partial file leaves the defaults in place for
    // anything it did not set, so a bad file cannot make the game unplayable with no way back.
    // `warnings` collects what was ignored and why.
    static Bindings from_text(std::string_view text, std::string* warnings = nullptr);
};

}  // namespace dream::render
