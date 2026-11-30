// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include <SDL3/SDL.h>
#include <charconv>
#include <format>
#include <iostream>
#include <optional>
#include <stdexcept>

using namespace mkit;
namespace {
void check(bool ok)
{
    if (!ok)
        throw std::runtime_error(SDL_GetError());
}
struct Player
{
    SDL_Window *window{};
    SDL_Renderer *renderer{};
    SDL_Texture *texture{};
    SDL_AudioStream *stream{};
    SDL_Gamepad *pad{};
    ~Player()
    {
        SDL_CloseGamepad(pad);
        SDL_DestroyAudioStream(stream);
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
    }
};
std::optional<Button> key(SDL_Scancode sc)
{
    switch (sc) {
    case SDL_SCANCODE_UP:
        return Button::Up;
    case SDL_SCANCODE_DOWN:
        return Button::Down;
    case SDL_SCANCODE_LEFT:
        return Button::Left;
    case SDL_SCANCODE_RIGHT:
        return Button::Right;
    case SDL_SCANCODE_Z:
        return Button::A;
    case SDL_SCANCODE_X:
        return Button::B;
    case SDL_SCANCODE_C:
        return Button::C;
    case SDL_SCANCODE_RETURN:
        return Button::Start;
    default:
        return {};
    }
}
std::optional<Button> padButton(unsigned button)
{
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        return Button::Up;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        return Button::Down;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
        return Button::Left;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
        return Button::Right;
    case SDL_GAMEPAD_BUTTON_WEST:
        return Button::A;
    case SDL_GAMEPAD_BUTTON_SOUTH:
        return Button::B;
    case SDL_GAMEPAD_BUTTON_EAST:
        return Button::C;
    case SDL_GAMEPAD_BUTTON_START:
        return Button::Start;
    default:
        return {};
    }
}
} // namespace
int main(int argc, char **argv)
{
    try {
        if (argc < 2 || std::string_view(argv[1]) == "--help") {
            std::cout << "mkit-sdl ROM [--frames N]\nArrows, Z/X/C and Enter control the pad. "
                         "Space pauses, F10 steps, F5 resets, Esc quits.\n";
            return argc < 2;
        }
        unsigned limit = 0;
        if (argc != 2) {
            if (argc != 4 || std::string_view(argv[2]) != "--frames")
                throw std::invalid_argument("Expected --frames N");
            std::string_view n(argv[3]);
            auto [end, ec] = std::from_chars(n.begin(), n.end(), limit);
            if (!limit || end != n.end() || ec != std::errc{})
                throw std::invalid_argument("Expected a positive frame count");
        }
        const std::filesystem::path path(argv[1]);
        MegaDrive md(path);
        Player p;
        check(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
        auto title = "MKit — " + path.filename().string();
        check(SDL_CreateWindowAndRenderer(title.c_str(), 960, 720, SDL_WINDOW_RESIZABLE, &p.window,
                                          &p.renderer));
        check(SDL_SetRenderLogicalPresentation(p.renderer, 320, 240,
                                               SDL_LOGICAL_PRESENTATION_LETTERBOX));
        p.texture = SDL_CreateTexture(p.renderer, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, 320, 240);
        check(p.texture);
        check(SDL_SetTextureScaleMode(p.texture, SDL_SCALEMODE_NEAREST));
        SDL_AudioSpec spec{ SDL_AUDIO_S16, 2, int(md.sampleRate()) };
        if (SDL_InitSubSystem(SDL_INIT_AUDIO))
            p.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr,
                                                 nullptr);
        if (p.stream)
            check(SDL_ResumeAudioStreamDevice(p.stream));
        else
            std::cerr << "Audio unavailable: " << SDL_GetError() << '\n';
        bool paused = false, quit = false;
        unsigned keyboard = 0, gamepad = 0;
        auto update = [&](std::optional<Button> b, bool down, unsigned &source) {
            if (!b)
                return;
            unsigned bit = 1u << unsigned(*b);
            source = down ? source | bit : source & ~bit;
            md.setButton(*b, (keyboard | gamepad) & bit);
        };
        auto clear = [&](unsigned &source) {
            for (unsigned i = 0; i < 8; ++i)
                update(Button(i), false, source);
        };
        const uint64_t period = uint64_t(1e9 / md.frameRate());
        uint64_t next = SDL_GetTicksNS();
        auto event = [&](const SDL_Event &e) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
                quit = true;
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!p.pad)
                    p.pad = SDL_OpenGamepad(e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (p.pad && SDL_GetGamepadID(p.pad) == e.gdevice.which) {
                    SDL_CloseGamepad(p.pad);
                    p.pad = nullptr;
                    clear(gamepad);
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP:
                if (p.pad && SDL_GetGamepadID(p.pad) == e.gbutton.which)
                    update(padButton(e.gbutton.button), e.gbutton.down, gamepad);
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                clear(keyboard);
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                if (e.key.repeat)
                    break;
                update(key(e.key.scancode), e.key.down, keyboard);
                if (!e.key.down)
                    break;
                switch (e.key.scancode) {
                case SDL_SCANCODE_ESCAPE:
                    quit = true;
                    break;
                case SDL_SCANCODE_SPACE:
                    paused = !paused;
                    break;
                case SDL_SCANCODE_F5:
                    md.reset();
                    clear(keyboard);
                    clear(gamepad);
                    break;
                case SDL_SCANCODE_F10:
                    paused = true;
                    md.step();
                    break;
                default:
                    return;
                }
                if (p.stream)
                    SDL_ClearAudioStream(p.stream);
                SDL_SetWindowTitle(
                        p.window,
                        paused ? std::format("{} — paused, PC ${:06x}", title, md.registers().pc)
                                         .c_str()
                               : title.c_str());
                next = SDL_GetTicksNS();
                break;
            }
        };
        while (!quit) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                event(e);
            if (quit)
                break;
            if (!paused) {
                md.runFrame();
                auto pcm = md.audio();
                if (p.stream && SDL_GetAudioStreamQueued(p.stream) < spec.freq * 4 / 8)
                    check(SDL_PutAudioStreamData(p.stream, pcm.data(), int(pcm.size_bytes())));
            }
            SDL_Rect src{ 0, 0, int(md.width()), int(md.height()) };
            check(SDL_UpdateTexture(p.texture, &src, md.pixels().data(),
                                    320 * int(sizeof(uint32_t))));
            SDL_FRect crop{ 0, 0, float(src.w), float(src.h) };
            check(SDL_RenderClear(p.renderer));
            check(SDL_RenderTexture(p.renderer, p.texture, &crop, nullptr));
            check(SDL_RenderPresent(p.renderer));
            if (limit && md.frames() >= limit)
                break;
            if (paused) {
                if (SDL_WaitEvent(&e))
                    event(e);
            } else {
                next += period;
                auto now = SDL_GetTicksNS();
                if (now < next)
                    SDL_DelayNS(next - now);
                else if (now - next > period)
                    next = now;
            }
        }
    } catch (const std::exception &e) {
        std::cerr << "mkit-sdl: " << e.what() << '\n';
        return 1;
    }
}
