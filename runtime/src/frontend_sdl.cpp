// The window with SDL3 (see frontend.hpp). It is driven from the game host's poll hook, on the thread
// the game runs on (its threads are coroutines on that one thread), so SDL sees one thread throughout.

#include "frontend.hpp"

#include "log.hpp"

#ifdef RECOMP_HAVE_SDL3

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "gpu2d.hpp"
#include "spu.hpp"

namespace ds {

namespace {

constexpr int kWidth = kScreenWidth, kHeight = 2 * kScreenHeight;

struct Pad {
    SDL_Gamepad* handle = nullptr;
    std::array<bool, kButtonCount> held{};
    int16_t axis_x = 0, axis_y = 0, trigger_l = 0, trigger_r = 0;
};

struct Window {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    uint64_t shown_frame = 0;
    std::array<bool, kButtonCount> keys{};
    std::map<SDL_JoystickID, Pad> pads;
    bool mouse_down = false;
    float mouse_x = 0, mouse_y = 0;  // in the 256x384 picture
    bool closed = false;
    bool snapshot = false;  // F12
    SDL_AudioStream* audio = nullptr;
    float gain = 1;
    bool muted = false;  // M
    uint64_t audio_dropped = 0;
    std::chrono::steady_clock::time_point last_events{}, fps_start{};
    uint64_t fps_frames = 0;
};
Window* win = nullptr;

int key_button(SDL_Scancode k) {
    switch (k) {
        case SDL_SCANCODE_UP: return kUp;
        case SDL_SCANCODE_DOWN: return kDown;
        case SDL_SCANCODE_LEFT: return kLeft;
        case SDL_SCANCODE_RIGHT: return kRight;
        case SDL_SCANCODE_D: return kButtonA;
        case SDL_SCANCODE_S: return kButtonB;
        case SDL_SCANCODE_W: return kButtonX;
        case SDL_SCANCODE_A: return kButtonY;
        case SDL_SCANCODE_Q: return kButtonL;
        case SDL_SCANCODE_E: return kButtonR;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return kStart;
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_RSHIFT: return kSelect;
        default: return -1;
    }
}

int pad_button(int b) {
    switch (b) {
        case SDL_GAMEPAD_BUTTON_EAST: return kButtonA;  // by position, as on the DS
        case SDL_GAMEPAD_BUTTON_SOUTH: return kButtonB;
        case SDL_GAMEPAD_BUTTON_NORTH: return kButtonX;
        case SDL_GAMEPAD_BUTTON_WEST: return kButtonY;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return kButtonL;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return kButtonR;
        case SDL_GAMEPAD_BUTTON_START: return kStart;
        case SDL_GAMEPAD_BUTTON_BACK: return kSelect;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return kUp;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return kDown;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return kLeft;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return kRight;
        default: return -1;
    }
}

void handle(SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: win->closed = true; break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:  // keys released elsewhere never arrive here
            win->keys.fill(false);
            win->mouse_down = false;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
                const bool full = SDL_GetWindowFlags(win->window) & SDL_WINDOW_FULLSCREEN;
                SDL_SetWindowFullscreen(win->window, !full);
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F12 && !e.key.repeat) {
                win->snapshot = true;
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_M && !e.key.repeat) {
                win->muted = !win->muted;
                if (win->audio) SDL_SetAudioStreamGain(win->audio, win->muted ? 0.0f : win->gain);
                log(win->muted ? "sound: off (M)" : "sound: on (M)");
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) {
                SDL_SetWindowFullscreen(win->window, false);
            }
            const int b = key_button(e.key.scancode);
            if (b >= 0) win->keys[b] = e.type == SDL_EVENT_KEY_DOWN;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            win->mouse_down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            win->mouse_x = e.button.x;
            win->mouse_y = e.button.y;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            win->mouse_x = e.motion.x;
            win->mouse_y = e.motion.y;
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (!win->pads.count(e.gdevice.which)) {
                Pad p;
                p.handle = SDL_OpenGamepad(e.gdevice.which);
                if (p.handle) log(std::string("gamepad connected: ") + (SDL_GetGamepadName(p.handle) ? SDL_GetGamepadName(p.handle) : "?"));
                win->pads[e.gdevice.which] = p;
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED: {
            auto it = win->pads.find(e.gdevice.which);
            if (it != win->pads.end()) {
                if (it->second.handle) SDL_CloseGamepad(it->second.handle);
                win->pads.erase(it);
            }
            break;
        }
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            const int b = pad_button(e.gbutton.button);
            if (b >= 0) win->pads[e.gbutton.which].held[b] = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            break;
        }
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            Pad& p = win->pads[e.gaxis.which];
            switch (e.gaxis.axis) {
                case SDL_GAMEPAD_AXIS_LEFTX: p.axis_x = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_LEFTY: p.axis_y = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: p.trigger_l = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: p.trigger_r = e.gaxis.value; break;
                default: break;
            }
            break;
        }
        default: break;
    }
}

InputState gather() {
    InputState s;
    s.held = win->keys;
    constexpr int kStick = 16384, kTrigger = 8192;  // half way; a trigger a quarter
    for (const auto& [id, p] : win->pads) {
        for (int b = 0; b < kButtonCount; ++b) s.held[b] = s.held[b] || p.held[b];
        if (p.axis_x <= -kStick) s.held[kLeft] = true;
        if (p.axis_x >= kStick) s.held[kRight] = true;
        if (p.axis_y <= -kStick) s.held[kUp] = true;
        if (p.axis_y >= kStick) s.held[kDown] = true;
        if (p.trigger_l >= kTrigger) s.held[kButtonL] = true;
        if (p.trigger_r >= kTrigger) s.held[kButtonR] = true;
    }
    // Touch: the left button held over the lower screen (off its sides or bottom, at the nearest edge).
    if (win->mouse_down && win->mouse_y >= kScreenHeight - 0.5f) {
        s.touching = true;
        s.touch_x = static_cast<int>(win->mouse_x);
        s.touch_y = static_cast<int>(win->mouse_y) - kScreenHeight;
    }
    return s;
}

void show_frame() {
    win->shown_frame = screens.frame;
    SDL_UpdateTexture(win->texture, nullptr, screens.top.data(), kScreenWidth * 4);
    const SDL_Rect lower = {0, kScreenHeight, kScreenWidth, kScreenHeight};
    SDL_UpdateTexture(win->texture, &lower, screens.bottom.data(), kScreenWidth * 4);
    SDL_SetRenderDrawColor(win->renderer, 0, 0, 0, 255);
    SDL_RenderClear(win->renderer);
    SDL_RenderTexture(win->renderer, win->texture, nullptr, nullptr);
    SDL_RenderPresent(win->renderer);

    // Frames per second in the title, once a second.
    ++win->fps_frames;
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - win->fps_start).count();
    if (seconds >= 1) {
        char title[64];
        std::snprintf(title, sizeof title, "SM64DS-Recomp - %.0f FPS", static_cast<double>(win->fps_frames) / seconds);
        SDL_SetWindowTitle(win->window, title);
        win->fps_frames = 0;
        win->fps_start = now;
    }
}

}  // namespace

bool frontend_available() { return true; }
void open_audio(int volume);

bool frontend_open(const FrontendOptions& options) {
    if (win) return true;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        log(std::string("window: SDL could not start: ") + SDL_GetError());
        return false;
    }
    int scale = options.scale;
    if (scale <= 0) {  // as large as fits the usable area of the main display, at most 3
        scale = 2;
        SDL_Rect area;
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area))
            scale = std::clamp(std::min((area.h - 60) / kHeight, (area.w - 20) / kWidth), 1, 3);
    }
    win = new Window;
    if (!SDL_CreateWindowAndRenderer("SM64DS-Recomp", kWidth * scale, kHeight * scale, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win->window,
                                     &win->renderer)) {
        log(std::string("window: could not open: ") + SDL_GetError());
        delete win;
        win = nullptr;
        SDL_Quit();
        return false;
    }
    SDL_SetRenderLogicalPresentation(win->renderer, kWidth, kHeight, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    win->texture = SDL_CreateTexture(win->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kWidth, kHeight);
    if (!win->texture) {
        log(std::string("window: no texture: ") + SDL_GetError());
        frontend_close();
        return false;
    }
    SDL_SetTextureScaleMode(win->texture, SDL_SCALEMODE_NEAREST);
    if (options.fullscreen) SDL_SetWindowFullscreen(win->window, true);
    win->fps_start = std::chrono::steady_clock::now();
    const char* name = SDL_GetRendererName(win->renderer);
    log(std::string("window: ") + std::to_string(kWidth * scale) + "x" + std::to_string(kHeight * scale) + ", renderer " +
        (name ? name : "?"));
    if (options.volume > 0) open_audio(options.volume);
    show_frame();
    return true;
}

void frontend_audio(const std::vector<int16_t>& frames) {
    if (!win || !win->audio || frames.empty()) return;
    const double queued_ms = SDL_GetAudioStreamQueued(win->audio) / 4.0 * 1000.0 / kSpuSampleRate;
    if (queued_ms > 250) {  // the game ran ahead (or the device stalled): drop rather than lag behind
        if (win->audio_dropped++ == 0) log("sound: the queue was too long, sound dropped (further ones counted)");
        return;
    }
    const double error = std::clamp((queued_ms - 60.0) / 60.0, -1.0, 1.0);
    SDL_SetAudioStreamFrequencyRatio(win->audio, static_cast<float>(1.0 + 0.01 * error));
    SDL_PutAudioStreamData(win->audio, frames.data(), static_cast<int>(frames.size() * sizeof(int16_t)));
}

void open_audio(int volume) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        log(std::string("sound: SDL audio could not start: ") + SDL_GetError());
        return;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, kSpuSampleRate};
    win->audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!win->audio) {
        log(std::string("sound: no sound device: ") + SDL_GetError());
        return;
    }
    win->gain = std::clamp(volume, 0, 400) / 100.0f;
    SDL_SetAudioStreamGain(win->audio, win->gain);
    SDL_ResumeAudioStreamDevice(win->audio);
    log("sound: " + std::to_string(kSpuSampleRate) + " Hz stereo to the default device, volume " + std::to_string(volume) +
        "% (M: off/on)");
}

bool frontend_update() {
    if (!win) return false;
    // Events at most every 2 ms (the poll hook runs far more often); a new frame at once.
    const auto now = std::chrono::steady_clock::now();
    if (now - win->last_events >= std::chrono::milliseconds(2)) {
        win->last_events = now;
        SDL_Event e;
        while (SDL_PollEvent(&e)) handle(e);
        apply_input(gather());
    }
    if (screens.frame != win->shown_frame) show_frame();
    return !win->closed;
}

bool frontend_snapshot_requested() {
    if (!win || !win->snapshot) return false;
    win->snapshot = false;
    return true;
}

std::vector<uint32_t> frontend_capture(int& width, int& height) {
    width = height = 0;
    if (!win) return {};
    SDL_SetRenderDrawColor(win->renderer, 0, 0, 0, 255);
    SDL_RenderClear(win->renderer);
    SDL_RenderTexture(win->renderer, win->texture, nullptr, nullptr);
    SDL_Surface* shot = SDL_RenderReadPixels(win->renderer, nullptr);
    if (!shot) return {};
    SDL_Surface* argb = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(shot);
    if (!argb) return {};
    width = argb->w;
    height = argb->h;
    std::vector<uint32_t> out(static_cast<size_t>(width) * height);
    for (int y = 0; y < height; ++y)
        std::memcpy(&out[static_cast<size_t>(y) * width], static_cast<const uint8_t*>(argb->pixels) + static_cast<size_t>(y) * argb->pitch,
                    static_cast<size_t>(width) * 4);
    SDL_DestroySurface(argb);
    return out;
}

void frontend_close() {
    if (!win) return;
    if (win->audio) {
        SDL_DestroyAudioStream(win->audio);
        if (win->audio_dropped) log("sound: " + std::to_string(win->audio_dropped) + " pieces of sound dropped");
    }
    for (auto& [id, p] : win->pads)
        if (p.handle) SDL_CloseGamepad(p.handle);
    if (win->texture) SDL_DestroyTexture(win->texture);
    if (win->renderer) SDL_DestroyRenderer(win->renderer);
    if (win->window) SDL_DestroyWindow(win->window);
    delete win;
    win = nullptr;
    SDL_Quit();
}

}  // namespace ds

#else  // no SDL3: no window

namespace ds {

bool frontend_available() { return false; }
bool frontend_open(const FrontendOptions&) {
    log("window: this build has no SDL3, so there is no window");
    return false;
}
bool frontend_update() { return false; }
bool frontend_snapshot_requested() { return false; }
void frontend_audio(const std::vector<int16_t>&) {}
void frontend_close() {}
std::vector<uint32_t> frontend_capture(int& width, int& height) {
    width = height = 0;
    return {};
}

}  // namespace ds

#endif
