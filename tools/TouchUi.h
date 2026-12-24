// SPDX-License-Identifier: GPL-3.0-or-later
// Touch overlay for mkit-sdl: a virtual pad, a menu button and a menu.
// Only compiled into touch builds (Android, or MKIT_SDL_TOUCH_UI).
#pragma once
#include "mkit/MegaDrive.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <string>

namespace mkit {
enum class MenuAction { InsertCartridge, SaveSnapshot, LoadSnapshot, CycleFilter, Exit };

class TouchUi
{
public:
    explicit TouchUi(SDL_Renderer *renderer) : renderer_(renderer) {
        int cnt = 0;
        auto touchDevices = SDL_GetTouchDevices(&cnt);
        for (int i = 0; i < cnt; ++i) {
            if (touchDevices[i] != SDL_MOUSE_TOUCHID && touchDevices[i] != SDL_PEN_TOUCHID
                && SDL_GetTouchDeviceType(touchDevices[i]) == SDL_TOUCH_DEVICE_DIRECT)
                ++touchDevices_;
        }
        SDL_free(touchDevices);
    }

    // The virtual pad is hidden, and its touches ignored, while a controller is connected.
    void setGamepadConnected(bool connected)
    {
        gamepad_ = connected;
        fingers_.clear();
    }
    void setCartridgeLoaded(bool loaded)
    {
        loaded_ = loaded;
        if (!enabled(selected_))
            selected_ = 0;
    }
    bool menuOpen() const
    {
        return menu_;
    }
    void setMenuOpen(bool open)
    {
        if (menu_ == open)
            return;
        menu_ = open;
        pressed_.reset();
        fingers_.clear();
        ignored_.clear();
        selected_ = 0;
    }
    // Adds a "Filter: <label>" entry to the menu. Activating it returns CycleFilter and leaves
    // the menu open, so the caller sets the new label.
    void setFilter(std::string label)
    {
        filter_ = std::move(label);
    }
    void notify(std::string text)
    {
        text_ = std::move(text);
        textUntil_ = SDL_GetTicks() + 3000;
    }
    bool animating() const
    {
        return !text_.empty() && SDL_GetTicks() < textUntil_;
    }

    // Pressed pad buttons as a mask of 1 << Button.
    unsigned buttons()
    {
        refresh();
        if (gamepad_ || menu_)
            return 0;
        unsigned mask = 0;
        for (auto &[id, at] : fingers_) {
            auto [x, y] = at;
            float dx = x - dpad_.x, dy = y - dpad_.y;
            if (std::hypot(dx, dy) <= dpad_.radius * 1.15f && std::hypot(dx, dy) > dpad_.radius * 0.12f) {
                float ax = dx / dpad_.radius, ay = dy / dpad_.radius;
                if (ay < -0.38f)
                    mask |= bit(Button::Up);
                if (ay > 0.38f)
                    mask |= bit(Button::Down);
                if (ax < -0.38f)
                    mask |= bit(Button::Left);
                if (ax > 0.38f)
                    mask |= bit(Button::Right);
            }
            if (auto b = faceButtonAt(x, y))
                mask |= bit(*b);
        }
        return mask;
    }

    std::optional<MenuAction> finger(const SDL_TouchFingerEvent &e, SDL_EventType type)
    {
        refresh();
        const float x = e.x * w_, y = e.y * h_;
        const auto id = e.fingerID;
        switch (type) {
        case SDL_EVENT_FINGER_DOWN:
            if (inside(menuButton_, x, y)) {
                setMenuOpen(!menu_);
                ignored_.insert(id);
            } else if (menu_) {
                pressed_ = itemAt(x, y);
                ignored_.insert(id);
            } else if (!gamepad_) {
                fingers_[id] = { x, y };
            }
            break;
        case SDL_EVENT_FINGER_MOTION:
            if (menu_) {
                if (pressed_)
                    pressed_ = itemAt(x, y);
            } else if (fingers_.contains(id)) {
                fingers_[id] = { x, y };
            }
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            fingers_.erase(id);
            if (ignored_.erase(id) && menu_ && type == SDL_EVENT_FINGER_UP) {
                auto item = itemAt(x, y);
                bool tapped = pressed_ && item == pressed_;
                bool outside = !pressed_ && !item && !inside(menuButton_, x, y)
                        && !inside(panel_, x, y);
                pressed_.reset();
                if (tapped && enabled(*item))
                    return activate(*item);
                if (outside)
                    setMenuOpen(false);
            } else if (type == SDL_EVENT_FINGER_CANCELED) {
                pressed_.reset();
            }
            break;
        default:
            break;
        }
        return {};
    }

    // Keyboard and controller navigation of the menu.
    std::optional<MenuAction> navigate(int direction)
    {
        for (int i = 0; i < count(); ++i) {
            selected_ = (selected_ + direction + count()) % count();
            if (enabled(selected_))
                break;
        }
        return {};
    }
    std::optional<MenuAction> confirm()
    {
        return enabled(selected_) ? activate(selected_) : std::nullopt;
    }

    void draw()
    {
        refresh();
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        if (!gamepad_ && !menu_ && touchDevices_)
            drawPad();

        if (touchDevices_)
            drawMenuButton();

        if (menu_)
            drawMenu();

        if (animating())
            text(text_, w_ / 2, safe_.y + u_ * 0.03f, u_ * 0.03f, { 1, 1, 1, 1 }, true, true);
    }
    // Printed in the middle of the game area when no cartridge is loaded.
    void drawHint(const std::string &hint, const SDL_FRect &area)
    {
        refresh();
        text(hint, area.x + area.w / 2, area.y + area.h / 2, u_ * 0.024f, { 0.7f, 0.7f, 0.7f, 1 },
             true, false);
    }
    // The 4:3 picture: on top in portrait, with the pad beneath it. In landscape it is centered,
    // or moved left until there is a gap before the A, B, C and Start buttons.
    SDL_FRect gameArea()
    {
        refresh();
        float width = std::min(safe_.w, safe_.h * 4 / 3), height = width * 3 / 4;
        float x = safe_.x + (safe_.w - width) / 2;
        float y = safe_.y;
        if (!gamepad_ && touchDevices_) {
            if (w_ >= h_) {
                y += (safe_.h - height) / 2;
                const float buttonsLeft = face_[0].x - face_[0].radius;
                x = std::max(safe_.x, std::min(x, buttonsLeft - face_[0].radius * 0.8f - width));
            }
        }
        return { x, y, width, height };
    }

private:
    struct Circle
    {
        float x{}, y{}, radius{};
    };
    static constexpr unsigned bit(Button b)
    {
        return 1u << unsigned(b);
    }

    int count() const
    {
        return filter_ ? 5 : 4;
    }
    MenuAction actionAt(int item) const
    {
        return item < 3 ? MenuAction(item) : filter_ && item == 3 ? MenuAction::CycleFilter
                                                                  : MenuAction::Exit;
    }
    std::string labelAt(int item) const
    {
        switch (actionAt(item)) {
        case MenuAction::InsertCartridge:
            return "Insert Cartridge";
        case MenuAction::SaveSnapshot:
            return "Save Snapshot";
        case MenuAction::LoadSnapshot:
            return "Load Snapshot";
        case MenuAction::CycleFilter:
            return "Filter: " + *filter_;
        case MenuAction::Exit:
            break;
        }
        return "Exit";
    }
    bool enabled(int item) const
    {
        auto action = actionAt(item);
        return loaded_ || (action != MenuAction::SaveSnapshot && action != MenuAction::LoadSnapshot);
    }
    std::optional<MenuAction> activate(int item)
    {
        auto action = actionAt(item);
        if (action != MenuAction::CycleFilter)
            setMenuOpen(false);
        return action;
    }
    static bool inside(const SDL_FRect &r, float x, float y)
    {
        return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    }
    std::optional<int> itemAt(float x, float y) const
    {
        for (int i = 0; i < count(); ++i)
            if (inside(item(i), x, y))
                return i;
        return {};
    }
    std::optional<Button> faceButtonAt(float x, float y) const
    {
        constexpr std::array<Button, 3> order{ Button::A, Button::B, Button::C };
        std::optional<Button> best;
        float distance = face_[0].radius * 1.3f;
        for (unsigned i = 0; i < 3; ++i) {
            float d = std::hypot(x - face_[i].x, y - face_[i].y);
            if (d < distance) {
                distance = d;
                best = order[i];
            }
        }
        if (inside(start_, x, y))
            best = Button::Start;
        return best;
    }
    SDL_FRect item(int i) const
    {
        return { panel_.x, panel_.y + float(i) * (itemHeight_ + gap_), panel_.w, itemHeight_ };
    }

    // All geometry is in render output pixels and follows the window size and safe area.
    void refresh()
    {
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(renderer_, &w, &h);
        SDL_Rect safe{ 0, 0, w, h };
        if (!SDL_GetRenderSafeArea(renderer_, &safe) || safe.w <= 0 || safe.h <= 0)
            safe = { 0, 0, w, h };
        w_ = float(w);
        h_ = float(h);
        safe_ = { float(safe.x), float(safe.y), float(safe.w), float(safe.h) };
        u_ = std::min(safe_.w, safe_.h);
        const float margin = u_ * 0.04f, rb = u_ * 0.07f;
        const float left = safe_.x + margin, right = safe_.x + safe_.w - margin,
                    bottom = safe_.y + safe_.h - margin;

        // Directions: bottom left corner.
        dpad_ = { left + u_ * 0.18f, bottom - u_ * 0.18f, u_ * 0.18f };
        // A, B and C rise to the right, as on the Mega Drive pad. Start sits above, between A and B.
        face_[2] = { right - rb, bottom - rb - 1.6f * rb, rb };
        face_[1] = { right - rb - 2.4f * rb, bottom - rb - 0.8f * rb, rb };
        face_[0] = { right - rb - 4.8f * rb, bottom - rb, rb };
        start_ = { face_[0].x - 0.3f * rb, face_[0].y - 3.75f * rb, 3 * rb, 1.1f * rb };

        const float size = u_ * 0.075f;
        menuButton_ = { safe_.x + safe_.w - margin - size, safe_.y + margin, size, size };
        itemHeight_ = u_ * 0.12f;
        gap_ = u_ * 0.03f;
        const float panelWidth = std::min(safe_.w * 0.8f, u_ * 1.1f);
        const float panelHeight = float(count()) * itemHeight_ + float(count() - 1) * gap_;
        panel_ = { safe_.x + (safe_.w - panelWidth) / 2, safe_.y + (safe_.h - panelHeight) / 2,
                   panelWidth, panelHeight };
    }

    void fill(const SDL_FRect &r, SDL_FColor c)
    {
        SDL_SetRenderDrawColorFloat(renderer_, c.r, c.g, c.b, c.a);
        SDL_RenderFillRect(renderer_, &r);
    }
    void disc(float cx, float cy, float radius, SDL_FColor c)
    {
        constexpr int segments = 32;
        std::array<SDL_Vertex, segments + 1> vertices;
        std::array<int, segments * 3> indices;
        vertices[0] = { { cx, cy }, c, {} };
        for (int i = 0; i < segments; ++i) {
            float a = 2 * std::numbers::pi_v<float> * float(i) / segments;
            vertices[i + 1] = { { cx + radius * std::cos(a), cy + radius * std::sin(a) }, c, {} };
            indices[i * 3] = 0;
            indices[i * 3 + 1] = i + 1;
            indices[i * 3 + 2] = (i + 1) % segments + 1;
        }
        SDL_RenderGeometry(renderer_, nullptr, vertices.data(), int(vertices.size()),
                           indices.data(), int(indices.size()));
    }
    // Text is the 8x8 debug font scaled so a glyph is `height` pixels tall.
    void text(const std::string &s, float x, float y, float height, SDL_FColor c, bool centerX,
              bool top)
    {
        const float scale = std::max(1.f, height / SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE);
        const float width = float(s.size()) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * scale;
        if (centerX)
            x -= width / 2;
        if (!top)
            y -= SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * scale / 2;
        SDL_SetRenderScale(renderer_, scale, scale);
        SDL_SetRenderDrawColorFloat(renderer_, c.r, c.g, c.b, c.a);
        SDL_RenderDebugText(renderer_, x / scale, y / scale, s.c_str());
        SDL_SetRenderScale(renderer_, 1, 1);
    }
    bool down(Button b)
    {
        return pressedMask_ & bit(b);
    }

    void drawPad()
    {
        pressedMask_ = buttons();
        const SDL_FColor idle{ 1, 1, 1, 0.22f }, active{ 1, 1, 1, 0.55f };
        const float arm = dpad_.radius * 0.66f, half = arm / 2;
        fill({ dpad_.x - dpad_.radius, dpad_.y - half, 2 * dpad_.radius, arm }, idle);
        fill({ dpad_.x - half, dpad_.y - dpad_.radius, arm, 2 * dpad_.radius }, idle);
        if (down(Button::Up))
            fill({ dpad_.x - half, dpad_.y - dpad_.radius, arm, dpad_.radius - half }, active);
        if (down(Button::Down))
            fill({ dpad_.x - half, dpad_.y + half, arm, dpad_.radius - half }, active);
        if (down(Button::Left))
            fill({ dpad_.x - dpad_.radius, dpad_.y - half, dpad_.radius - half, arm }, active);
        if (down(Button::Right))
            fill({ dpad_.x + half, dpad_.y - half, dpad_.radius - half, arm }, active);

        constexpr std::array<Button, 3> order{ Button::A, Button::B, Button::C };
        constexpr std::array<const char *, 3> names{ "A", "B", "C" };
        for (unsigned i = 0; i < 3; ++i) {
            disc(face_[i].x, face_[i].y, face_[i].radius, down(order[i]) ? active : idle);
            text(names[i], face_[i].x, face_[i].y, face_[i].radius * 0.8f, { 1, 1, 1, 0.9f }, true,
                 false);
        }
        fill(start_, down(Button::Start) ? active : idle);
        text("START", start_.x + start_.w / 2, start_.y + start_.h / 2, start_.h * 0.5f,
             { 1, 1, 1, 0.9f }, true, false);
    }
    void drawMenuButton()
    {
        fill(menuButton_, { 0, 0, 0, 0.35f });
        const float bar = menuButton_.h * 0.12f, pad = menuButton_.w * 0.2f;
        for (int i = 0; i < 3; ++i)
            fill({ menuButton_.x + pad,
                   menuButton_.y + menuButton_.h * (0.28f + 0.22f * float(i)) - bar / 2,
                   menuButton_.w - 2 * pad, bar },
                 { 1, 1, 1, menu_ ? 0.95f : 0.6f });
    }
    void drawMenu()
    {
        fill({ 0, 0, w_, h_ }, { 0, 0, 0, 0.6f });
        // One text size for every entry, small enough for the longest label to fit.
        std::size_t longest = 1;
        for (int i = 0; i < count(); ++i)
            longest = std::max(longest, labelAt(i).size());
        const float height = std::min(itemHeight_ * 0.4f, panel_.w * 0.92f / float(longest));
        for (int i = 0; i < count(); ++i) {
            auto r = item(i);
            bool on = enabled(i);
            bool hot = pressed_ == i || (!pressed_ && selected_ == i);
            fill(r, hot && on ? SDL_FColor{ 0.25f, 0.45f, 0.9f, 1 }
                              : SDL_FColor{ 0.15f, 0.17f, 0.22f, 1 });
            text(labelAt(i), r.x + r.w / 2, r.y + r.h / 2, height,
                 on ? SDL_FColor{ 1, 1, 1, 1 } : SDL_FColor{ 1, 1, 1, 0.3f }, true, false);
        }
    }

    SDL_Renderer *renderer_;
    bool gamepad_{}, loaded_{}, menu_{};
    int touchDevices_{};
    std::optional<std::string> filter_;
    int selected_{};
    std::optional<int> pressed_;
    std::map<SDL_FingerID, std::pair<float, float>> fingers_;
    std::set<SDL_FingerID> ignored_;
    unsigned pressedMask_{};
    std::string text_;
    Uint64 textUntil_{};
    float w_{}, h_{}, u_{}, itemHeight_{}, gap_{};
    SDL_FRect safe_{}, menuButton_{}, start_{}, panel_{};
    Circle dpad_{};
    std::array<Circle, 3> face_{};
};
} // namespace mkit
