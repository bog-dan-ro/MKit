// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <SDL3/SDL_main.h>
#endif
#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "TouchUi.h"

#ifdef MKIT_VIDEO_FILTERS
#include <zxkit/video/VideoFilters.h>
#endif

using namespace mkit;
namespace {
// Cartridges may come wrapped in a copier header or a ZIP, and snapshots are far smaller.
constexpr size_t fileLimit = cartridgeFileLimit;
void check(bool ok)
{
    if (!ok)
        throw std::runtime_error(SDL_GetError());
}
// Files picked with the system dialog may be content:// URIs on Android, which SDL_IOFromFile
// opens through the Storage Access Framework.
std::vector<uint8_t> readFile(const std::string &path)
{
    std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> io(SDL_IOFromFile(path.c_str(), "rb"),
                                                             SDL_CloseIO);
    if (!io)
        throw std::runtime_error(SDL_GetError());
    std::vector<uint8_t> bytes;
    std::array<uint8_t, 65536> chunk;
    for (;;) {
        size_t n = SDL_ReadIO(io.get(), chunk.data(), chunk.size());
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + n);
        if (bytes.size() > fileLimit)
            throw std::runtime_error("The file is larger than 8 MiB");
        if (n < chunk.size()) {
            if (SDL_GetIOStatus(io.get()) != SDL_IO_STATUS_EOF)
                throw std::runtime_error(SDL_GetError());
            return bytes;
        }
    }
}
void writeFile(const std::string &path, std::span<const uint8_t> bytes)
{
    std::unique_ptr<SDL_IOStream, void (*)(SDL_IOStream *)> io(
            SDL_IOFromFile(path.c_str(), "wb"), [](SDL_IOStream *s) { SDL_CloseIO(s); });
    if (!io)
        throw std::runtime_error(SDL_GetError());
    if (SDL_WriteIO(io.get(), bytes.data(), bytes.size()) != bytes.size())
        throw std::runtime_error(SDL_GetError());
    if (!SDL_FlushIO(io.get()))
        throw std::runtime_error(SDL_GetError());
}
enum class Dialog { Cartridge, SaveSnapshot, LoadSnapshot };
struct DialogResult
{
    Dialog dialog;
    std::string path, error;
};
Uint32 dialogEvent;
// May run on any thread (on Android, the UI thread): hand the result to the main loop.
void SDLCALL dialogDone(void *userdata, const char *const *files, int)
{
    auto *result = new DialogResult{ Dialog(reinterpret_cast<intptr_t>(userdata)), {}, {} };
    if (!files)
        result->error = SDL_GetError();
    else if (*files)
        result->path = *files;
    SDL_Event e{};
    e.type = dialogEvent;
    e.user.data1 = result;
    if (!SDL_PushEvent(&e))
        delete result;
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
#ifdef MKIT_VIDEO_FILTERS
// The screen filters a tap (or F) steps through. The first entry is the plain GPU image.
struct FilterPreset
{
    std::string label;
    std::vector<zxkit::VideoFilterStage> stages;
};
std::vector<FilterPreset> filterPresets()
{
    using zxkit::VideoFilter;
    return {
        { "Off", {} },
        { "Scale3x", { { VideoFilter::Scale, 3 } } },
        { "HQ3x", { { VideoFilter::Hq, 3 } } },
        { "xBRZ 3x", { { VideoFilter::Xbrz, 3 } } },
        { "2xSaI", { { VideoFilter::Sai, 2 } } },
        { "Super 2xSaI", { { VideoFilter::SuperSai, 2 } } },
        { "Super Eagle", { { VideoFilter::SuperEagle, 2 } } },
        { "TV 3x", { { VideoFilter::Tv, 3 } } },
        { "Scanlines 3x", { { VideoFilter::Nearest, 3 }, { VideoFilter::Scanlines, 1 } } },
    };
}
#endif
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
        constexpr bool touchUi = true;
        if ((argc < 2 && !touchUi) || (argc >= 2 && std::string_view(argv[1]) == "--help")) {
            std::cout << "mkit-sdl ROM [--frames N]\nArrows, Z/X/C and Enter control the pad. "
                         "Space pauses, F10 steps, F5 resets, F cycles the screen filter, Esc quits.\n";
            return argc < 2;
        }
        unsigned limit = 0;
        if (argc > 2) {
            if (argc != 4 || std::string_view(argv[2]) != "--frames")
                throw std::invalid_argument("Expected --frames N");
            std::string_view n(argv[3]);
            auto [end, ec] = std::from_chars(n.begin(), n.end(), limit);
            if (!limit || end != n.end() || ec != std::errc{})
                throw std::invalid_argument("Expected a positive frame count");
        }
        // The touch player starts without a cartridge: one is inserted from the menu.
        std::unique_ptr<MegaDrive> md;
        std::string title = "MKit";
        if (argc >= 2) {
            const std::filesystem::path path(argv[1]);
            md = std::make_unique<MegaDrive>(path);
            title = "MKit — " + path.filename().string();
        }
        Player p;
        // Touch input drives the overlay, and a mouse stands in for a finger.
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1");
        SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
        SDL_SetHint(SDL_HINT_TV_REMOTE_AS_JOYSTICK, "0");
        check(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
        check(SDL_CreateWindowAndRenderer(
                title.c_str(), 960, 720,
                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                &p.window, &p.renderer));
        // Filtered frames are enlarged by filterScale and arrive as 0xFFBBGGRR.
        bool filtered = false;
        unsigned filterScale = 1;
        auto createTexture = [&] {
            SDL_DestroyTexture(p.texture);
            p.texture = SDL_CreateTexture(
                    p.renderer, filtered ? SDL_PIXELFORMAT_ABGR8888 : SDL_PIXELFORMAT_ARGB8888,
                    SDL_TEXTUREACCESS_STREAMING, int(320 * filterScale), int(240 * filterScale));
            check(p.texture);
            check(SDL_SetTextureScaleMode(p.texture, filtered ? SDL_SCALEMODE_LINEAR
                                                              : SDL_SCALEMODE_NEAREST));
        };
#ifdef MKIT_VIDEO_FILTERS
        const auto presets = filterPresets();
        size_t preset = 0;
        zxkit::VideoFilterPipeline pipeline;
        zxkit::VideoFrame input(320, 240);
#endif
        createTexture();
        SDL_AudioSpec spec{ SDL_AUDIO_S16, 2, md ? int(md->sampleRate()) : 53267 };
        if (SDL_InitSubSystem(SDL_INIT_AUDIO))
            p.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr,
                                                 nullptr);
        if (p.stream)
            check(SDL_ResumeAudioStreamDevice(p.stream));
        else
            std::cerr << "Audio unavailable: " << SDL_GetError() << '\n';
        bool paused = false, quit = false, dialogOpen = false;
        unsigned keyboard = 0, gamepad = 0, touch = 0;
        auto apply = [&](unsigned mask) {
            if (!md)
                return;
            for (unsigned i = 0; i < 8; ++i)
                if (mask & (1u << i))
                    md->setButton(Button(i), (keyboard | gamepad | touch) & (1u << i));
        };
        auto update = [&](std::optional<Button> b, bool down, unsigned &source) {
            if (!b)
                return;
            unsigned bit = 1u << unsigned(*b);
            source = down ? source | bit : source & ~bit;
            apply(bit);
        };
        auto clear = [&](unsigned &source) {
            unsigned old = std::exchange(source, 0);
            apply(old);
        };
        uint64_t period = md ? uint64_t(1e9 / md->frameRate()) : 0;
        uint64_t next = SDL_GetTicksNS();
        auto restart = [&] {
            if (p.stream)
                SDL_ClearAudioStream(p.stream);
            next = SDL_GetTicksNS();
        };
        auto retitle = [&] {
            std::string name = title;
#ifdef MKIT_VIDEO_FILTERS
            if (preset)
                name += " [" + presets[preset].label + "]";
#endif
            SDL_SetWindowTitle(p.window,
                               paused && md ? std::format("{} — paused, PC ${:06x}", name,
                                                          md->registers().pc)
                                                      .c_str()
                                            : name.c_str());
        };
#ifdef MKIT_VIDEO_FILTERS
        // Steps to the next filter and returns its name.
        auto cycleFilter = [&] {
            preset = (preset + 1) % presets.size();
            pipeline.setStages(presets[preset].stages);
            filtered = !presets[preset].stages.empty();
            filterScale = 1;
            for (auto stage : presets[preset].stages)
                filterScale *= stage.scale;
            createTexture();
            retitle();
            return presets[preset].label;
        };
#endif
        TouchUi ui(p.renderer);
#ifdef MKIT_VIDEO_FILTERS
        ui.setFilter(presets[preset].label);
#endif
        ui.setCartridgeLoaded(bool(md));
        dialogEvent = SDL_RegisterEvents(1);
        check(dialogEvent != 0);
        auto attach = [&](std::unique_ptr<MegaDrive> machine, std::string name) {
            md = std::move(machine);
            title = "MKit — " + name;
            period = uint64_t(1e9 / md->frameRate());
            spec.freq = int(md->sampleRate());
            if (p.stream)
                SDL_SetAudioStreamFormat(p.stream, &spec, nullptr);
            paused = false;
            ui.setCartridgeLoaded(true);
            apply(0xff);
            retitle();
        };
        auto openDialog = [&](Dialog dialog) {
            dialogOpen = true;
            auto data = reinterpret_cast<void *>(intptr_t(dialog));
            if (dialog == Dialog::SaveSnapshot)
                SDL_ShowSaveFileDialog(dialogDone, data, p.window, nullptr, 0, "snapshot.mksnap");
            else
                SDL_ShowOpenFileDialog(dialogDone, data, p.window, nullptr, 0, nullptr, false);
        };
        auto perform = [&](MenuAction action) {
            switch (action) {
            case MenuAction::InsertCartridge:
                openDialog(Dialog::Cartridge);
                break;
            case MenuAction::SaveSnapshot:
                openDialog(Dialog::SaveSnapshot);
                break;
            case MenuAction::LoadSnapshot:
                openDialog(Dialog::LoadSnapshot);
                break;
            case MenuAction::Exit:
                quit = true;
                break;
            case MenuAction::CycleFilter:
#ifdef MKIT_VIDEO_FILTERS
                ui.setFilter(cycleFilter());
#endif
                break;
            }
        };
        auto finished = [&](const DialogResult &result) {
            dialogOpen = false;
            restart();
            if (result.path.empty()) {
                if (!result.error.empty())
                    ui.notify("File dialog failed: " + result.error);
                return;
            }
            try {
                switch (result.dialog) {
                case Dialog::Cartridge: {
                    auto name = result.path.substr(result.path.find_last_of('/') + 1);
                    attach(std::make_unique<MegaDrive>(readFile(result.path)), name);
                    ui.notify("Cartridge inserted");
                    break;
                }
                case Dialog::SaveSnapshot:
                    writeFile(result.path, md->saveSnapshot());
                    ui.notify("Snapshot saved");
                    break;
                case Dialog::LoadSnapshot:
                    md->loadSnapshot(readFile(result.path));
                    ui.notify("Snapshot loaded");
                    break;
                }
            } catch (const std::exception &e) {
                ui.notify(std::string(result.dialog == Dialog::Cartridge       ? "Cannot insert: "
                                      : result.dialog == Dialog::SaveSnapshot ? "Cannot save: "
                                                                               : "Cannot load: ")
                          + e.what());
            }
        };
        auto setMenu = [&](bool open) {
            ui.setMenuOpen(open);
            clear(keyboard);
            clear(gamepad);
            restart();
        };
        auto touched = [&] {
            unsigned now = ui.buttons(), changed = now ^ touch;
            touch = now;
            apply(changed);
        };
        auto menuKey = [&](bool down, SDL_Scancode sc) {
            if (down)
                switch (sc) {
                case SDL_SCANCODE_UP:
                    ui.navigate(-1);
                    break;
                case SDL_SCANCODE_DOWN:
                    ui.navigate(1);
                    break;
                case SDL_SCANCODE_RETURN:
                case SDL_SCANCODE_KP_ENTER:
                    if (auto action = ui.confirm())
                        perform(*action);
                    break;
                default:
                    break;
                }
        };
        auto gamepadConnected = [&] {
            ui.setGamepadConnected(p.pad);
            touched();
        };
        auto event = [&](const SDL_Event &e) {
            if (e.type == dialogEvent) {
                std::unique_ptr<DialogResult> result(static_cast<DialogResult *>(e.user.data1));
                finished(*result);
                return;
            }
            switch (e.type) {
            case SDL_EVENT_QUIT:
                quit = true;
                break;
            case SDL_EVENT_RENDER_DEVICE_RESET:
            case SDL_EVENT_RENDER_TARGETS_RESET:
                createTexture();
                break;
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                restart();
                break;
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: {
                bool open = ui.menuOpen();
                auto action = ui.finger(e.tfinger, SDL_EventType(e.type));
                if (open != ui.menuOpen())
                    setMenu(ui.menuOpen());
                touched();
                if (action && !dialogOpen)
                    perform(*action);
                break;
            }
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!p.pad)
                    p.pad = SDL_OpenGamepad(e.gdevice.which);
                gamepadConnected();
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (p.pad && SDL_GetGamepadID(p.pad) == e.gdevice.which) {
                    SDL_CloseGamepad(p.pad);
                    p.pad = nullptr;
                    clear(gamepad);
                    // Another controller may still be attached.
                    int count = 0;
                    if (auto *ids = SDL_GetGamepads(&count)) {
                        for (int i = 0; i < count && !p.pad; ++i)
                            if (ids[i] != e.gdevice.which)
                                p.pad = SDL_OpenGamepad(ids[i]);
                        SDL_free(ids);
                    }
                    gamepadConnected();
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP:
                if (p.pad && SDL_GetGamepadID(p.pad) == e.gbutton.which) {
                    // Select opens the menu, which a controller can also navigate.
                    if (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
                        if (e.gbutton.down && !dialogOpen)
                            setMenu(!ui.menuOpen());
                        break;
                    }
                    if (ui.menuOpen()) {
                        if (!e.gbutton.down)
                            break;
                        switch (e.gbutton.button) {
                        case SDL_GAMEPAD_BUTTON_DPAD_UP:
                            ui.navigate(-1);
                            break;
                        case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
                            ui.navigate(1);
                            break;
                        case SDL_GAMEPAD_BUTTON_SOUTH:
                            if (auto action = ui.confirm())
                                perform(*action);
                            break;
                        case SDL_GAMEPAD_BUTTON_EAST:
                            setMenu(false);
                            break;
                        default:
                            break;
                        }
                        break;
                    }
                    update(padButton(e.gbutton.button), e.gbutton.down, gamepad);
                }
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                clear(keyboard);
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                if (e.key.repeat)
                    break;
                // Back (or Escape) toggles the menu, which the keyboard can also navigate.
                if (e.key.scancode == SDL_SCANCODE_AC_BACK
                    || e.key.scancode == SDL_SCANCODE_ESCAPE) {
                    if (e.key.down && !dialogOpen)
                        setMenu(!ui.menuOpen());
                    break;
                }
                if (ui.menuOpen()) {
                    menuKey(e.key.down, e.key.scancode);
                    break;
                }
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
                    if (!md)
                        return;
                    md->reset();
                    clear(keyboard);
                    clear(gamepad);
                    break;
#ifdef MKIT_VIDEO_FILTERS
                case SDL_SCANCODE_F:
                    cycleFilter();
                    return;
#endif
                case SDL_SCANCODE_F10:
                    if (!md)
                        return;
                    paused = true;
                    md->step();
                    break;
                default:
                    return;
                }
                retitle();
                restart();
                break;
            }
        };
        while (!quit) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                event(e);
            if (quit)
                break;
            bool running = md && !paused && !dialogOpen;
            running = running && !ui.menuOpen();
            if (running) {
                md->runFrame();
                auto pcm = md->audio();
                if (p.stream && SDL_GetAudioStreamQueued(p.stream) < spec.freq * 4 / 8)
                    check(SDL_PutAudioStreamData(p.stream, pcm.data(), int(pcm.size_bytes())));
            }
            check(SDL_SetRenderDrawColor(p.renderer, 0, 0, 0, 255));
            check(SDL_RenderClear(p.renderer));
            std::optional<SDL_FRect> area;
            area = ui.gameArea();
            if (md) {
                SDL_Rect src{ 0, 0, int(md->width()), int(md->height()) };
#ifdef MKIT_VIDEO_FILTERS
                if (filtered) {
                    if (input.width() != md->width() || input.height() != md->height())
                        input.resize(md->width(), md->height());
                    // MKit pixels are 0xFFRRGGBB; the filters take and give 0xFFBBGGRR.
                    for (unsigned y = 0; y < input.height(); ++y) {
                        auto row = md->pixels().subspan(size_t(y) * 320, input.width());
                        std::ranges::transform(row, input.scanline(y).begin(), [](uint32_t c) {
                            return (c & 0xff00ff00) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
                        });
                    }
                    const auto &out = pipeline.apply(input);
                    src = { 0, 0, int(out.width()), int(out.height()) };
                    check(SDL_UpdateTexture(p.texture, &src, out.pixels().data(),
                                            int(out.width() * sizeof(uint32_t))));
                } else
#endif
                    check(SDL_UpdateTexture(p.texture, &src, md->pixels().data(),
                                            320 * int(sizeof(uint32_t))));
                SDL_FRect crop{ 0, 0, float(src.w), float(src.h) };
                check(SDL_RenderTexture(p.renderer, p.texture, &crop, area ? &*area : nullptr));
            }
            else
                ui.drawHint("Open the menu to insert a cartridge", *area);
            ui.draw();
            check(SDL_RenderPresent(p.renderer));
            if (limit && md && md->frames() >= limit)
                break;
            if (!running) {
                // Idle: redraw on input, and for the overlay's notifications.
                if (SDL_WaitEventTimeout(&e, touchUi ? 100 : -1))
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
    return 0;
}
