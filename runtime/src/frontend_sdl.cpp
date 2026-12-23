// The window with SDL3 (see frontend.hpp). It is driven from the game host's poll hook, on the thread
// the game runs on (its threads are coroutines on that one thread), so SDL sees one thread throughout.

#include "frontend.hpp"

#include "log.hpp"

#ifdef RECOMP_HAVE_SDL3

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "spu.hpp"
#include "workers.hpp"

namespace ds {

namespace {

constexpr int kWidth = kScreenWidth, kHeight = 2 * kScreenHeight;

struct Pad {
    SDL_Gamepad* handle = nullptr;
    std::array<bool, kButtonCount> held{};
    int16_t axis_x = 0, axis_y = 0, trigger_l = 0, trigger_r = 0;
};

using Clock = std::chrono::steady_clock;

struct Window {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    SDL_Texture* hires = nullptr;  // engine A's screen with the large 3D frame
    int hires_w = 0, hires_h = 0;
    uint64_t shown_frame = 0;
    std::array<bool, kButtonCount> keys{};
    std::map<SDL_JoystickID, Pad> pads;
    bool mouse_down = false;
    float mouse_x = 0, mouse_y = 0;  // in the 256x384 picture
    // Where the 256x384 picture is in the window: at (area_x, area_y), `unit` pixels per DS pixel.
    float area_x = 0, area_y = 0, unit = 1;
    // The resolution: the setting (0 Auto, 1-8) and the scale the 3D engine draws at now.
    int resolution = 0, scale = 1;
    bool resolution_changed = false;
    std::filesystem::path settings_file;
    // The settings panel (F10) and its slider.
    bool panel = false, dragging = false;
    bool redraw = false;  // the panel changed: draw again even without a new frame
    // The panel's place and size (window pixels) and its slider's, from the window's size.
    float panel_x = 0, panel_y = 0, panel_w = 0, panel_h = 0, text_size = 1, line = 12, pad = 8;
    float slider_x0 = 0, slider_x1 = 0, slider_y0 = 0, slider_y1 = 0;
    Clock::time_point hint_until{};
    // The drawing time of the large 3D frames over the last second, for the panel.
    HiresStats last_stats;
    double draw_ms = 0, wait_ms = 0;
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

// ---- The resolution and the settings panel ------------------------------------------------------------

// Slider positions: Auto, then 1x to 8x.
constexpr int kStops = kMaxRenderScale + 1;

int step_resolution(int r, int d) { return std::clamp(r + d, 0, kMaxRenderScale); }

// The scale for a setting: Auto takes the one nearest to how large the window shows a screen.
int scale_for(int resolution) {
    if (resolution > 0) return resolution;
    return std::clamp(static_cast<int>(std::lround(win->unit)), 1, kMaxRenderScale);
}

void apply_scale() {
    const int s = scale_for(win->resolution);
    if (s == win->scale) return;
    win->scale = s;
    gpu3d_set_hires_scale(s);
    log("window: 3D resolution " + std::to_string(s) + "x (" + std::to_string(256 * s) + "x" + std::to_string(192 * s) +
        (win->resolution == 0 ? ", Auto" : "") + ")");
}

void save_resolution() {
    if (!win->resolution_changed || win->settings_file.empty()) return;
    win->resolution_changed = false;
    const std::string value = win->resolution == 0 ? "auto" : std::to_string(win->resolution);
    if (save_setting(win->settings_file, "resolution", value,
                     "3D-Auflösung: 1 bis 8 (mal die des DS) oder auto (passend zum Fenster); im Spiel mit F10 einstellbar."))
        log("window: resolution=" + value + " saved in " + win->settings_file.string());
    else
        log("window: could not save the resolution in " + win->settings_file.string());
}

void set_resolution(int r) {
    if (r == win->resolution) return;
    win->resolution = r;
    win->resolution_changed = true;
    win->redraw = true;
    apply_scale();
}

void set_panel(bool open) {
    if (open == win->panel) return;
    win->panel = open;
    win->redraw = true;
    win->dragging = false;
    win->keys.fill(false);  // what was held goes to the game no more (or again after closing)
    if (!open) save_resolution();
}

bool on_slider(float x, float y) {
    const float pad = (win->slider_y1 - win->slider_y0);
    return x >= win->slider_x0 - pad && x <= win->slider_x1 + pad && y >= win->slider_y0 - pad && y <= win->slider_y1 + pad;
}

void slide_to(float x) {
    const float t = (x - win->slider_x0) / std::max(1.0f, win->slider_x1 - win->slider_x0);
    set_resolution(std::clamp(static_cast<int>(std::lround(t * (kStops - 1))), 0, kStops - 1));
}

// Text with SDL's built-in 8x8 font (ASCII only), `size` pixels per font pixel.
void text(float x, float y, const std::string& s, float size, SDL_Color c = {235, 235, 235, 255}) {
    SDL_SetRenderScale(win->renderer, size, size);
    SDL_SetRenderDrawColor(win->renderer, c.r, c.g, c.b, c.a);
    SDL_RenderDebugText(win->renderer, x / size, y / size, s.c_str());
    SDL_SetRenderScale(win->renderer, 1, 1);
}

void fill(float x, float y, float w, float h, SDL_Color c) {
    SDL_SetRenderDrawColor(win->renderer, c.r, c.g, c.b, c.a);
    const SDL_FRect r{x, y, w, h};
    SDL_RenderFillRect(win->renderer, &r);
}

std::string scale_text(int s) { return std::to_string(s) + "x (" + std::to_string(256 * s) + " x " + std::to_string(192 * s) + ")"; }

// Where the panel goes: centered over the upper screen (sx, sy, sw, sh), its text as large as fits.
void panel_layout(float sx, float sy, float sw, float sh) {
    constexpr int kChars = 40;  // the longest line
    const float size = std::max(1.0f, std::floor(sw * 0.94f / (kChars * 8.0f)));
    win->text_size = size;
    win->line = 8 * size * 1.6f;
    win->pad = 8 * size;
    win->panel_w = kChars * 8 * size + 2 * win->pad;
    win->panel_h = 9 * win->line + 2 * win->pad;
    win->panel_x = sx + (sw - win->panel_w) / 2;
    win->panel_y = sy + std::max(0.0f, (sh - win->panel_h) / 2);
    win->slider_x0 = win->panel_x + win->pad + 2 * 8 * size;
    win->slider_x1 = win->panel_x + win->panel_w - win->pad - 2 * 8 * size;
    win->slider_y0 = win->panel_y + win->pad + win->line * 2.5f;
    win->slider_y1 = win->slider_y0 + win->line * 0.8f;
}

// The panel over the upper screen: the resolution slider, what it costs, how to use it.
void draw_panel() {
    const float size = win->text_size, line = win->line, pad = win->pad;
    const float x = win->panel_x, y = win->panel_y, w = win->panel_w, h = win->panel_h;
    SDL_SetRenderDrawBlendMode(win->renderer, SDL_BLENDMODE_BLEND);
    fill(x, y, w, h, {16, 20, 32, 225});
    fill(x, y, w, size, {120, 160, 255, 255});
    float ty = y + pad;
    text(x + pad, ty, "Einstellungen", size, {255, 255, 255, 255});
    text(x + w - pad - 15 * 8 * size, ty, "F10: schliessen", size, {170, 170, 170, 255});
    ty += line * 1.3f;
    const std::string now = win->resolution == 0 ? "Auto = " + scale_text(win->scale) : scale_text(win->resolution);
    text(x + pad, ty, "3D-Aufloesung: " + now, size);
    // The slider: a track with a stop per setting, the knob at the chosen one, the names below.
    const float mid = (win->slider_y0 + win->slider_y1) / 2, span = win->slider_x1 - win->slider_x0;
    fill(win->slider_x0, mid - size, span, 2 * size, {90, 100, 130, 255});
    for (int i = 0; i < kStops; ++i) {
        const float px = win->slider_x0 + span * i / (kStops - 1);
        const bool chosen = i == win->resolution;
        const float r = chosen ? line * 0.42f : size * 2;
        fill(px - r, mid - r, 2 * r, 2 * r, chosen ? SDL_Color{120, 170, 255, 255} : SDL_Color{170, 180, 200, 255});
        const std::string name = i == 0 ? "Auto" : std::to_string(i) + "x";
        text(px - name.size() * 4 * size, win->slider_y1 + line * 0.35f, name, size,
             chosen ? SDL_Color{255, 255, 255, 255} : SDL_Color{160, 160, 170, 255});
    }
    ty = win->slider_y1 + line * 1.5f;
    text(x + pad, ty, "Pfeile <- -> oder Maus: aendern", size, {170, 170, 170, 255});
    ty += line;
    char buf[96];
    if (win->scale <= 1) {
        std::snprintf(buf, sizeof buf, "1x: das Bild des DS, wie es ist");
    } else if (win->draw_ms > 0) {
        std::snprintf(buf, sizeof buf, "3D zeichnen: %.1f ms pro Bild, %d Threads", win->draw_ms, worker_threads());
    } else {
        std::snprintf(buf, sizeof buf, "3D zeichnen: %d Threads", worker_threads());
    }
    text(x + pad, ty, buf, size);
    ty += line;
    if (win->scale > 1 && win->wait_ms > 1.0) {
        std::snprintf(buf, sizeof buf, "zu langsam (%.1f ms Warten): kleiner waehlen", win->wait_ms);
        text(x + pad, ty, buf, size, {255, 190, 90, 255});
    } else {
        text(x + pad, ty, "Bei 60 Bildern/s hat ein Bild 16.7 ms.", size, {170, 170, 170, 255});
    }
    ty += line;
    text(x + pad, ty, "2D (Menues, Karte) bleibt in DS-Groesse.", size, {170, 170, 170, 255});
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
            const bool down = e.type == SDL_EVENT_KEY_DOWN;
            if (down && e.key.scancode == SDL_SCANCODE_F10 && !e.key.repeat) {
                set_panel(!win->panel);
                break;
            }
            if (win->panel) {  // the panel takes the arrow keys, Enter and Escape
                const SDL_Scancode k = e.key.scancode;
                if (down && (k == SDL_SCANCODE_LEFT || k == SDL_SCANCODE_DOWN)) set_resolution(step_resolution(win->resolution, -1));
                if (down && (k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_UP)) set_resolution(step_resolution(win->resolution, 1));
                if (down && (k == SDL_SCANCODE_ESCAPE || k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER)) set_panel(false);
                if (k == SDL_SCANCODE_LEFT || k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_UP || k == SDL_SCANCODE_DOWN ||
                    k == SDL_SCANCODE_ESCAPE || k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER)
                    break;
            }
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
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (e.button.button != SDL_BUTTON_LEFT) break;
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (down && win->panel && on_slider(e.button.x, e.button.y)) {
                win->dragging = true;
                slide_to(e.button.x);
                break;
            }
            if (!down && win->dragging) {
                win->dragging = false;
                break;
            }
            win->mouse_down = down;
            win->mouse_x = (e.button.x - win->area_x) / win->unit;
            win->mouse_y = (e.button.y - win->area_y) / win->unit;
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            if (win->dragging) slide_to(e.motion.x);
            win->mouse_x = (e.motion.x - win->area_x) / win->unit;
            win->mouse_y = (e.motion.y - win->area_y) / win->unit;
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

// The window's picture: both screens (engine A's at the chosen resolution), the panel or the hint.
void draw_window() {
    SDL_Renderer* r = win->renderer;
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    const SDL_FRect all{win->area_x, win->area_y, kWidth * win->unit, kHeight * win->unit};
    SDL_RenderTexture(r, win->texture, nullptr, &all);
    const float sh = kScreenHeight * win->unit;
    if (hires_screen.scale > 1 && hires_screen.frame == win->shown_frame && win->hires) {
        const SDL_FRect dst{win->area_x, win->area_y + (hires_screen.top ? 0 : sh), kScreenWidth * win->unit, sh};
        SDL_RenderTexture(r, win->hires, nullptr, &dst);
    }
    if (win->panel) {
        draw_panel();
    } else if (Clock::now() < win->hint_until) {
        const float size = std::max(1.0f, std::floor(win->unit / 2));
        const std::string hint = "F10: 3D-Aufloesung einstellen";
        const float w = (hint.size() + 2) * 8 * size, h = 8 * size * 2;
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        fill(win->area_x + 4 * size, win->area_y + sh - h - 4 * size, w, h, {16, 20, 32, 200});
        text(win->area_x + 12 * size, win->area_y + sh - h - 4 * size + 4 * size, hint, size);
    }
}

void layout() {
    int ow = kWidth, oh = kHeight;
    SDL_GetCurrentRenderOutputSize(win->renderer, &ow, &oh);
    win->unit = std::max(0.25f, std::min(static_cast<float>(ow) / kWidth, static_cast<float>(oh) / kHeight));
    win->area_x = (ow - kWidth * win->unit) / 2;
    win->area_y = (oh - kHeight * win->unit) / 2;
    panel_layout(win->area_x, win->area_y, kScreenWidth * win->unit, kScreenHeight * win->unit);
    apply_scale();
}

void show_frame() {
    win->shown_frame = screens.frame;
    layout();
    SDL_UpdateTexture(win->texture, nullptr, screens.top.data(), kScreenWidth * 4);
    const SDL_Rect lower = {0, kScreenHeight, kScreenWidth, kScreenHeight};
    SDL_UpdateTexture(win->texture, &lower, screens.bottom.data(), kScreenWidth * 4);
    if (hires_screen.scale > 1 && hires_screen.frame == screens.frame) {
        const int w = kScreenWidth * hires_screen.scale, h = kScreenHeight * hires_screen.scale;
        if (!win->hires || win->hires_w != w || win->hires_h != h) {
            if (win->hires) SDL_DestroyTexture(win->hires);
            win->hires = SDL_CreateTexture(win->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            win->hires_w = w;
            win->hires_h = h;
            if (!win->hires) log(std::string("window: no texture for ") + std::to_string(w) + "x" + std::to_string(h) + ": " + SDL_GetError());
        }
        if (win->hires) {
            // Smooth when the window shows it smaller than it is; sharp pixels when larger.
            SDL_SetTextureScaleMode(win->hires, hires_screen.scale >= win->unit ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
            SDL_UpdateTexture(win->hires, nullptr, hires_screen.pixels.data(), w * 4);
        }
    }
    draw_window();
    SDL_RenderPresent(win->renderer);
    win->redraw = false;

    // Frames per second and the resolution in the title, once a second; the drawing time for the panel.
    ++win->fps_frames;
    const auto now = Clock::now();
    const double seconds = std::chrono::duration<double>(now - win->fps_start).count();
    if (seconds >= 1) {
        const HiresStats st = gpu3d_hires_stats();
        const uint64_t frames = st.frames - win->last_stats.frames;
        win->draw_ms = frames ? (st.draw_ms - win->last_stats.draw_ms) / static_cast<double>(frames) : 0;
        win->wait_ms = win->fps_frames ? (st.wait_ms - win->last_stats.wait_ms) / static_cast<double>(win->fps_frames) : 0;
        win->last_stats = st;
        char title[96];
        std::snprintf(title, sizeof title, "SM64DS-Recomp - %.0f FPS - 3D %dx%s  (F10: Einstellungen)",
                      static_cast<double>(win->fps_frames) / seconds, win->scale, win->resolution == 0 ? " (Auto)" : "");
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
    win->texture = SDL_CreateTexture(win->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kWidth, kHeight);
    if (!win->texture) {
        log(std::string("window: no texture: ") + SDL_GetError());
        frontend_close();
        return false;
    }
#if SDL_VERSION_ATLEAST(3, 4, 0)
    SDL_SetTextureScaleMode(win->texture, SDL_SCALEMODE_PIXELART);  // sharp pixels, even at odd sizes
#else
    SDL_SetTextureScaleMode(win->texture, SDL_SCALEMODE_NEAREST);
#endif
    if (options.fullscreen) SDL_SetWindowFullscreen(win->window, true);
    win->fps_start = std::chrono::steady_clock::now();
    win->resolution = std::clamp(options.resolution, 0, kMaxRenderScale);
    win->settings_file = options.settings_file;
    win->scale = 0;  // apply_scale sets it
    win->hint_until = Clock::now() + std::chrono::seconds(8);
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
    if (screens.frame != win->shown_frame) {
        show_frame();
    } else if (win->redraw || (win->hint_until != Clock::time_point{} && now >= win->hint_until)) {
        // The panel changed (or the hint is over) while no new frame came: the game may be paused.
        if (now >= win->hint_until) win->hint_until = {};
        layout();
        draw_window();
        SDL_RenderPresent(win->renderer);
        win->redraw = false;
    }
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
    draw_window();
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

bool frontend_slider(float& x0, float& x1, float& y, int& resolution) {
    if (!win || !win->panel) return false;
    x0 = win->slider_x0;
    x1 = win->slider_x1;
    y = (win->slider_y0 + win->slider_y1) / 2;
    resolution = win->resolution;
    return true;
}

void frontend_close() {
    if (!win) return;
    if (win->audio) {
        SDL_DestroyAudioStream(win->audio);
        if (win->audio_dropped) log("sound: " + std::to_string(win->audio_dropped) + " pieces of sound dropped");
    }
    save_resolution();
    gpu3d_set_hires_scale(1);
    for (auto& [id, p] : win->pads)
        if (p.handle) SDL_CloseGamepad(p.handle);
    if (win->hires) SDL_DestroyTexture(win->hires);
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
bool frontend_slider(float&, float&, float&, int&) { return false; }

}  // namespace ds

#endif
