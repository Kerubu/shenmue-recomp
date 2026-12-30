#include "recomp_menu.h"

#include "dreamcomp/frontend.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // FocusItem

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace dreamcomp::frontend {

namespace {

constexpr float kFade = 0.125f;   // seconds from the game's picture to the dark one, and back
constexpr float kLeave = 0.08f;   // seconds in which the window goes while it stays dark
constexpr float kStand = 0.1f;    // so long at least it stands before it goes again: a button pressed twice in a row makes no single dark picture
constexpr float kAnswer = 0.25f;  // so long the question about a restart has stood before an answer counts: a second press right after the first was meant for the button before
constexpr float kShare = 0.66f;   // the window comes the later part of the way, so that a light place under it, which gets the darkness and the window, goes down as evenly as the rest
constexpr double kLate = 1.0 / 60.0;  // a picture that comes late counts for so many seconds at most: the fade takes longer then, it does not jump
constexpr float kDark = 0.62f;    // how much of the game's light goes

std::uint32_t over(std::uint32_t d, unsigned r, unsigned g, unsigned b, unsigned a) {  // a colour, not premultiplied, over a premultiplied point
    if (a == 0) return d;
    const unsigned ia = 255u - a;
    const auto ch = [&](unsigned s, unsigned below) {
        const unsigned t = s * a + below * ia + 128u;
        return (t + (t >> 8)) >> 8;
    };
    return ch(r, d & 255u) | ch(g, d >> 8 & 255u) << 8 | ch(b, d >> 16 & 255u) << 16 | ch(255u, d >> 24) << 24;
}

// ImGui hands out triangles: corners in window points, each with a colour and a place on the sheet with the letters. Most of them come in pairs that make an upright rectangle of one colour.
class Painter {
public:
    Painter(std::uint32_t* px, int w, int h) : px_(px), w_(w), h_(h) {}

    void draw(const ImDrawData& data) {
        for (const ImDrawList* l : data.CmdLists)
            for (const ImDrawCmd& c : l->CmdBuffer) {
                if (c.UserCallback) continue;
                sheet_ = c.TexRef._TexData;
                cx0_ = std::clamp(static_cast<int>(std::floor(c.ClipRect.x)), 0, w_), cy0_ = std::clamp(static_cast<int>(std::floor(c.ClipRect.y)), 0, h_);
                cx1_ = std::clamp(static_cast<int>(std::ceil(c.ClipRect.z)), 0, w_), cy1_ = std::clamp(static_cast<int>(std::ceil(c.ClipRect.w)), 0, h_);
                if (cx1_ <= cx0_ || cy1_ <= cy0_) continue;
                const ImDrawIdx* const i = l->IdxBuffer.Data + c.IdxOffset;
                const ImDrawVert* const v = l->VtxBuffer.Data + c.VtxOffset;
                for (unsigned n = 0; n + 2 < c.ElemCount; n += 3) {
                    if (n + 5 < c.ElemCount && i[n] == i[n + 3] && i[n + 2] == i[n + 4] && upright(v[i[n]], v[i[n + 1]], v[i[n + 2]], v[i[n + 5]])) {
                        rectangle(v[i[n]], v[i[n + 2]]);
                        n += 3;
                    } else {
                        triangle(v[i[n]], v[i[n + 1]], v[i[n + 2]]);
                    }
                }
            }
    }

private:
    static bool upright(const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c, const ImDrawVert& d) {
        return a.col == b.col && a.col == c.col && a.col == d.col && a.pos.y == b.pos.y && b.pos.x == c.pos.x && c.pos.y == d.pos.y && d.pos.x == a.pos.x && c.pos.x > a.pos.x && c.pos.y > a.pos.y &&
               a.uv.y == b.uv.y && b.uv.x == c.uv.x && c.uv.y == d.uv.y && d.uv.x == a.uv.x;
    }
    // One point of the sheet as red, green, blue, cover.
    std::array<unsigned, 4> point(float u, float v) const {
        if (!sheet_ || !sheet_->Pixels) return {255, 255, 255, 255};
        const int x = std::clamp(static_cast<int>(u * static_cast<float>(sheet_->Width)), 0, sheet_->Width - 1), y = std::clamp(static_cast<int>(v * static_cast<float>(sheet_->Height)), 0, sheet_->Height - 1);
        const unsigned char* const p = sheet_->Pixels + static_cast<std::size_t>(y * sheet_->Width + x) * static_cast<std::size_t>(sheet_->BytesPerPixel);
        if (sheet_->BytesPerPixel == 1) return {255, 255, 255, p[0]};
        return {p[0], p[1], p[2], p[3]};
    }
    void put(std::uint32_t& d, ImU32 c, const std::array<unsigned, 4>& t) const {
        const auto by = [](unsigned a, unsigned b) { return b == 255u ? a : (a * b + 127u) / 255u; };
        d = over(d, by(c & 255u, t[0]), by(c >> 8 & 255u, t[1]), by(c >> 16 & 255u, t[2]), by(c >> 24, t[3]));
    }
    void rectangle(const ImDrawVert& a, const ImDrawVert& c) {
        const int x0 = std::max(cx0_, static_cast<int>(std::ceil(a.pos.x - 0.5f))), x1 = std::min(cx1_, static_cast<int>(std::ceil(c.pos.x - 0.5f)));
        const int y0 = std::max(cy0_, static_cast<int>(std::ceil(a.pos.y - 0.5f))), y1 = std::min(cy1_, static_cast<int>(std::ceil(c.pos.y - 0.5f)));
        if (x1 <= x0 || y1 <= y0) return;
        const bool plain = a.uv.x == c.uv.x && a.uv.y == c.uv.y;
        const auto one = point(a.uv.x, a.uv.y);
        const float du = (c.uv.x - a.uv.x) / (c.pos.x - a.pos.x), dv = (c.uv.y - a.uv.y) / (c.pos.y - a.pos.y);
        for (int y = y0; y < y1; ++y) {
            std::uint32_t* const row = px_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(w_);
            const float v = a.uv.y + (static_cast<float>(y) + 0.5f - a.pos.y) * dv;
            for (int x = x0; x < x1; ++x) put(row[x], a.col, plain ? one : point(a.uv.x + (static_cast<float>(x) + 0.5f - a.pos.x) * du, v));
        }
    }
    void triangle(const ImDrawVert& a, const ImDrawVert& q, const ImDrawVert& r) {
        const auto cross = [](const ImVec2& o, const ImVec2& s, float x, float y) { return (s.x - o.x) * (y - o.y) - (s.y - o.y) * (x - o.x); };
        float area = cross(a.pos, q.pos, r.pos.x, r.pos.y);
        if (area == 0.0f) return;
        const ImDrawVert &b = area > 0.0f ? q : r, &c = area > 0.0f ? r : q;
        area = std::fabs(area);
        const int x0 = std::max(cx0_, static_cast<int>(std::floor(std::min({a.pos.x, b.pos.x, c.pos.x})))), x1 = std::min(cx1_, static_cast<int>(std::ceil(std::max({a.pos.x, b.pos.x, c.pos.x}))));
        const int y0 = std::max(cy0_, static_cast<int>(std::floor(std::min({a.pos.y, b.pos.y, c.pos.y})))), y1 = std::min(cy1_, static_cast<int>(std::ceil(std::max({a.pos.y, b.pos.y, c.pos.y}))));
        const auto edge = [](const ImVec2& o, const ImVec2& s) { return (s.y == o.y && s.x > o.x) || s.y < o.y; };  // an upper or a left one: a point exactly on it belongs to this triangle
        const bool eb = edge(a.pos, b.pos), ec = edge(b.pos, c.pos), ea = edge(c.pos, a.pos), same = a.col == b.col && a.col == c.col;
        for (int y = y0; y < y1; ++y) {
            std::uint32_t* const row = px_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(w_);
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = x0; x < x1; ++x) {
                const float px = static_cast<float>(x) + 0.5f, wc = cross(a.pos, b.pos, px, py), wa = cross(b.pos, c.pos, px, py), wb = cross(c.pos, a.pos, px, py);
                if (wc < 0.0f || wa < 0.0f || wb < 0.0f || (wc == 0.0f && !eb) || (wa == 0.0f && !ec) || (wb == 0.0f && !ea)) continue;
                const float ka = wa / area, kb = wb / area, kc = wc / area;
                ImU32 col = a.col;
                if (!same) {
                    col = 0;
                    for (unsigned s = 0; s < 32; s += 8)
                        col |= static_cast<ImU32>(std::clamp(ka * static_cast<float>(a.col >> s & 255u) + kb * static_cast<float>(b.col >> s & 255u) + kc * static_cast<float>(c.col >> s & 255u) + 0.5f, 0.0f, 255.0f)) << s;
                }
                put(row[x], col, point(ka * a.uv.x + kb * b.uv.x + kc * c.uv.x, ka * a.uv.y + kb * b.uv.y + kc * c.uv.y));
            }
        }
    }

    std::uint32_t* px_;
    int w_, h_, cx0_ = 0, cy0_ = 0, cx1_ = 0, cy1_ = 0;
    const ImTextureData* sheet_ = nullptr;
};

ImGuiKey key_of(SDL_Keycode k) {
    switch (k) {
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_TAB: return ImGuiKey_Tab;
    default: return ImGuiKey_None;
    }
}
ImGuiKey button_of(int b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    default: return ImGuiKey_None;
    }
}

}  // namespace

struct RecompMenu::Impl {
    std::string title;
    std::vector<SettingTab> tabs;
    Host host;
    std::vector<std::vector<std::string>> value, kept;  // what each row shows; what was taken last (at first: what the file holds)
    ImGuiContext* ctx = nullptr;
    bool on = false;
    float dark = 0.0f, window = 0.0f;  // 0 to 1 each
    float stood = 0.0f;                // seconds since it is all there
    // A list that opens or goes, and another tab, come over what stood before in as long as the darkness takes (dreamcomp, 2026-12-30): at once, a light row under a list went dark in one picture.
    std::vector<std::uint32_t> last_px, from_px;  // the picture handed over last; the one that stood when the change came
    bool last_popup = false;
    int last_tab = 0;
    float soft = 1.0f;                            // 0 to 1: how far the new one has come
    double last = -1.0;
    unsigned w = 0, h = 0;
    int again = 0;      // pictures still to be drawn: ImGui takes a few to work an input in
    int tab = 0, go_tab = -1, to_first = -1;  // `to_first`: the page whose first row gets the highlight as soon as it is shown
    bool first = false;
    bool popup = false, busy = false, wants_out = false, light = false;
    bool aside = false, returns = false;  // the window is away for a while; it is on its way back
    enum class Question { none, save, apply } question = Question::none;  // a restart now? Put after Save or after Apply
    float asked = 0.0f;                   // for how many seconds it has stood
    unsigned level = 0;  // how dark the last picture is, 0 to 255
    std::array<bool, 4> stick{};  // left, right, up, down
    int held = 0;       // directions held down: they repeat
    std::string at, kept_help;

    Impl(std::string t, std::vector<SettingTab> r, Host o) : title(std::move(t)), tabs(std::move(r)), host(std::move(o)) {}
    ~Impl() { drop(); }

    void drop() {
        if (ctx) ImGui::DestroyContext(ctx);
        ctx = nullptr;
    }
    static std::string known(const SettingRow& r, std::string s) {  // what the row shows for a line of the file: one of its own values; `without` when there is no line, or a word it does not know
        for (const auto& o : r.same)
            if (s == o.first) { s = o.second; break; }
        const bool is = r.choices.empty() ? !s.empty() : std::any_of(r.choices.begin(), r.choices.end(), [&s](const auto& c) { return c.first == s; });
        return is ? s : r.without;
    }
    void begin() {  // everything anew at each opening, so nothing of the last time is left over (a held key, an open list)
        drop();
        IMGUI_CHECKVERSION();
        ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.BackendPlatformName = "dreamcomp", io.BackendRendererName = "dreamcomp, on the processor";
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.ConfigNavCursorVisibleAlways = true, io.ConfigNavEscapeClearFocusItem = false;
        io.Fonts->TexDesiredFormat = ImTextureFormat_Alpha8;
        io.Fonts->AddFontDefaultVector();
        ImGui::StyleColorsDark();
        w = h = 0, held = 0, stick = {}, popup = busy = wants_out = light = aside = returns = false, question = Question::none, last = -1.0, kept_help.clear();
        value.clear();
        for (const SettingTab& t : tabs) {
            auto& v = value.emplace_back();
            for (const SettingRow& r : t.rows) v.push_back(known(r, host.get ? host.get(r.key) : std::string()));
        }
        kept = value, go_tab = tab, again = 8;
    }
    std::string at_next_start() const {  // the rows that count from the next start only and say something else than this start found
        std::string s;
        for (std::size_t t = 0; t < tabs.size(); ++t)
            for (std::size_t n = 0; n < tabs[t].rows.size(); ++n)
                if (const SettingRow& r = tabs[t].rows[n]; r.next_start && host.started && value[t][n] != known(r, host.started(r.key))) s += r.key + "=" + value[t][n] + ";";
        return s;
    }
    void take(bool stays) {  // Save and Apply; if the question is due, nothing goes out before it has its answer
        if (host.pressed) host.pressed();
        if (host.new_start && host.new_start(at_next_start())) question = stays ? Question::apply : Question::save, asked = 0.0f, again = 8;
        else give(stays, false);
    }
    void give(bool stays, bool restart) {  // what was changed since the last time goes out
        for (std::size_t t = 0; t < tabs.size(); ++t)
            for (std::size_t n = 0; n < tabs[t].rows.size(); ++n)
                if (value[t][n] != kept[t][n] && host.put) host.put(tabs[t].rows[n].key, value[t][n]);
        kept = value;
        if (host.taken) host.taken(stays, restart);
        if (!stays) wants_out = true;
    }
    void answer(bool yes) {
        if (question == Question::none || asked < kAnswer) return;  // too soon: that press was still meant for Save or Apply
        const bool apply = std::exchange(question, Question::none) == Question::apply;
        give(apply && !yes, yes), again = std::max(again, 8);
    }
    void restart_question(float k) {
        constexpr const char* name = "restart";
        if (question != Question::none && !ImGui::IsPopupOpen(name)) ImGui::OpenPopup(name);
        ImGui::SetNextWindowPos({static_cast<float>(w) * 0.5f, static_cast<float>(h) * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
        ImGui::SetNextWindowSize({std::min(static_cast<float>(w) * 0.9f, 420.0f * k), 0.0f});
        ImGui::SetNextWindowBgAlpha(1.0f);
        if (!ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) return;
        ImGui::TextWrapped("Some graphical changes require a restart. Would you like to restart now?");
        ImGui::Dummy({0.0f, 6.0f * k});
        const float wide = 110.0f * k;
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 2.0f * wide - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
        const bool yes = ImGui::Button("Yes", {wide, 0.0f});
        ImGui::SetItemDefaultFocus();
        if (ImGui::IsItemFocused()) at = "restart: Yes";
        ImGui::SameLine();
        const bool no = ImGui::Button("No", {wide, 0.0f});
        if (ImGui::IsItemFocused()) at = "restart: No";
        if (yes || no) answer(yes);
        if (question == Question::none) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    static const std::string& help_of(const SettingRow& r, const std::string& v) {
        for (std::size_t i = 0; i < r.choices.size() && i < r.choice_help.size(); ++i)
            if (r.choices[i].first == v && !r.choice_help[i].empty()) return r.choice_help[i];
        return r.help;
    }
    static std::string words(const SettingRow& r, const std::string& v) {
        for (const auto& c : r.choices)
            if (c.first == v) return c.second;
        return r.choices.empty() ? v : r.choices.front().second;
    }

    void rows(std::size_t t, float k, std::string& help) {
        ImGui::Dummy({0.0f, 4.0f * k});
        for (std::size_t n = 0; n < tabs[t].rows.size(); ++n) {
            const SettingRow& r = tabs[t].rows[n];
            std::string& v = value[t][n];
            ImGui::PushID(r.key.c_str());
            ImGui::SetNextItemWidth(210.0f * k);
            if (r.kind == SettingRow::Kind::tick) {
                bool is = r.choices.size() > 1 && v == r.choices[1].first;
                if (ImGui::Checkbox(r.name.c_str(), &is)) v = r.choices[is ? 1 : 0].first;
            } else if (r.kind == SettingRow::Kind::list) {
                if (ImGui::BeginCombo(r.name.c_str(), words(r, v).c_str(), ImGuiComboFlags_HeightLargest)) {
                    for (const auto& c : r.choices) {
                        const bool is = c.first == v;
                        if (ImGui::Selectable(c.second.c_str(), is)) v = c.first;
                        if (ImGui::IsItemFocused()) help = help_of(r, c.first), at = r.key + "?" + c.first;  // before it is chosen
                        if (is) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            } else {
                int is = std::clamp(std::atoi(v.c_str()), r.from, r.to);
                const std::string form = "%d" + (r.unit == "%" ? std::string("%%") : r.unit);
                bool moved = ImGui::SliderInt(r.name.c_str(), &is, r.from, r.to, form.c_str(), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
                if (ImGui::IsItemFocused() && !ImGui::IsItemActive()) {  // left and right move it at once, by `step`; chosen with A first, by one
                    const auto hit = [](ImGuiKey key, ImGuiKey pad) { return ImGui::IsKeyPressed(key) || ImGui::IsKeyPressed(pad); };
                    const int by = int(hit(ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight)) - int(hit(ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft));
                    if (by) is = std::clamp(is + by * r.step, r.from, r.to), moved = true;
                }
                if (moved) v = std::to_string(is);
            }
            if (ImGui::IsItemFocused()) help = help_of(r, v), at = r.key + "=" + v;
            else if (help.empty() && ImGui::IsItemHovered()) help = help_of(r, v);
            if (n == 0) {
                ImGui::SetItemDefaultFocus();
                if (std::exchange(first, false)) ImGui::FocusItem();  // the page has just been changed: the highlight begins at its top
            }
            if (r.next_start) {
                ImGui::SameLine();
                ImGui::TextDisabled("(from the next start)");
            }
            ImGui::PopID();
        }
        if (!tabs[t].note.empty()) {
            ImGui::Dummy({0.0f, 4.0f * k});
            ImGui::TextUnformatted(tabs[t].note.c_str());
        }
    }

    void frame(float dt, std::vector<std::uint32_t>& px, bool paint) {
        const float k = std::max(0.5f, static_cast<float>(h) / 720.0f);
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        ImGuiStyle& style = ImGui::GetStyle();
        if (io.DisplaySize.x != static_cast<float>(w) || io.DisplaySize.y != static_cast<float>(h)) {
            style = ImGuiStyle();
            ImGui::StyleColorsDark();
            style.Colors[ImGuiCol_ModalWindowDimBg].w = 0.0f;  // the question does not darken the page: ImGui would do that over several pictures of its own
            style.ScaleAllSizes(k);
            style.FontSizeBase = std::round(16.0f * k);
            io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
        }
        style.Alpha = std::max(0.01f, window);
        io.DeltaTime = std::clamp(dt, 1.0f / 240.0f, 0.1f);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({static_cast<float>(w) * 0.5f, static_cast<float>(h) * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
        ImGui::SetNextWindowSize({std::min(static_cast<float>(w) * 0.94f, 620.0f * k), std::min(static_cast<float>(h) * 0.94f, 430.0f * k)});
        bool stays = true;
        std::string help;
        at.clear();
        ImGui::Begin(title.c_str(), &stays, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        const float foot = 3.0f * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() + 6.0f * k;  // the longest sentence takes three lines
        if (ImGui::BeginTabBar("tabs")) {
            const int go = std::exchange(go_tab, -1);
            for (std::size_t t = 0; t < tabs.size(); ++t)
                if (ImGui::BeginTabItem(tabs[t].name.c_str(), nullptr, go == static_cast<int>(t) ? ImGuiTabItemFlags_SetSelected : 0)) {
                    if (tab != static_cast<int>(t)) kept_help.clear();
                    tab = static_cast<int>(t);
                    if (tab == to_first) to_first = -1, first = true;
                    rows(t, k, help);
                    ImGui::EndTabItem();
                }
            ImGui::EndTabBar();
        }
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - foot - ImGui::GetStyle().WindowPadding.y));
        ImGui::Separator();
        const float y = ImGui::GetCursorPosY();
        if (!help.empty()) kept_help = help;  // an open list has the highlight: the sentence of its row stays
        ImGui::TextWrapped("%s", kept_help.c_str());
        ImGui::SetCursorPosY(y + 3.0f * ImGui::GetTextLineHeightWithSpacing());
        const auto button = [this](const char* name) {
            const bool pressed = ImGui::Button(name);
            if (ImGui::IsItemFocused()) at = name;
            return pressed;
        };
        if (button("Save") && !wants_out) take(false);
        ImGui::SameLine();
        if (button("Apply") && !wants_out) take(true);
        ImGui::SameLine();
        if (button("Cancel")) stays = false;
        const float edge = ImGui::GetWindowWidth() - style.WindowPadding.x, wide = ImGui::CalcTextSize("Reset to Defaults").x + 2.0f * style.FramePadding.x;
        if (value != kept) {  // it stands still, in the middle of the room between the buttons
            const float from = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
            ImGui::SameLine((from + edge - wide - ImGui::CalcTextSize("Not applied yet").x) * 0.5f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Not applied yet");
        } else if (!port_version().empty()) {  // at the same place, faint: the version
            const std::string v = "v" + port_version();
            const float from = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
            ImGui::SameLine((from + edge - wide - ImGui::CalcTextSize(v.c_str()).x) * 0.5f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", v.c_str());
        }
        ImGui::SameLine(edge - wide);
        if (button("Reset to Defaults")) {  // of the page that is shown
            const auto t = static_cast<std::size_t>(tab);
            for (std::size_t n = 0; n < tabs[t].rows.size(); ++n) value[t][n] = tabs[t].rows[n].standard;
        }
        restart_question(k);
        ImGui::End();
        popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup), busy = ImGui::IsAnyItemActive();
        ImGui::Render();
        if (!stays) wants_out = true;
        const ImDrawData* const d = ImGui::GetDrawData();
        if (d->Textures)
            for (ImTextureData* t : *d->Textures) {  // the letters' sheet stays where ImGui keeps it: Painter reads it there
                if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
                    t->SetTexID(static_cast<ImTextureID>(static_cast<std::uintptr_t>(t->UniqueID) + 1u));
                    t->SetStatus(ImTextureStatus_OK);
                } else if (t->Status == ImTextureStatus_WantDestroy) {
                    t->SetTexID(ImTextureID_Invalid);
                    t->SetStatus(ImTextureStatus_Destroyed);
                }
            }
        if (!paint) return;
        level = static_cast<unsigned>(std::lround(255.0f * kDark * dark));
        px.assign(static_cast<std::size_t>(w) * h, level << 24);
        if (window > 0.0f) Painter(px.data(), static_cast<int>(w), static_cast<int>(h)).draw(*d);
    }

    void nav(ImGuiKey key, bool down) {
        if (key == ImGuiKey_None || !ctx) return;
        ImGui::SetCurrentContext(ctx);
        ImGui::GetIO().AddKeyEvent(key, down);
        again = std::max(again, 8);
    }
    void next_tab(int by) {  // LB and RB, Q and E
        const int n = static_cast<int>(tabs.size());
        if (n > 1 && !popup) go_tab = to_first = (tab + by + n) % n, again = std::max(again, 8);
    }
    void back() {  // B, Escape: out of an open list or a slider first, then out of the menu
        if (question != Question::none) answer(false);
        else if (popup || busy) nav(ImGuiKey_Escape, true), nav(ImGuiKey_Escape, false);
        else wants_out = true;
    }
};

RecompMenu::RecompMenu(std::string title, std::vector<SettingTab> tabs, Host host) : impl_(new Impl(std::move(title), std::move(tabs), std::move(host))) {}
RecompMenu::~RecompMenu() = default;

void RecompMenu::open() {
    impl_->begin();
    impl_->on = true;
}
void RecompMenu::close() { impl_->on = false; }
bool RecompMenu::open_now() const { return impl_->on; }
bool RecompMenu::showing() const { return impl_->on || impl_->dark > 0.0f || impl_->window > 0.0f; }
float RecompMenu::dark() const { return impl_->dark; }
unsigned RecompMenu::dark_now() const { return impl_->level; }
bool RecompMenu::window_gone() const { return (!impl_->on || impl_->aside) && impl_->window <= 0.0f; }
void RecompMenu::lift() { impl_->light = true; }
void RecompMenu::step_aside(bool away) {
    impl_->returns = impl_->aside && !away;
    impl_->aside = away;
    impl_->again = 8;
}
std::string RecompMenu::where() const { return impl_->at; }

void RecompMenu::event(const SDL_Event& ev, const Mouse& mouse) {
    Impl& m = *impl_;
    if (!m.on || m.wants_out || !m.ctx) return;
    ImGui::SetCurrentContext(m.ctx);
    ImGuiIO& io = ImGui::GetIO();
    const auto direction = [&m](ImGuiKey key, bool down) {
        m.held = std::max(0, m.held + (down ? 1 : -1));
        m.nav(key, down);
    };
    if (m.aside && (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_WHEEL)) return;  // unseen; what is let go counts
    switch (ev.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.repeat) return;  // ImGui repeats by itself
        const bool down = ev.type == SDL_EVENT_KEY_DOWN;
        if (ev.key.key == SDLK_ESCAPE || ev.key.key == SDLK_BACKSPACE) {
            if (down) m.back();
        } else if (const ImGuiKey key = key_of(ev.key.key); key >= ImGuiKey_LeftArrow && key <= ImGuiKey_DownArrow) {
            direction(key, down);
        } else if (ev.key.key == SDLK_Q || ev.key.key == SDLK_E) {
            if (down) m.next_tab(ev.key.key == SDLK_E ? 1 : -1);
        } else {
            m.nav(key, down);
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const int b = ev.gbutton.button;
        if (b == SDL_GAMEPAD_BUTTON_EAST) {
            if (down) m.back();
        } else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
            if (down) m.next_tab(b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER ? 1 : -1);
        } else if (b == SDL_GAMEPAD_BUTTON_START) {  // Save, from wherever the highlight is
            if (down && !m.popup && !m.busy && m.question == Impl::Question::none) m.take(false);
        } else if (const ImGuiKey key = button_of(b); key == ImGuiKey_GamepadFaceDown) {
            m.nav(key, down);
        } else if (key != ImGuiKey_None) {
            direction(key, down);
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {  // the left stick as a direction pad
        const bool side = ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
        if (!side && ev.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) return;
        for (const int d : {0, 1}) {
            bool& is = m.stick[static_cast<std::size_t>((side ? 0 : 2) + d)];
            const int out = d ? ev.gaxis.value : -ev.gaxis.value;
            const bool now = out > (is ? 12000 : 18000);
            if (now == is || (now && m.aside)) continue;
            is = now;
            direction(side ? (d ? ImGuiKey_GamepadDpadRight : ImGuiKey_GamepadDpadLeft) : (d ? ImGuiKey_GamepadDpadDown : ImGuiKey_GamepadDpadUp), now);
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        float x = 0, y = 0;
        if (mouse && mouse(ev.motion.x, ev.motion.y, ev.motion.windowID, x, y)) io.AddMousePosEvent(x, y);
        m.again = std::max(m.again, 3);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ev.button.button == SDL_BUTTON_LEFT) io.AddMouseButtonEvent(0, ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        m.again = std::max(m.again, 8);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        io.AddMouseWheelEvent(ev.wheel.x, ev.wheel.y);
        m.again = std::max(m.again, 8);
        break;
    default:
        break;
    }
}

bool RecompMenu::draw(unsigned w, unsigned h, double now, std::vector<std::uint32_t>& px) {
    Impl& m = *impl_;
    if (!m.ctx || !showing() || w == 0 || h == 0) return false;
    const float dt = m.last < 0.0 ? 0.0f : static_cast<float>(std::clamp(now - m.last, 0.0, kLate));
    static const float fade = [] {  // testing: another length of the fade
        const char* const e = std::getenv("DREAM_TEST_MENU_FADE");
        const float s = e ? static_cast<float>(std::atof(e)) : 0.0f;
        return s > 0.0f ? s : kFade;
    }();
    m.last = now;
    m.stood = m.on && m.dark >= 1.0f ? m.stood + dt : 0.0f;
    if (m.question != Impl::Question::none) m.asked += dt;
    if (m.wants_out && (!m.on || m.stood >= kStand)) m.wants_out = m.on = false;
    const float was = m.dark, wag = m.window;
    if (m.on) {
        m.dark = std::min(1.0f, m.dark + dt / fade);
        const float whole = (1.0f - kShare) * m.dark / (1.0f - kShare * m.dark);
        m.window = m.aside ? std::max(0.0f, m.window - dt / kLeave) : m.returns ? std::min(whole, m.window + dt / fade) : whole;
        if (m.window >= whole) m.returns = false;
    } else {
        m.window = std::max(0.0f, m.window - dt / kLeave);
        if (m.window <= 0.0f && m.light) m.dark = std::max(0.0f, m.dark - dt / fade);
    }
    const bool size = w != m.w || h != m.h;
    m.w = w, m.h = h;
    if (m.held > 0) m.again = std::max(m.again, 2);
    if (m.dark == was && m.window == wag && !size && m.again <= 0 && m.soft >= 1.0f) return false;
    // A list that opens, or a highlight that moves, takes ImGui a few frames: they go into one picture, so that none is shown half done.
    for (int n = std::min(m.again, 4); n > 1; --n) --m.again, m.frame(0.001f, px, false);
    if (m.again > 0) --m.again;
    m.frame(dt, px, true);
    const bool other = std::exchange(m.last_popup, m.popup) != m.popup || std::exchange(m.last_tab, m.tab) != m.tab;
    if (size || m.last_px.size() != px.size()) m.soft = 1.0f;
    else if (other) m.soft = 0.0f, m.from_px = m.last_px;
    if (m.soft < 1.0f) {
        m.soft = std::min(1.0f, m.soft + dt / fade);
        const std::uint32_t b = static_cast<std::uint32_t>(std::lround(256.0f * m.soft)), a = 256u - b;
        for (std::size_t i = 0; i < px.size(); ++i)
            if (const std::uint32_t x = m.from_px[i], y = px[i]; x != y)
                px[i] = ((((x & 0xFF00FFu) * a + (y & 0xFF00FFu) * b) >> 8) & 0xFF00FFu) | ((((x >> 8) & 0xFF00FFu) * a + ((y >> 8) & 0xFF00FFu) * b) & 0xFF00FF00u);
    }
    m.last_px = px;
    return true;
}

}  // namespace dreamcomp::frontend
