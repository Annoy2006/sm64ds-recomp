// The window with SDL3 (see frontend.hpp). It is driven from the game host's poll hook, on the thread
// the game runs on (its threads are coroutines on that one thread), so SDL sees one thread throughout;
// only the graphics card's context (a hidden window of its own) is used by the thread that draws the
// large 3D frames.

#include "frontend.hpp"
#include "config_json.hpp"

#include "log.hpp"

#ifdef RECOMP_HAVE_SDL3

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "analog.hpp"
#include "auto_scale.hpp"
#include "camera_stick.hpp"
#include "challenge.hpp"
#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "render3d_gl.hpp"
#include "scene.hpp"
#include "spu.hpp"
#include "texture_pack.hpp"
#include "top_view.hpp"
#include "workers.hpp"

namespace ds {

namespace {

constexpr int kWidth = kScreenWidth, kHeight = 2 * kScreenHeight;

struct Pad {
    SDL_Gamepad* handle = nullptr;
    std::array<bool, kButtonCount> held{};
    int16_t axis_x = 0, axis_y = 0, trigger_l = 0, trigger_r = 0;
    int16_t axis_rx = 0, axis_ry = 0;  // the right stick: the camera
    int nav = -1;  // the left stick's direction for the panel (kNavUp..kNavRight), -1 in the middle
    // The right stick's button: pressed briefly it swaps the pictures, held it switches the top view.
    bool r3_held = false, r3_long = false;
    std::chrono::steady_clock::time_point r3_down{};
};
enum Nav { kNavUp, kNavDown, kNavLeft, kNavRight };

using Clock = std::chrono::steady_clock;

// A rectangle in window pixels.
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    SDL_FRect f() const { return {x, y, w, h}; }
};

// The 4:3 rectangle in the middle of `r`, as large as fits.
Rect middle43(const Rect& r) {
    const float w = std::min(r.w, r.h * 4 / 3), h = w * 3 / 4;
    return {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h};
}

// The panel's rows: the 3D resolution, the layout, 16:9 or 4:3, the small picture's size, fullscreen, the
// gamepad's buttons, the left stick, running with it, the right stick's way for the camera, what the small
// picture shows (the touchscreen or the top view), how far the top view reaches, its up, the program's
// language, the game's.
enum Row {
    kRowResolution,
    kRowRenderer,
    kRowLayout,
    kRowAspect,
    kRowMap,
    kRowFullscreen,
    kRowPad,
    kRowAnalog,
    kRowRun,
    kRowCamera,
    kRowSmall,
    kRowTopZoom,
    kRowTopTurn,
    kRowLanguage,
    kRowGameLanguage,
    kRows
};
static_assert(kRows == kPanelRows);
constexpr int kResolutionStops = kMaxRenderScale + 1;  // Auto, then 1x to 8x
constexpr int kMapStops = (kMapSizeMax - kMapSizeMin) / kMapSizeStep + 1;
constexpr int kMaxChoices = kGameLanguageCount;
constexpr auto kLongPress = std::chrono::milliseconds(500);  // R3 held that long: the top view

struct Slider {
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};

struct Window {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    SDL_Texture* hires = nullptr;  // engine A's screen with the large (or wide) 3D frame
    int hires_w = 0, hires_h = 0;
    uint64_t shown_frame = 0;
    std::array<bool, kButtonCount> keys{};
    std::map<SDL_JoystickID, Pad> pads;
    bool mouse_down = false;
    bool touch_press = false;        // Single: the button went down on the touchscreen's picture
    float mouse_x = 0, mouse_y = 0;  // window pixels
    // The layout and where the pictures are. Dual: big = upper screen, small = lower screen.
    Layout layout = Layout::Single;
    bool widescreen = true;
    int map_size = 30;
    PadLayout pad_layout = PadLayout::Ds;
    bool analog = true;
    bool stick_run = true;
    bool camera_invert = false;
    // The top view (top_view.hpp): the setting, how far (0-2), its up with the camera; on now (top_active:
    // Single, the touchscreen small) at top_scale; its picture, uploaded for the frame shown (top_fresh).
    bool top_view = false, top_turn = true, top_active = false, top_fresh = false;
    int top_zoom = 1, top_scale = 0;
    SDL_Texture* top_tex = nullptr;
    int top_tex_size = 0;
    uint64_t top_logs = 0;
    bool gpu = true;          // the setting: the large 3D frames on the graphics card
    bool fullscreen = false;  // asked for: F11, Escape, the panel
    // The game's language: chosen in the panel, and the one the game runs in; the panel closed with
    // another: the game starts again (frontend_restart_requested).
    int game_language = 1, running_language = 1;
    bool restart = false;
    Rect big, small, touch;
    float unit = 1;               // window pixels per DS pixel of the big picture (Dual: of both screens)
    bool touch_big = false;       // Single: the touchscreen is the big picture
    bool swapped = false;         // Tab: the other way round than the scene says, until the next scene
    uint64_t scene_seen = 0;      // scene_changes() when last looked
    bool wide = false;            // gpu3d_set_wide is on
    bool a_top = true;            // engine A on the upper screen, as seen for kStableFrames frames
    int a_top_frames = 0;
    uint64_t wide_logs = 0, swap_logs = 0;
    // The resolution: the setting (0 Auto, 1-8) and the scale the 3D engine draws at now.
    int resolution = 0, scale = 1;
    std::filesystem::path settings_file;
    std::map<std::string, bool> changed;  // settings to save when the panel closes
    // The settings panel (F10): its rows, the chosen one, the slider being dragged.
    bool panel = false;
    int row = kRowResolution, dragging = -1;
    bool redraw = false;  // the panel or the layout changed: draw again even without a new frame
    float panel_x = 0, panel_y = 0, panel_w = 0, panel_h = 0, text_size = 1, line = 12, pad = 8;
    Slider sliders[kRows];
    Rect rows[kRows];
    Rect choices[kRows][kMaxChoices];
    Clock::time_point hint_until{};
    std::string notice;  // shown instead of the hint while it lasts (F5's answer); empty: the hint
    // The figure's challenge (challenge.hpp): its box seen open, A and B up since it opened, A and B hidden
    // from the game after an answer until they are up again.
    bool box_seen = false, box_armed = false, box_swallow = false;
    // The drawing time of the large 3D frames over the last second, for the panel.
    HiresStats last_stats;
    double draw_ms = 0, wait_ms = 0;
    double compose_ms = 0, last_compose_ms = 0;  // mixing the large frame with the 2D picture, per frame
    AutoScale auto_scale;  // Auto's limit on a device too slow for the window's size (auto_scale.hpp)
    bool drawn_by_gpu = false;  // over the last second, the large frames came from the graphics card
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

// ---- The graphics card ---------------------------------------------------------------------------------
// An OpenGL 3.3 context of a hidden window, made on this thread and then used only by the thread that
// draws the large 3D frames (gl_draw, set with gpu3d_set_hires_renderer): it is made current there on the
// first frame and stays so until the window closes (gl_close).

enum GlState { kGlNew, kGlWorking, kGlFailed };
SDL_Window* gl_window = nullptr;
SDL_GLContext gl_context = nullptr;
std::atomic<int> gl_state{kGlNew};

void* gl_proc(const char* name) { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); }

bool gl_usable() { return gl_context && gl_state.load() != kGlFailed; }

bool gl_draw(const RenderInput& in, int scale, uint32_t* out, bool wide) {
    const int state = gl_state.load();
    if (state == kGlFailed) return false;
    if (state == kGlNew) {
        std::string error;
        if (!SDL_GL_MakeCurrent(gl_window, gl_context)) error = std::string("context: ") + SDL_GetError();
        else gl3d_init(gl_proc, error);
        if (!error.empty()) {
            log("window: 3D on the graphics card not possible (" + error + "); the processor draws");
            gl_state = kGlFailed;
            return false;
        }
        log("window: 3D on the graphics card: " + gl3d_description());
        gl_state = kGlWorking;
    }
    if (gl3d_render(in, scale, out, wide)) return true;
    gl_state = kGlFailed;  // gl3d_render said why
    return false;
}

// The context, for gl_draw; without one the processor draws.
void gl_open(bool wanted) {
    gl_state = kGlNew;
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    gl_window = SDL_CreateWindow("SM64DS-Recomp 3D", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (gl_window) gl_context = SDL_GL_CreateContext(gl_window);
    if (!gl_context) {
        log(std::string("window: no OpenGL 3.3 context (") + SDL_GetError() + "); the processor draws the 3D frames");
        if (gl_window) SDL_DestroyWindow(gl_window);
        gl_window = nullptr;
        gl_state = kGlFailed;
    } else {
        SDL_GL_MakeCurrent(gl_window, nullptr);  // for the thread that draws
    }
    SDL_GL_ResetAttributes();
    gpu3d_set_hires_renderer(wanted && gl_context ? gl_draw : nullptr);
}

void gl_close() {
    gpu3d_set_hires_renderer(nullptr);
    if (!gl_context) return;
    gpu3d_on_hires_thread([] {
        if (SDL_GL_GetCurrentContext() != gl_context) return;
        const Gl3dStats st = gl3d_stats();
        if (st.frames)
            log("window: the graphics card drew " + std::to_string(st.frames) + " 3D frames (" + std::to_string(st.draws) +
                " draw calls, " + std::to_string(st.texture_uploads) + " textures sent, " + std::to_string(st.atlas_resets) +
                " times the texture space filled anew)");
        gl3d_shutdown();
        SDL_GL_MakeCurrent(gl_window, nullptr);
    });
    SDL_GL_DestroyContext(gl_context);
    SDL_DestroyWindow(gl_window);
    gl_context = nullptr;
    gl_window = nullptr;
    gl_state = kGlNew;
}

constexpr int kStableFrames = 10;  // engine A's screen must stay that long before widescreen follows it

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
    const bool xbox = win->pad_layout == PadLayout::Xbox;
    switch (b) {
        case SDL_GAMEPAD_BUTTON_EAST: return xbox ? kButtonB : kButtonA;  // Ds: by place, as on the DS
        case SDL_GAMEPAD_BUTTON_SOUTH: return xbox ? kButtonA : kButtonB;  // Xbox: by the letters
        case SDL_GAMEPAD_BUTTON_NORTH: return xbox ? kButtonY : kButtonX;
        case SDL_GAMEPAD_BUTTON_WEST: return xbox ? kButtonX : kButtonY;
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

// ---- Settings ---------------------------------------------------------------------------------------------

// The scale for a setting: Auto takes the one nearest to how large the window shows the big picture,
// at most what the device managed (auto_scale.hpp).
int auto_wanted() { return std::clamp(static_cast<int>(std::lround(win->unit)), 1, kMaxRenderScale); }
int scale_for(int resolution) {
    if (resolution > 0) return resolution;
    return std::clamp(auto_wanted(), 1, std::max(1, win->auto_scale.limit));
}

void apply_scale() {
    const int s = scale_for(win->resolution);
    if (s == win->scale) return;
    win->scale = s;
    gpu3d_set_hires_scale(s);
    log("window: 3D resolution " + std::to_string(s) + "x (" + std::to_string(256 * s) + "x" + std::to_string(192 * s) +
        (win->resolution == 0 ? ", Auto" : "") + ")");
}

// Widescreen 3D while the big 16:9 picture shows engine A's screen (the one with the 3D frame).
void apply_wide() {
    if (screens.a_top != win->a_top) {
        if (++win->a_top_frames >= kStableFrames || win->shown_frame <= 1) {
            win->a_top = screens.a_top;
            win->a_top_frames = 0;
        }
    } else {
        win->a_top_frames = 0;
    }
    const bool a_big = win->a_top != win->touch_big;
    const bool on = win->layout == Layout::Single && win->widescreen && a_big;
    if (on == win->wide) return;
    win->wide = on;
    gpu3d_set_wide(on);
    if (win->wide_logs++ < 50) log(std::string("window: widescreen 3D ") + (on ? "on" : "off"));
}

// Which screen is big: the scene's choice (scene.hpp), turned round by Tab until the scene changes.
void follow_scene() {
    if (scene_changes() != win->scene_seen) {
        win->scene_seen = scene_changes();
        win->swapped = false;
    }
    const bool touch_big = win->layout == Layout::Single && (scene_wants_touch(current_scene().name) != win->swapped);
    if (touch_big == win->touch_big) return;
    win->touch_big = touch_big;
    win->touch_press = false;
    win->redraw = true;
    if (win->swap_logs++ < 200)
        log(std::string("window: touchscreen ") + (touch_big ? "big" : "small") + " (scene " +
            (current_scene().name.empty() ? std::string("none yet") : current_scene().name) + (win->swapped ? ", Tab" : "") + ")");
}

void swap_pictures() {
    if (win->layout != Layout::Single) return;
    win->swapped = !win->swapped;
    win->redraw = true;
}

void mark_changed(const char* key) {
    win->changed[key] = true;
    win->redraw = true;
}

std::string map_text(int v) { return std::to_string(v) + "%"; }

void save_changed() {
    if (win->settings_file.empty()) {
        win->changed.clear();
        return;
    }
    const bool json = win->settings_file.extension() == ".json";
    std::vector<std::pair<std::string, std::string>> values;
    for (const auto& [key, yes] : win->changed) {
        std::string value, comment;
        if (key == "resolution") {
            value = win->resolution == 0 ? "auto" : std::to_string(win->resolution);
            comment = tr("3D resolution: 1 to 8 (times the DS's) or auto (to fit the window); in the game with F10.",
                         "3D-Auflösung: 1 bis 8 (mal die des DS) oder auto (passend zum Fenster); im Spiel mit F10 einstellbar.");
        } else if (key == "renderer") {
            value = win->gpu ? "gpu" : "cpu";
            comment = tr("3D drawn by: gpu = the graphics card (fast, also at a high resolution; without OpenGL 3.3 the\n"
                         "# processor draws), cpu = the processor; in the game with F10.",
                         "3D zeichnen: gpu = auf der Grafikkarte (schnell, auch in hoher Auflösung; ohne OpenGL 3.3 zeichnet der\n"
                         "# Prozessor), cpu = mit dem Prozessor; im Spiel mit F10.");
        } else if (key == "layout") {
            value = win->layout == Layout::Single ? "single" : "dual";
            comment = tr("Layout: single (one big picture, the other small at the bottom right) or dual (both, one above the\n"
                         "# other); in the game with F10.",
                         "Bildaufteilung: single (ein großes Bild, das andere klein unten rechts) oder dual (beide übereinander); im Spiel mit F10.");
        } else if (key == "aspect") {
            value = win->widescreen ? "16:9" : "4:3";
            comment = tr("The big picture: 16:9 (widescreen, the 3D shows more at the sides) or 4:3; in the game with F10.",
                         "Format des großen Bildes: 16:9 (Breitbild, das 3D zeigt seitlich mehr) oder 4:3; im Spiel mit F10.");
        } else if (key == "map_size") {
            value = std::to_string(win->map_size);
            comment = tr("The small picture's height in percent of the window's (15 to 50); in the game with F10.",
                         "Höhe des kleinen Bildes in Prozent der Fensterhöhe (15 bis 50); im Spiel mit F10.");
        } else if (key == "fullscreen") {
            value = win->fullscreen ? "1" : "0";
            comment = tr("Fullscreen: 1 = on, 0 = off; in the game with F10 (F11 switches until the end only).",
                         "Vollbild: 1 = an, 0 = aus; im Spiel mit F10 (F11 schaltet nur bis zum Ende um).");
        } else if (key == "pad") {
            value = win->pad_layout == PadLayout::Xbox ? "xbox" : "ds";
            comment = tr("Gamepad buttons: ds (by their place as on the DS: right A, bottom B, top X, left Y) or xbox\n"
                         "# (by their letters: A at the bottom = A, B right = B, X left = X, Y top = Y); in the game with F10.",
                         "Gamepad-Tasten: ds (nach Lage wie beim DS: rechts A, unten B, oben X, links Y) oder xbox\n"
                         "# (nach Beschriftung: A unten = A, B rechts = B, X links = X, Y oben = Y); im Spiel mit F10.");
        } else if (key == "analog") {
            value = win->analog ? "1" : "0";
            comment = tr("Left stick: 1 = stepless (direction and strength, in the courses like the game's touch stick),\n"
                         "# 0 = eight directions like the D-pad; in the game with F10.",
                         "Linker Stick: 1 = stufenlos (Richtung und Stärke, in den Leveln wie der Touch-Stick des Spiels),\n"
                         "# 0 = acht Richtungen wie das Steuerkreuz; im Spiel mit F10.");
        } else if (key == "stick_run") {
            value = win->stick_run ? "1" : "0";
            comment = tr("With analog=0: 1 = the left stick pushed all the way runs (holds Y as well, not in menus and\n"
                         "# minigames); 0 = running only with Y; in the game with F10.",
                         "Bei analog=0: 1 = linker Stick ganz gedrückt rennt (drückt Y dazu, nicht in Menüs und\n"
                         "# Minispielen); 0 = rennen nur mit Y; im Spiel mit F10.");
        } else if (key == "camera_invert") {
            value = win->camera_invert ? "1" : "0";
            comment = tr("The right stick turns the camera: 0 = pushed right, Mario looks to the right, 1 = the other way;\n"
                         "# in the game with F10.",
                         "Rechter Stick dreht die Kamera: 0 = nach rechts gedrückt schaut Mario nach rechts, 1 = umgekehrt;\n"
                         "# im Spiel mit F10.");
        } else if (key == "top_view") {
            value = win->top_view ? "1" : "0";
            comment = tr("Small picture: 1 = top view (the 3D world from above around Mario), 0 = the touchscreen with the\n"
                         "# game's map; in the game with V, R3 held or F10.",
                         "Kleines Bild: 1 = Draufsicht (die 3D-Welt von oben um Mario), 0 = Touchscreen mit der Karte des Spiels;\n"
                         "# im Spiel mit V, R3 lang gedrückt oder F10.");
        } else if (key == "top_zoom") {
            value = win->top_zoom == 0 ? "near" : win->top_zoom == 2 ? "far" : "middle";
            comment = tr("How far the top view reaches: near, middle or far; in the game with F10.",
                         "Wie weit die Draufsicht reicht: nah, mittel oder weit; im Spiel mit F10.");
        } else if (key == "top_turn") {
            value = win->top_turn ? "1" : "0";
            comment = tr("Top view: 1 = up is where the camera looks (turns with it), 0 = fixed; in the game with F10.",
                         "Draufsicht: 1 = oben ist, wohin die Kamera schaut (dreht mit), 0 = fest; im Spiel mit F10.");
        } else if (key == "language") {
            value = ui_lang_key(ui_lang());
            comment = tr("The program's language: en = English, de = Deutsch (German); in the game with F10.",
                         "Sprache des Programms: en = English (Englisch), de = Deutsch; im Spiel mit F10.");
        } else if (key == "game_language") {
            value = game_language_key(win->game_language);
            comment = tr("The game's language: en, fr, de, it or es; in the game with F10 (the game starts again).",
                         "Sprache des Spiels: en, fr, de, it oder es; im Spiel mit F10 (das Spiel startet neu).");
        } else {
            continue;
        }
        if (json) {
            values.emplace_back(key, value);
            continue;
        }
        if (save_setting(win->settings_file, key, value, comment))
            log("window: " + key + "=" + value + " saved in " + path_text(win->settings_file));
        else
            log("window: could not save " + key + " in " + path_text(win->settings_file));
    }
    win->changed.clear();
    if (!json || values.empty()) return;
    // config.json: all at once; a file the player broke by hand stays as it is.
    ConfigError error;
    std::string keys;
    for (const auto& [key, value] : values) keys += (keys.empty() ? "" : ", ") + key + "=" + value;
    if (save_config_settings(win->settings_file, values, &error)) {
        log("window: " + keys + " saved in " + path_text(win->settings_file));
        return;
    }
    log("window: could not save " + keys + " in " + path_text(win->settings_file) +
        (error.line > 0 ? ": " + config_error_text(win->settings_file, error, false) : std::string()));
    win->notice = error.line > 0 ? tr("config.json has an error in line ", "config.json hat einen Fehler in Zeile ") + std::to_string(error.line) +
                                       tr(": not saved", ": nicht gespeichert")
                                 : std::string(tr("config.json could not be written: not saved", "config.json nicht schreibbar: nicht gespeichert"));
    win->hint_until = Clock::now() + std::chrono::seconds(6);
    win->redraw = true;
}

void set_resolution(int r) {
    r = std::clamp(r, 0, kMaxRenderScale);
    if (r == win->resolution) return;
    win->resolution = r;
    if (r == 0) win->auto_scale.reset();
    mark_changed("resolution");
    apply_scale();
}

void layout();

void set_layout(Layout l) {
    if (l == win->layout) return;
    win->layout = l;
    mark_changed("layout");
    log(std::string("window: layout ") + (l == Layout::Single ? "single (one big picture, the other small)" : "dual (both screens)"));
    layout();
}

void set_widescreen(bool on) {
    if (on == win->widescreen) return;
    win->widescreen = on;
    mark_changed("aspect");
    log(std::string("window: big picture ") + (on ? "16:9" : "4:3"));
    layout();
}

void set_map_size(int v) {
    v = std::clamp(v, kMapSizeMin, kMapSizeMax);
    if (v == win->map_size) return;
    win->map_size = v;
    mark_changed("map_size");
    layout();
}

// `save`: from the panel (kept in the settings); F11 and Escape change it for this time only.
void set_fullscreen(bool on, bool save) {
    if (on != win->fullscreen) log(std::string("window: fullscreen ") + (on ? "on" : "off"));
    win->fullscreen = on;
    SDL_SetWindowFullscreen(win->window, on);
    if (save) mark_changed("fullscreen");
    win->redraw = true;
}

void set_pad(PadLayout pad) {
    if (pad == win->pad_layout) return;
    win->pad_layout = pad;
    mark_changed("pad");
    for (auto& [id, p] : win->pads) p.held.fill(false);
    log(std::string("window: gamepad buttons ") + (pad == PadLayout::Xbox ? "by their letters (xbox)" : "by their place (ds)"));
}

void set_analog(bool on) {
    set_analog_enabled(on);
    if (on == win->analog) return;
    win->analog = on;
    mark_changed("analog");
    log(std::string("window: the left stick ") + (on ? "stepless (analog)" : "in eight directions"));
}

void set_cam_invert(bool on) {
    set_camera_invert(on);
    if (on == win->camera_invert) return;
    win->camera_invert = on;
    mark_changed("camera_invert");
    log(std::string("window: the right stick turns the camera ") + (on ? "inverted" : "the way it is pushed"));
}

void set_gpu(bool on) {
    if (on == win->gpu) return;
    win->gpu = on;
    mark_changed("renderer");
    gpu3d_set_hires_renderer(on && gl_context ? gl_draw : nullptr);
    log(std::string("window: 3D drawn by the ") + (on ? "graphics card" : "processor") +
        (on && !gl_usable() ? " (not usable: the processor draws)" : ""));
}

// The top view in the small picture: Single with the setting on and the touchscreen small. Its scale for
// the small picture's height (the processor draws it, at most 3x).
void apply_top() {
    const bool on = win->top_view && win->layout == Layout::Single && !win->touch_big;
    const int s = std::clamp(static_cast<int>(std::ceil(win->small.h / kScreenHeight - 0.15f)), 1, 3);
    if (on == win->top_active && (!on || s == win->top_scale)) return;
    win->top_active = on;
    win->top_scale = on ? s : 0;
    win->top_fresh = false;
    gpu3d_set_top_view(on, s);
    top_view_configure(on, static_cast<TopZoom>(win->top_zoom), win->top_turn);
    if (win->top_logs++ < 100)
        log(on ? "window: the small picture shows the top view (" + std::to_string(s) + "x)" : std::string("window: top view off"));
    win->redraw = true;
}

// V, R3 held, the panel: the small picture shows the top view or the touchscreen. `notice`: say so.
void set_top_view(bool on, bool notice) {
    if (on != win->top_view) {
        win->top_view = on;
        mark_changed("top_view");
    }
    apply_top();
    if (!notice) return;
    win->notice = !on ? tr("Small picture: touchscreen", "Kleines Bild: Touchscreen")
                  : win->layout != Layout::Single ? tr("Top view: only with \"One big + map\"", "Draufsicht: nur mit \"Ein Bild + Karte\"")
                  : win->touch_big ? tr("Top view on: in the small picture, when it is the touchscreen",
                                        "Draufsicht an: im kleinen Bild, wenn es der Touchscreen waere")
                                   : tr("Small picture: top view", "Kleines Bild: Draufsicht");
    win->hint_until = Clock::now() + std::chrono::seconds(3);
    win->redraw = true;
}

void set_top_zoom(int z) {
    z = std::clamp(z, 0, 2);
    if (z == win->top_zoom) return;
    win->top_zoom = z;
    mark_changed("top_zoom");
    if (win->top_active) top_view_configure(true, static_cast<TopZoom>(z), win->top_turn);
}

void set_top_turn(bool on) {
    if (on == win->top_turn) return;
    win->top_turn = on;
    mark_changed("top_turn");
    if (win->top_active) top_view_configure(true, static_cast<TopZoom>(win->top_zoom), on);
}

// The top view's picture is there for the frame shown.
bool top_shown() { return win->top_active && win->top_tex && win->top_fresh && top_view_ready(); }

// The program's language: at once, the panel and the notices too.
void set_language(UiLang lang) {
    if (lang == ui_lang()) return;
    set_ui_lang(lang);
    mark_changed("language");
    log(std::string("window: the program's language ") + (lang == UiLang::De ? "German" : "English"));
}

// The game's language: it starts again once the panel closes (set_panel), if it is not the running one.
void set_game_language(int language) {
    if (language == win->game_language) return;
    win->game_language = language;
    mark_changed("game_language");
    log(std::string("window: the game's language ") + game_language_name(language) +
        (language == win->running_language ? " (the running one)" : " (the game starts again as the panel closes)"));
}

void set_stick_run(bool on) {
    if (on == win->stick_run) return;
    win->stick_run = on;
    mark_changed("stick_run");
    log(std::string("window: running with the stick ") + (on ? "on" : "off"));
}

int row_value(int row) {
    switch (row) {
        case kRowResolution: return win->resolution;
        case kRowRenderer: return win->gpu && gl_usable() ? 0 : 1;
        case kRowLayout: return win->layout == Layout::Single ? 0 : 1;
        case kRowAspect: return win->widescreen ? 0 : 1;
        case kRowMap: return (win->map_size - kMapSizeMin) / kMapSizeStep;
        case kRowFullscreen: return win->fullscreen ? 0 : 1;
        case kRowPad: return win->pad_layout == PadLayout::Ds ? 0 : 1;
        case kRowAnalog: return win->analog ? 0 : 1;
        case kRowRun: return win->stick_run ? 0 : 1;
        case kRowCamera: return win->camera_invert ? 1 : 0;
        case kRowSmall: return win->top_view ? 1 : 0;
        case kRowTopZoom: return win->top_zoom;
        case kRowTopTurn: return win->top_turn ? 0 : 1;
        case kRowLanguage: return ui_lang() == UiLang::De ? 1 : 0;
        case kRowGameLanguage: return game_language_index(win->game_language);
        default: return 0;
    }
}

int choice_count(int row) { return row == kRowTopZoom ? 3 : row == kRowGameLanguage ? kGameLanguageCount : 2; }
int row_stops(int row) { return row == kRowResolution ? kResolutionStops : row == kRowMap ? kMapStops : choice_count(row); }

void set_row_value(int row, int v) {
    v = std::clamp(v, 0, row_stops(row) - 1);
    switch (row) {
        case kRowResolution: set_resolution(v); break;
        case kRowRenderer: set_gpu(v == 0); break;
        case kRowLayout: set_layout(v == 0 ? Layout::Single : Layout::Dual); break;
        case kRowAspect: set_widescreen(v == 0); break;
        case kRowMap: set_map_size(kMapSizeMin + v * kMapSizeStep); break;
        case kRowFullscreen: set_fullscreen(v == 0, true); break;
        case kRowPad: set_pad(v == 0 ? PadLayout::Ds : PadLayout::Xbox); break;
        case kRowAnalog: set_analog(v == 0); break;
        case kRowRun: set_stick_run(v == 0); break;
        case kRowCamera: set_cam_invert(v == 1); break;
        case kRowSmall: set_top_view(v == 1, false); break;
        case kRowTopZoom: set_top_zoom(v); break;
        case kRowTopTurn: set_top_turn(v == 0); break;
        case kRowLanguage: set_language(v == 1 ? UiLang::De : UiLang::En); break;
        case kRowGameLanguage: set_game_language(kGameLanguages[v]); break;
        default: break;
    }
}

// The rows of the small picture and the aspect mean something in the Single layout only, running with the
// stick only when it has eight directions, the top view's reach and up only with it on.
bool row_active(int row) {
    if (row == kRowRun) return !win->analog;
    if (row == kRowRenderer) return gl_usable();
    if (row == kRowTopZoom || row == kRowTopTurn) return win->layout == Layout::Single && win->top_view;
    return win->layout == Layout::Single || (row != kRowAspect && row != kRowMap && row != kRowSmall);
}

void set_panel(bool open) {
    if (open == win->panel) return;
    win->panel = open;
    win->redraw = true;
    win->dragging = -1;
    win->keys.fill(false);  // what was held goes to the game no more (or again after closing)
    for (auto& [id, p] : win->pads) p.held.fill(false);
    if (open) return;
    save_changed();
    if (win->game_language != win->running_language) {
        win->restart = true;
        log(std::string("window: the game starts again in ") + game_language_name(win->game_language));
    }
}

// The panel by keys or gamepad: another row (Up/Down), another value (Left/Right).
void panel_nav(int nav) {
    if (nav == kNavUp) win->row = (win->row + kRows - 1) % kRows;
    if (nav == kNavDown) win->row = (win->row + 1) % kRows;
    if ((nav == kNavLeft || nav == kNavRight) && row_active(win->row))
        set_row_value(win->row, row_value(win->row) + (nav == kNavLeft ? -1 : 1));
    win->redraw = true;
}

bool is_choice_row(int row) { return row != kRowResolution && row != kRowMap; }

bool on_slider(int row, float x, float y) {
    const Slider& s = win->sliders[row];
    const float pad = s.y1 - s.y0;
    return x >= s.x0 - pad && x <= s.x1 + pad && y >= s.y0 - pad && y <= s.y1 + pad;
}

void slide_to(int row, float x) {
    const Slider& s = win->sliders[row];
    const float t = (x - s.x0) / std::max(1.0f, s.x1 - s.x0);
    set_row_value(row, static_cast<int>(std::lround(t * (row_stops(row) - 1))));
}

// ---- Drawing ----------------------------------------------------------------------------------------------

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

// "4x (1024 x 768)", in 16:9 "4x (1368 x 768)".
std::string scale_text(int s) {
    const int w = (win->wide ? kWideWidth : kScreenWidth) * s;
    return std::to_string(s) + "x (" + std::to_string(w) + " x " + std::to_string(192 * s) + ")";
}

constexpr int kPanelChars = 46;  // the longest line
// A choice's text in the program's language (ASCII: the font has no more); the game's languages by their
// codes, as all five fit only so.
const char* choice_text(int row, int i) {
    static const char* const kGameCodes[kGameLanguageCount] = {"EN", "FR", "DE", "IT", "ES"};
    switch (row) {
        case kRowRenderer: return i == 0 ? tr("Graphics card", "Grafikkarte") : tr("Processor", "Prozessor");
        case kRowLayout: return i == 0 ? tr("One big + map", "Ein Bild + Karte") : tr("Two screens", "Zwei Bilder");
        case kRowAspect: return i == 0 ? tr("16:9 wide", "16:9 Breitbild") : "4:3";
        case kRowFullscreen: return i == 0 ? tr("on", "an") : tr("off", "aus");
        case kRowPad: return i == 0 ? tr("DS (by place)", "wie DS (Lage)") : "Xbox (A = A)";
        case kRowAnalog: return i == 0 ? tr("stepless", "stufenlos") : tr("8 directions", "8 Richtungen");
        case kRowRun: return i == 0 ? tr("Stick all out", "Stick ganz") : tr("only with Y", "nur mit Y");
        case kRowCamera: return i == 0 ? "normal" : tr("inverted", "umgekehrt");
        case kRowSmall: return i == 0 ? "Touchscreen" : tr("Top view", "Draufsicht");
        case kRowTopZoom: return i == 0 ? tr("near", "nah") : i == 1 ? tr("middle", "mittel") : tr("far", "weit");
        case kRowTopTurn: return i == 0 ? tr("turns", "dreht mit") : tr("fixed", "fest");
        case kRowLanguage: return i == 0 ? "English" : "Deutsch";
        case kRowGameLanguage: return i >= 0 && i < kGameLanguageCount ? kGameCodes[i] : "";
        default: return "";
    }
}

const char* row_label(int row) {
    switch (row) {
        case kRowRenderer: return tr("3D drawn by:", "3D zeichnen:");
        case kRowLayout: return tr("Layout:", "Anordnung:");
        case kRowAspect: return tr("Format:", "Bildformat:");
        case kRowFullscreen: return tr("Fullscreen:", "Vollbild:");
        case kRowPad: return "Gamepad:";
        case kRowAnalog: return "Stick:";
        case kRowRun: return tr("Running:", "Rennen:");
        case kRowCamera: return tr("Camera:", "Kamera:");
        case kRowSmall: return tr("Small view:", "Bild klein:");
        case kRowTopZoom: return tr("Top view:", "Draufsicht:");
        case kRowTopTurn: return tr("Its up:", "Ausrichtung:");
        case kRowLanguage: return tr("Language:", "Sprache:");
        case kRowGameLanguage: return tr("Game text:", "Spieltext:");
        default: return "";
    }
}
// The panel's height in lines: two slider rows, the choice rows, the six lines below them.
constexpr float kPanelLines = 1.4f + 2 * 3.2f + (kRows - 2) * 1.2f + 0.05f + 5 + 0.625f + 0.125f;  // 29.2

// Where the panel and its rows go: centered over (sx, sy, sw, sh), its text as large as fits.
void panel_layout(float sx, float sy, float sw, float sh) {
    const float by_width = std::floor(sw * 0.94f / (kPanelChars * 8.0f)), by_height = std::floor(sh / (kPanelLines * 8 * 1.6f + 16));
    const float size = std::max(1.0f, std::min(by_width, by_height));
    const float line = 8 * size * 1.6f, pad = 8 * size, ch = 8 * size;
    win->text_size = size;
    win->line = line;
    win->pad = pad;
    win->panel_w = kPanelChars * ch + 2 * pad;
    win->panel_h = kPanelLines * line + 2 * pad;
    win->panel_x = sx + (sw - win->panel_w) / 2;
    win->panel_y = sy + std::max(0.0f, (sh - win->panel_h) / 2);
    const float x = win->panel_x, w = win->panel_w;
    float y = win->panel_y + pad + line * 1.4f;
    auto slider_row = [&](int row) {
        win->rows[row] = {x, y - line * 0.25f, w, line * 3.1f};
        Slider& s = win->sliders[row];
        s.x0 = x + pad + 3 * ch;
        s.x1 = x + w - pad - 3 * ch;
        s.y0 = y + line * 1.1f;
        s.y1 = s.y0 + line * 0.8f;
        y += line * 3.2f;
    };
    auto choice_row = [&](int row) {
        win->rows[row] = {x, y - line * 0.25f, w, line * 1.1f};
        float cx = x + pad + 13 * ch;
        for (int i = 0; i < choice_count(row); ++i) {
            const float cw = (std::strlen(choice_text(row, i)) + 2) * ch;
            win->choices[row][i] = {cx, y - line * 0.2f, cw, line * 0.9f};
            cx += cw + 2 * ch;
        }
        y += line * 1.2f;
    };
    slider_row(kRowResolution);
    choice_row(kRowRenderer);
    choice_row(kRowLayout);
    choice_row(kRowAspect);
    slider_row(kRowMap);
    choice_row(kRowFullscreen);
    choice_row(kRowPad);
    choice_row(kRowAnalog);
    choice_row(kRowRun);
    choice_row(kRowCamera);
    choice_row(kRowSmall);
    choice_row(kRowTopZoom);
    choice_row(kRowTopTurn);
    choice_row(kRowLanguage);
    choice_row(kRowGameLanguage);
}

void draw_slider(int row, const std::string* names, int stops, bool active) {
    const Slider& s = win->sliders[row];
    const float size = win->text_size, line = win->line;
    const float mid = (s.y0 + s.y1) / 2, span = s.x1 - s.x0;
    const int chosen_stop = row_value(row);
    fill(s.x0, mid - size, span, 2 * size, active ? SDL_Color{90, 100, 130, 255} : SDL_Color{60, 62, 70, 255});
    for (int i = 0; i < stops; ++i) {
        const float px = s.x0 + span * i / (stops - 1);
        const bool chosen = i == chosen_stop;
        const float r = chosen ? line * 0.42f : size * 2;
        SDL_Color c = chosen ? SDL_Color{120, 170, 255, 255} : SDL_Color{170, 180, 200, 255};
        if (!active) c = SDL_Color{90, 90, 100, 255};
        fill(px - r, mid - r, 2 * r, 2 * r, c);
        text(px - names[i].size() * 4 * size, s.y1 + line * 0.35f, names[i], size,
             chosen && active ? SDL_Color{255, 255, 255, 255} : SDL_Color{150, 150, 160, 255});
    }
}

// The panel: a row per setting (Up/Down choose, Left/Right change), what the resolution costs, the keys.
void draw_panel() {
    const float size = win->text_size, line = win->line, pad = win->pad;
    const float x = win->panel_x, y = win->panel_y, w = win->panel_w, h = win->panel_h;
    const SDL_Color dim{170, 170, 170, 255}, off{110, 110, 120, 255};
    SDL_SetRenderDrawBlendMode(win->renderer, SDL_BLENDMODE_BLEND);
    fill(x, y, w, h, {16, 20, 32, 230});
    fill(x, y, w, size, {120, 160, 255, 255});
    text(x + pad, y + pad, tr("Settings", "Einstellungen"), size, {255, 255, 255, 255});
    const std::string close = tr("F10 / L3: close", "F10 / L3: schliessen");
    text(x + w - pad - close.size() * 8 * size, y + pad, close, size, dim);
    const Rect& sel = win->rows[win->row];
    fill(sel.x + size, sel.y, size * 2, sel.h, {120, 170, 255, 255});
    fill(sel.x + size * 3, sel.y, sel.w - size * 4, sel.h, {40, 50, 80, 160});

    // The resolution.
    std::string names[kResolutionStops];
    for (int i = 0; i < kResolutionStops; ++i) names[i] = i == 0 ? "Auto" : std::to_string(i) + "x";
    const std::string now = win->resolution == 0 ? "Auto = " + scale_text(win->scale) : scale_text(win->resolution);
    text(x + pad, win->rows[kRowResolution].y + line * 0.25f, tr("3D resolution: ", "3D-Aufloesung: ") + now, size);
    draw_slider(kRowResolution, names, kResolutionStops, true);
    // The choices: layout, aspect, fullscreen, the gamepad's buttons, running with the stick.
    for (int row = 0; row < kRows; ++row) {
        if (!is_choice_row(row)) continue;
        const bool active = row_active(row);
        text(x + pad, win->rows[row].y + line * 0.25f, row_label(row), size, active ? SDL_Color{235, 235, 235, 255} : off);
        for (int i = 0; i < choice_count(row); ++i) {
            const Rect& c = win->choices[row][i];
            const bool chosen = row_value(row) == i;
            if (chosen) fill(c.x, c.y, c.w, c.h, active ? SDL_Color{70, 110, 200, 255} : SDL_Color{60, 62, 70, 255});
            text(c.x + 8 * size, c.y + (c.h - 8 * size) / 2, choice_text(row, i), size,
                 !active ? off : chosen ? SDL_Color{255, 255, 255, 255} : dim);
        }
    }
    // The small picture's size.
    std::string map_names[kMapStops];
    for (int i = 0; i < kMapStops; ++i) map_names[i] = std::to_string(kMapSizeMin + i * kMapSizeStep);
    text(x + pad, win->rows[kRowMap].y + line * 0.25f,
         tr("Small picture: ", "Kleines Bild: ") + map_text(win->map_size) + tr(" of the height", " der Fensterhoehe"), size,
         row_active(kRowMap) ? SDL_Color{235, 235, 235, 255} : off);
    draw_slider(kRowMap, map_names, kMapStops, row_active(kRowMap));

    float ty = win->rows[kRows - 1].y + win->rows[kRows - 1].h + line * 0.4f;
    text(x + pad, ty, tr("Keyboard: arrows choose and change, F10 closes", "Tastatur: Pfeile waehlen und aendern, F10 zu"), size, dim);
    ty += line;
    text(x + pad, ty, tr("Gamepad: D-pad, A or B closes", "Gamepad: Steuerkreuz, A oder B schliesst"), size, dim);
    ty += line;
    text(x + pad, ty,
         win->layout == Layout::Single ? tr("Tab / R3: swap the big and the small picture", "Tab / R3: grosses und kleines Bild tauschen")
                                       : tr("Mouse on the lower screen: touchscreen", "Maus auf dem unteren Bild: Touchscreen"),
         size, dim);
    ty += line;
    if (win->layout == Layout::Single)
        text(x + pad, ty, tr("V / R3 held: touchscreen or top view", "V / R3 lang: Touchscreen oder Draufsicht"), size, dim);
    ty += line;
    char buf[96];
    if (win->scale <= 1) {
        std::snprintf(buf, sizeof buf, "%s", tr("3D at 1x: the DS's picture as it is", "3D in 1x: das Bild des DS, wie es ist"));
    } else if (win->draw_ms > 0 && win->drawn_by_gpu) {
        std::snprintf(buf, sizeof buf, tr("3D: %.1f ms per frame, graphics card", "3D zeichnen: %.1f ms pro Bild, Grafikkarte"), win->draw_ms);
    } else if (win->draw_ms > 0) {
        std::snprintf(buf, sizeof buf, tr("3D: %.1f ms per frame, %d threads", "3D zeichnen: %.1f ms pro Bild, %d Threads"), win->draw_ms,
                      worker_threads());
    } else {
        std::snprintf(buf, sizeof buf, tr("3D: %d threads", "3D zeichnen: %d Threads"), worker_threads());
    }
    text(x + pad, ty, buf, size);
    ty += line;
    const SDL_Color warn{255, 190, 90, 255};
    if (win->game_language != win->running_language) {
        // Before the limits: closing the panel now starts the game again.
        text(x + pad, ty, tr("Closing restarts the game: unsaved is lost", "Schliessen startet neu, Ungespeichertes weg"), size, warn);
    } else if (win->resolution == 0 && win->scale < auto_wanted()) {
        std::snprintf(buf, sizeof buf, tr("Auto: device at its limit, so %dx, not %dx", "Auto: Geraet am Limit, darum %dx statt %dx"),
                      win->scale, auto_wanted());
        text(x + pad, ty, buf, size, warn);
    } else if (win->scale > 1 && win->wait_ms > 1.0) {
        std::snprintf(buf, sizeof buf, tr("too slow (%.1f ms waiting): choose less", "zu langsam (%.1f ms Warten): kleiner waehlen"),
                      win->wait_ms);
        text(x + pad, ty, buf, size, warn);
    } else {
        text(x + pad, ty, tr("At 60 frames/s a frame has 16.7 ms.", "Bei 60 Bildern/s hat ein Bild 16.7 ms."), size, dim);
    }
}

// The upper (0) or lower (1) screen into `r`: all of a wide picture if `r` is wider than 4:3 and the
// screen has one, else the DS's 4:3 picture in the middle of `r`.
void draw_screen(int which, const Rect& r) {
    SDL_Renderer* rd = win->renderer;
    const Rect m = middle43(r);
    const bool hires = win->hires && hires_screen.scale > 0 && hires_screen.frame == win->shown_frame &&
                       hires_screen.top == (which == 0);
    if (hires) {
        const float s = static_cast<float>(hires_screen.scale);
        const bool wide_src = hires_screen.width > kScreenWidth;
        const bool all = wide_src && r.w > r.h * 1.5f;
        const SDL_FRect src{wide_src && !all ? kWideMargin * s : 0.0f, 0, (all ? hires_screen.width : kScreenWidth) * s, kScreenHeight * s};
        const SDL_FRect dst = all ? r.f() : m.f();
        // Smooth when shown smaller than it is; sharp pixels when larger.
        SDL_SetTextureScaleMode(win->hires, s >= dst.h / kScreenHeight ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        SDL_RenderTexture(rd, win->hires, &src, &dst);
        return;
    }
    const SDL_FRect src{0, which * static_cast<float>(kScreenHeight), static_cast<float>(kScreenWidth), static_cast<float>(kScreenHeight)};
    const SDL_FRect dst = m.f();
    SDL_RenderTexture(rd, win->texture, &src, &dst);
}

void draw_hint() {
    const float size = std::max(1.0f, std::floor(win->unit / 2));
    // With a gamepad (a handheld like the ROG Ally has no keyboard): its buttons.
    const bool pad = !win->pads.empty();
    const std::string hint = !win->notice.empty()           ? win->notice
                             : win->layout == Layout::Single
                                 ? (pad ? tr("L3: settings   R3: swap (held: top view)", "L3: Einstellungen   R3: tauschen (lang: Draufsicht)")
                                        : tr("F10: settings   Tab: swap   V: top view", "F10: Einstellungen   Tab: tauschen   V: Draufsicht"))
                                 : (pad ? tr("L3: settings", "L3: Einstellungen") : tr("F10: settings", "F10: Einstellungen"));
    const float w = (hint.size() + 2) * 8 * size, h = 8 * size * 2;
    const Rect m = middle43(win->big);
    SDL_SetRenderDrawBlendMode(win->renderer, SDL_BLENDMODE_BLEND);
    fill(m.x + 4 * size, m.y + m.h - h - 4 * size, w, h, {16, 20, 32, 200});
    text(m.x + 12 * size, m.y + m.h - h - 4 * size + 4 * size, hint, size);
}

// What is printed on the gamepad's button that is the DS's A or B now (with the "ds" layout the DS's A is the
// right button, "B" on Xbox pads and the ROG Ally); without a gamepad the keyboard's key (D, S).
std::string button_name(int ds_button) {
    if (win->pads.empty() || !win->pads.begin()->second.handle) return ds_button == kButtonA ? "D" : "S";
    SDL_GamepadButton button = SDL_GAMEPAD_BUTTON_EAST;
    for (SDL_GamepadButton b : {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH})
        if (pad_button(b) == ds_button) button = b;
    switch (SDL_GetGamepadButtonLabel(win->pads.begin()->second.handle, button)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return tr("Cross", "Kreuz");
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return tr("Circle", "Kreis");
        default: return button == SDL_GAMEPAD_BUTTON_EAST ? tr("Right", "Rechts") : tr("Bottom", "Unten");
    }
}

// The figure's challenge (challenge.hpp): its text box in the middle of the big picture, and in the
// castle's main hall the green stars so far, at the top in the middle (the game's own counters are at the
// sides).
void draw_challenge() {
    const Challenge& ch = challenge();
    if (!ch.enabled()) return;
    SDL_SetRenderDrawBlendMode(win->renderer, SDL_BLENDMODE_BLEND);
    const Rect m = middle43(win->big);
    const SDL_Color green{130, 235, 130, 255}, white{235, 235, 235, 255};
    if (const ChallengeBox& b = ch.box(); b.open) {
        const std::string a = button_name(kButtonA), no = button_name(kButtonB);
        std::vector<std::string> lines = b.lines;
        lines.push_back("");
        lines.push_back(b.no.empty() ? a + ": " + b.yes : a + ": " + b.yes + "    " + no + ": " + b.no);
        size_t chars = 0;
        for (const std::string& l : lines) chars = std::max(chars, l.size());
        const float fit = std::floor(m.w * 0.94f / ((static_cast<float>(chars) + 4) * 8));
        const float size = std::max(1.0f, std::min(std::floor(win->unit / 2), fit));
        const float lh = 12 * size, w = (static_cast<float>(chars) + 4) * 8 * size, h = (static_cast<float>(lines.size()) + 1) * lh;
        const float x = m.x + (m.w - w) / 2, y = m.y + (m.h - h) / 2;  // the middle: clear of the hint and the small picture
        fill(x - size, y - size, w + 2 * size, h + 2 * size, {110, 210, 110, 230});
        fill(x, y, w, h, {14, 34, 20, 235});
        for (size_t i = 0; i < lines.size(); ++i)
            text(x + 16 * size, y + 0.5f * lh + 2 * size + static_cast<float>(i) * lh, lines[i], size,
                 i == 0 || i + 1 == lines.size() ? green : white);
    }
    if (ch.sublevel() == Challenge::kMainHall && ch.record().green_stars > 0 && !win->touch_big && !win->panel) {
        const float size = std::max(1.0f, std::floor(win->unit / 2));
        const std::string s = tr("Green stars: ", "Gruene Sterne: ") + std::to_string(ch.record().green_stars);
        const float w = (static_cast<float>(s.size()) + 2) * 8 * size, h = 16 * size;
        fill(m.x + (m.w - w) / 2, m.y + 4 * size, w, h, {14, 34, 20, 200});
        text(m.x + (m.w - w) / 2 + 8 * size, m.y + 8 * size, s, size, green);
    }
}

// The window's picture: the screens as the layout puts them, the panel or the hint.
void draw_window() {
    SDL_Renderer* r = win->renderer;
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    if (win->layout == Layout::Dual) {
        draw_screen(0, win->big);
        draw_screen(1, win->small);
    } else {
        draw_screen(win->touch_big ? 1 : 0, win->big);
        // The small picture with a thin frame, so that it stands out from the big one.
        const float b = std::max(1.0f, std::round(SDL_GetWindowDisplayScale(win->window)));
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        fill(win->small.x - b, win->small.y - b, win->small.w + 2 * b, win->small.h + 2 * b, {200, 200, 210, 160});
        if (!win->touch_big && top_shown()) {
            // The top view, Mario in the middle: smooth when shown smaller than it is drawn.
            const SDL_FRect dst = middle43(win->small).f();
            SDL_SetTextureScaleMode(win->top_tex, win->top_scale * kScreenHeight >= dst.h ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
            SDL_RenderTexture(r, win->top_tex, nullptr, &dst);
        } else {
            draw_screen(win->touch_big ? 0 : 1, win->small);
        }
    }
    draw_challenge();
    if (win->panel) draw_panel();
    else if (Clock::now() < win->hint_until) draw_hint();
}

// 1 cm in window pixels: 96 dots per inch at 100 % display scaling, as Windows counts them.
float centimeter() {
    const float s = SDL_GetWindowDisplayScale(win->window);
    return 96.0f / 2.54f * (s > 0 ? s : 1.0f);
}

void layout() {
    int ow = kWidth, oh = kHeight;
    SDL_GetCurrentRenderOutputSize(win->renderer, &ow, &oh);
    follow_scene();
    if (win->layout == Layout::Dual) {
        win->unit = std::max(0.25f, std::min(static_cast<float>(ow) / kWidth, static_cast<float>(oh) / kHeight));
        const float ax = (ow - kWidth * win->unit) / 2, ay = (oh - kHeight * win->unit) / 2;
        win->big = {ax, ay, kScreenWidth * win->unit, kScreenHeight * win->unit};
        win->small = {ax, ay + kScreenHeight * win->unit, kScreenWidth * win->unit, kScreenHeight * win->unit};
        win->touch = win->small;
        panel_layout(win->big.x, win->big.y, win->big.w, win->big.h);
    } else {
        const float aspect = win->widescreen ? static_cast<float>(kWideWidth) / kScreenHeight : 4.0f / 3;
        const float bw = std::min(static_cast<float>(ow), oh * aspect), bh = bw / aspect;
        win->big = {(ow - bw) / 2, (oh - bh) / 2, bw, bh};
        const float m = centimeter();
        const float ph = std::max(48.0f, std::min(oh * win->map_size / 100.0f, (ow - m) * 0.75f)), pw = ph * 4 / 3;
        win->small = {std::max(0.0f, ow - m - pw), std::max(0.0f, oh - m - ph), pw, ph};
        win->unit = std::max(0.25f, bh / kScreenHeight);
        win->touch = win->touch_big ? middle43(win->big) : win->small;
        const Rect p = middle43(win->big);
        panel_layout(p.x, p.y, p.w, p.h);
    }
    apply_scale();
    apply_wide();
    apply_top();
}

void handle(SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: win->closed = true; break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:  // keys released elsewhere never arrive here
            win->keys.fill(false);
            win->mouse_down = false;
            win->touch_press = false;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const bool down = e.type == SDL_EVENT_KEY_DOWN;
            const SDL_Scancode k = e.key.scancode;
            if (down && k == SDL_SCANCODE_F10 && !e.key.repeat) {
                set_panel(!win->panel);
                break;
            }
            if (k == SDL_SCANCODE_TAB) {
                if (down && !e.key.repeat) swap_pictures();
                break;
            }
            if (win->panel) {  // the panel takes the arrow keys, Enter and Escape
                if (down && k == SDL_SCANCODE_UP) panel_nav(kNavUp);
                if (down && k == SDL_SCANCODE_DOWN) panel_nav(kNavDown);
                if (down && k == SDL_SCANCODE_LEFT) panel_nav(kNavLeft);
                if (down && k == SDL_SCANCODE_RIGHT) panel_nav(kNavRight);
                if (down && (k == SDL_SCANCODE_ESCAPE || k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER)) set_panel(false);
                if (k == SDL_SCANCODE_LEFT || k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_UP || k == SDL_SCANCODE_DOWN ||
                    k == SDL_SCANCODE_ESCAPE || k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER) {
                    win->redraw = true;
                    break;
                }
            }
            if (down && k == SDL_SCANCODE_F11 && !e.key.repeat) {
                set_fullscreen(!win->fullscreen, false);
            } else if (down && k == SDL_SCANCODE_F12 && !e.key.repeat) {
                win->snapshot = true;
            } else if (down && k == SDL_SCANCODE_F5 && !e.key.repeat) {  // edited replacement textures: look again
                const int n = tex3d::texture_pack_reload();
                win->notice = tr("Textures loaded again: ", "Texturen neu geladen: ") + std::to_string(n) +
                              (n == 1 ? tr(" picture", " Bild") : tr(" pictures", " Bilder"));
                win->hint_until = Clock::now() + std::chrono::seconds(3);
                win->redraw = true;
            } else if (down && k == SDL_SCANCODE_V && !e.key.repeat) {
                set_top_view(!win->top_view, true);
            } else if (down && k == SDL_SCANCODE_M && !e.key.repeat) {
                win->muted = !win->muted;
                if (win->audio) SDL_SetAudioStreamGain(win->audio, win->muted ? 0.0f : win->gain);
                log(win->muted ? "sound: off (M)" : "sound: on (M)");
            } else if (down && k == SDL_SCANCODE_ESCAPE && win->fullscreen) {
                set_fullscreen(false, false);
            }
            const int b = key_button(k);
            if (b >= 0) win->keys[b] = down;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (e.button.button != SDL_BUTTON_LEFT) break;
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            const float x = e.button.x, y = e.button.y;
            if (!down && win->dragging >= 0) {
                win->dragging = -1;
                break;
            }
            if (down && win->panel && Rect{win->panel_x, win->panel_y, win->panel_w, win->panel_h}.contains(x, y)) {
                for (int row = 0; row < kRows; ++row) {
                    if (!row_active(row)) continue;
                    if ((row == kRowResolution || row == kRowMap) && on_slider(row, x, y)) {
                        win->row = row;
                        win->dragging = row;
                        slide_to(row, x);
                    }
                    for (int i = 0; i < choice_count(row) && is_choice_row(row); ++i)
                        if (win->choices[row][i].contains(x, y)) {
                            win->row = row;
                            set_row_value(row, i);
                        }
                }
                win->redraw = true;
                break;  // the panel takes the click
            }
            win->mouse_down = down;
            // Not on the small picture while it shows the top view: the touchscreen is not there.
            win->touch_press = down && win->touch.contains(x, y) && (win->touch_big || !top_shown());
            win->mouse_x = x;
            win->mouse_y = y;
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            SDL_ConvertEventToRenderCoordinates(win->renderer, &e);
            if (win->dragging >= 0) slide_to(win->dragging, e.motion.x);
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
            // The sticks' buttons are the window's (no DS button is left over for them): the left one opens and
            // closes the panel, the right one swaps the pictures. A handheld without a keyboard needs them.
            const bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            const int gb = e.gbutton.button;
            if (gb == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
                if (down) set_panel(!win->panel);
                break;
            }
            if (gb == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {  // briefly: swap; held (frontend_update): the top view
                Pad& p = win->pads[e.gbutton.which];
                if (down) {
                    p.r3_held = true;
                    p.r3_long = false;
                    p.r3_down = Clock::now();
                } else if (p.r3_held) {
                    p.r3_held = false;
                    if (!p.r3_long) swap_pictures();
                }
                break;
            }
            if (win->panel) {  // the panel takes the gamepad: D-pad to choose, A or B (either place) to close
                if (!down) break;
                if (gb == SDL_GAMEPAD_BUTTON_DPAD_UP) panel_nav(kNavUp);
                else if (gb == SDL_GAMEPAD_BUTTON_DPAD_DOWN) panel_nav(kNavDown);
                else if (gb == SDL_GAMEPAD_BUTTON_DPAD_LEFT) panel_nav(kNavLeft);
                else if (gb == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) panel_nav(kNavRight);
                else if (gb == SDL_GAMEPAD_BUTTON_SOUTH || gb == SDL_GAMEPAD_BUTTON_EAST || gb == SDL_GAMEPAD_BUTTON_START ||
                         gb == SDL_GAMEPAD_BUTTON_BACK)
                    set_panel(false);
                break;
            }
            const int b = pad_button(gb);
            if (b >= 0) win->pads[e.gbutton.which].held[b] = down;
            break;
        }
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            Pad& p = win->pads[e.gaxis.which];
            switch (e.gaxis.axis) {
                case SDL_GAMEPAD_AXIS_LEFTX: p.axis_x = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_LEFTY: p.axis_y = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_RIGHTX: p.axis_rx = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_RIGHTY: p.axis_ry = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: p.trigger_l = e.gaxis.value; break;
                case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: p.trigger_r = e.gaxis.value; break;
                default: break;
            }
            // The left stick in the panel: one step each time it is pushed out of the middle.
            constexpr int kOut = 22000, kBack = 12000;
            const int ax = std::abs(p.axis_x), ay = std::abs(p.axis_y);
            int nav = p.nav;
            if (std::max(ax, ay) < kBack) nav = -1;
            else if (std::max(ax, ay) >= kOut) nav = ay >= ax ? (p.axis_y < 0 ? kNavUp : kNavDown) : (p.axis_x < 0 ? kNavLeft : kNavRight);
            if (nav != p.nav) {
                p.nav = nav;
                if (nav >= 0 && win->panel) panel_nav(nav);
            }
            break;
        }
        default: break;
    }
}

// The left stick as the D-pad: eight directions of 45 degrees each, from a third of the way out; (almost)
// all the way out it also holds Y, the DS's run button, if that is on, the scene is no menu or minigame
// and the game does not take the stick as its analog input (analog.hpp). The stick itself goes along
// (the one pushed furthest, if there are several gamepads), and the directions only it holds.
void stick_to_dpad(const Pad& p, InputState& s, const std::array<bool, kButtonCount>& others) {
    constexpr double kDead = 0.33, kRun = 0.87;
    const double x = p.axis_x / 32767.0, y = -p.axis_y / 32767.0;  // y up
    const double out = std::hypot(x, y);
    if (out > std::hypot(s.stick_x, s.stick_y)) {
        s.stick_x = static_cast<float>(std::clamp(x, -1.0, 1.0));
        s.stick_y = static_cast<float>(std::clamp(-y, -1.0, 1.0));
    }
    if (out < kDead) return;
    const int sector = (static_cast<int>(std::lround(std::atan2(y, x) / (std::acos(-1.0) / 4))) + 8) % 8;  // 0 right, counterclockwise
    static constexpr bool kRight8[8] = {true, true, false, false, false, false, false, true};
    static constexpr bool kUp8[8] = {false, true, true, true, false, false, false, false};
    static constexpr bool kLeft8[8] = {false, false, false, true, true, true, false, false};
    static constexpr bool kDown8[8] = {false, false, false, false, false, true, true, true};
    const bool dir[4] = {kRight8[sector], kLeft8[sector], kUp8[sector], kDown8[sector]};  // as stick_dpad
    for (int i = 0; i < 4; ++i) {
        if (!dir[i]) continue;
        s.held[kRight + i] = true;
        if (!others[kRight + i]) s.stick_dpad[i] = true;
    }
    if (win->stick_run && out >= kRun && !scene_wants_touch(current_scene().name) && !analog_live())
        s.held[kButtonY] = true;
}

InputState gather_raw() {
    InputState s;
    s.held = win->keys;
    constexpr int kTrigger = 8192;  // a quarter of the way
    std::array<bool, kButtonCount> others = win->keys;  // what is held besides the sticks
    for (const auto& [id, p] : win->pads)
        for (int b = 0; b < kButtonCount; ++b) others[b] = others[b] || p.held[b];
    for (const auto& [id, p] : win->pads) {
        if (win->panel) break;  // the panel has the gamepad
        for (int b = 0; b < kButtonCount; ++b) s.held[b] = s.held[b] || p.held[b];
        stick_to_dpad(p, s, others);
        const float rx = static_cast<float>(std::clamp(p.axis_rx / 32767.0, -1.0, 1.0));
        const float ry = static_cast<float>(std::clamp(-p.axis_ry / 32767.0, -1.0, 1.0));  // SDL: down positive
        if (std::hypot(rx, ry) > std::hypot(s.camera_x, s.camera_y)) {  // the right stick pushed furthest
            s.camera_x = rx;
            s.camera_y = ry;
        }
        if (p.trigger_l >= kTrigger) s.held[kButtonL] = true;
        if (p.trigger_r >= kTrigger) s.held[kButtonR] = true;
    }
    // Touch: the left button held on the touchscreen's picture (off its edges at the nearest edge). Dual:
    // over the lower screen, wherever it was pressed; Single: pressed on that picture.
    const Rect& t = win->touch;
    const float u = t.h / kScreenHeight;
    const bool touching = win->layout == Layout::Dual ? win->mouse_down && win->mouse_y >= t.y - 0.5f * u
                                                      : win->mouse_down && win->touch_press;
    if (touching && t.w > 0 && t.h > 0) {
        s.touching = true;
        s.touch_x = static_cast<int>((win->mouse_x - t.x) / t.w * kScreenWidth);
        s.touch_y = static_cast<int>((win->mouse_y - t.y) / t.h * kScreenHeight);
    }
    return s;
}

// The figure's challenge (challenge.hpp): while its box is open, A and B answer it (pressed after both were
// up once, so that the press that closed the game's own message does not answer it as well) and the game sees
// no input; during its level change neither; after an answer A and B stay hidden from the game until they are
// up again (the answer is no jump).
InputState gather() {
    InputState s = gather_raw();
    Challenge& ch = challenge();
    if (ch.box().open) {
        if (!win->box_seen) {
            win->box_seen = true;
            win->box_armed = false;
            win->redraw = true;
        }
        const bool a = s.held[kButtonA], b = s.held[kButtonB];
        if (!a && !b) {
            win->box_armed = true;
        } else if (win->box_armed) {
            ch.answer(a);
            win->box_seen = false;
            win->box_swallow = true;
            win->redraw = true;
        }
        return {};
    }
    win->box_seen = false;
    if (ch.blocks_input()) return {};
    if (win->box_swallow) {
        if (!s.held[kButtonA] && !s.held[kButtonB]) win->box_swallow = false;
        else s.held[kButtonA] = s.held[kButtonB] = false;
    }
    return s;
}

void show_frame() {
    win->shown_frame = screens.frame;
    layout();
    SDL_UpdateTexture(win->texture, nullptr, screens.top.data(), kScreenWidth * 4);
    const SDL_Rect lower = {0, kScreenHeight, kScreenWidth, kScreenHeight};
    SDL_UpdateTexture(win->texture, &lower, screens.bottom.data(), kScreenWidth * 4);
    if (hires_screen.scale > 0 && hires_screen.frame == screens.frame) {
        const int w = hires_screen.width * hires_screen.scale, h = kScreenHeight * hires_screen.scale;
        if (!win->hires || win->hires_w != w || win->hires_h != h) {
            if (win->hires) SDL_DestroyTexture(win->hires);
            win->hires = SDL_CreateTexture(win->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            win->hires_w = w;
            win->hires_h = h;
            if (!win->hires) log(std::string("window: no texture for ") + std::to_string(w) + "x" + std::to_string(h) + ": " + SDL_GetError());
        }
        if (win->hires) SDL_UpdateTexture(win->hires, nullptr, hires_screen.pixels.data(), w * 4);
    }
    win->top_fresh = false;
    if (win->top_active && top_screen.scale > 0 && top_screen.frame == screens.frame) {
        const int s = top_screen.scale;
        if (!win->top_tex || win->top_tex_size != s) {
            if (win->top_tex) SDL_DestroyTexture(win->top_tex);
            win->top_tex = SDL_CreateTexture(win->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kScreenWidth * s,
                                             kScreenHeight * s);
            win->top_tex_size = s;
            if (!win->top_tex) log(std::string("window: no texture for the top view: ") + SDL_GetError());
        }
        if (win->top_tex) {
            SDL_UpdateTexture(win->top_tex, nullptr, top_screen.pixels.data(), kScreenWidth * s * 4);
            win->top_fresh = true;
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
        win->drawn_by_gpu = st.gpu_frames - win->last_stats.gpu_frames > frames / 2;
        win->last_stats = st;
        const double compose = gpu2d_hires_compose_ms();
        win->compose_ms = win->fps_frames ? (compose - win->last_compose_ms) / static_cast<double>(win->fps_frames) : 0;
        win->last_compose_ms = compose;
        const double fps = static_cast<double>(win->fps_frames) / seconds;
        if (win->resolution == 0 && !win->closed) {
            AutoScaleSample sample;
            sample.fps = fps;
            sample.wait_ms = win->wait_ms;
            sample.compose_ms = win->compose_ms;
            sample.draw_ms = win->draw_ms;
            sample.scale = win->scale;
            sample.wanted = auto_wanted();
            if (const int change = win->auto_scale.step(sample)) {
                char why[160];
                std::snprintf(why, sizeof why, "window: Auto %s to %dx at most (%.0f FPS, %.1f ms waiting, %.1f ms mixing, %.1f ms drawing)",
                              change < 0 ? "lowered" : "tries", win->auto_scale.limit, fps, win->wait_ms, win->compose_ms,
                              win->draw_ms);
                log(why);
                apply_scale();
            }
        }
        char title[128];
        std::snprintf(title, sizeof title, tr("SM64DS-Recomp - %.0f FPS - 3D %dx%s%s  (F10: settings%s)",
                                              "SM64DS-Recomp - %.0f FPS - 3D %dx%s%s  (F10: Einstellungen%s)"),
                      fps, win->scale, win->resolution == 0 ? " (Auto)" : "", win->wide ? " 16:9" : "",
                      win->layout == Layout::Single ? tr(", Tab: swap", ", Tab: tauschen") : "");
        SDL_SetWindowTitle(win->window, title);
        win->fps_frames = 0;
        win->fps_start = now;
    }
}

}  // namespace

bool frontend_available() { return true; }
void open_audio(int volume);

// The game started again (another language, frontend_restart_requested): the window stays as it is, with
// what was chosen in it; what it had told the runtime the reset took back, so it tells it again.
void reopen(const FrontendOptions& options) {
    win->running_language = win->game_language = options.game_language;
    win->restart = false;
    win->shown_frame = 0;
    win->scale = 0;  // apply_scale sets the 3D engine's again
    win->wide = false;
    win->a_top = screens.a_top;
    win->a_top_frames = 0;
    win->scene_seen = scene_changes();
    win->swapped = false;
    win->touch_press = false;
    win->top_active = false;
    win->top_scale = 0;
    win->top_fresh = false;
    win->keys.fill(false);
    for (auto& [id, p] : win->pads) p.held.fill(false);
    set_analog_enabled(win->analog);
    set_camera_invert(win->camera_invert);
    gpu3d_set_hires_renderer(win->gpu && gl_context ? gl_draw : nullptr);
    win->notice = std::string(tr("Game text: ", "Spieltext: ")) + game_language_name(options.game_language);
    win->hint_until = Clock::now() + std::chrono::seconds(4);
    win->redraw = true;
    log(std::string("window: kept for the game started again, in ") + game_language_name(options.game_language));
    show_frame();
}

bool frontend_open(const FrontendOptions& options) {
    if (win) {
        reopen(options);
        return true;
    }
    set_ui_lang(options.ui_lang);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        log(std::string("window: SDL could not start: ") + SDL_GetError());
        return false;
    }
    // The window's size in DS pixels: Single the big picture (16:9 or 4:3), Dual both screens.
    const bool single = options.layout == Layout::Single;
    const int base_w = single ? (options.widescreen ? kWideWidth : kScreenWidth) : kWidth;
    const int base_h = single ? kScreenHeight : kHeight;
    int scale = options.scale;
    if (scale <= 0) {  // as large as fits the usable area of the main display (Single at most 4, Dual 3)
        scale = 2;
        SDL_Rect area;
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area))
            scale = std::clamp(std::min((area.h - 60) / base_h, (area.w - 20) / base_w), 1, single ? 4 : 3);
    }
    win = new Window;
    if (!SDL_CreateWindowAndRenderer("SM64DS-Recomp", base_w * scale, base_h * scale, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win->window,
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
    win->fullscreen = options.fullscreen;
    if (options.fullscreen) SDL_SetWindowFullscreen(win->window, true);
    win->pad_layout = options.pad;
    win->analog = options.analog;
    set_analog_enabled(options.analog);
    win->stick_run = options.stick_run;
    win->camera_invert = options.camera_invert;
    set_camera_invert(options.camera_invert);
    win->top_view = options.top_view;
    win->top_zoom = std::clamp(options.top_zoom, 0, 2);
    win->top_turn = options.top_turn;
    win->gpu = options.gpu;
    win->running_language = win->game_language = options.game_language;
    gl_open(options.gpu);
    win->fps_start = std::chrono::steady_clock::now();
    win->resolution = std::clamp(options.resolution, 0, kMaxRenderScale);
    win->layout = options.layout;
    win->widescreen = options.widescreen;
    win->map_size = std::clamp(options.map_size, kMapSizeMin, kMapSizeMax);
    win->settings_file = options.settings_file;
    win->scale = 0;  // apply_scale sets it
    win->scene_seen = scene_changes();
    win->a_top = screens.a_top;
    win->hint_until = Clock::now() + std::chrono::seconds(8);
    win->notice = options.start_notice;
    const char* name = SDL_GetRendererName(win->renderer);
    log(std::string("window: ") + std::to_string(base_w * scale) + "x" + std::to_string(base_h * scale) + ", renderer " +
        (name ? name : "?") + ", layout " + (single ? "single" : "dual") + (single ? (win->widescreen ? " 16:9" : " 4:3") : "") +
        (single ? ", small picture " + map_text(win->map_size) + " of the height" : "") + ", gamepad " +
        (win->pad_layout == PadLayout::Xbox ? "xbox" : "ds") + (win->analog ? ", stick analog" : ", stick 8 directions") +
        (!win->analog && win->stick_run ? ", stick runs" : "") + (win->camera_invert ? ", camera inverted" : "") +
        (win->top_view ? std::string(", top view ") + (win->top_zoom == 0 ? "near" : win->top_zoom == 2 ? "far" : "middle") +
                             (win->top_turn ? " turning" : " fixed")
                       : "") +
        (!win->gpu ? ", 3D by the processor" : gl_context ? ", 3D by the graphics card" : ", 3D by the processor (no OpenGL)") +
        ", language " + ui_lang_key(ui_lang()) + ", game text " + game_language_key(win->game_language));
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
        for (auto& [id, p] : win->pads)
            if (p.r3_held && !p.r3_long && now - p.r3_down >= kLongPress) {
                p.r3_long = true;
                set_top_view(!win->top_view, true);
            }
        apply_input(gather());
        if (std::string n = challenge().take_notice(); !n.empty()) {  // the figure's challenge
            win->notice = n;
            win->hint_until = now + std::chrono::seconds(5);
            win->redraw = true;
        }
    }
    if (screens.frame != win->shown_frame) {
        show_frame();
    } else if (win->redraw || (win->hint_until != Clock::time_point{} && now >= win->hint_until)) {
        // The panel changed (or the hint is over) while no new frame came: the game may be paused.
        if (now >= win->hint_until) {
            win->hint_until = {};
            win->notice.clear();
        }
        layout();
        draw_window();
        SDL_RenderPresent(win->renderer);
        win->redraw = false;
    }
    return !win->closed;
}

bool frontend_restart_requested(int& game_language) {
    if (!win || !win->restart) return false;
    win->restart = false;
    game_language = win->game_language;
    return true;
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
    const Slider& s = win->sliders[kRowResolution];
    x0 = s.x0;
    x1 = s.x1;
    y = (s.y0 + s.y1) / 2;
    resolution = win->resolution;
    return true;
}

bool frontend_view(FrontendView& v) {
    if (!win) return false;
    auto put = [](float* out, const Rect& r) {
        out[0] = r.x;
        out[1] = r.y;
        out[2] = r.w;
        out[3] = r.h;
    };
    put(v.big, win->big);
    put(v.small, win->small);
    put(v.touch, win->touch);
    v.touch_big = win->touch_big;
    v.wide = win->wide;
    v.layout = win->layout;
    v.map_size = win->map_size;
    v.pad = win->pad_layout;
    v.analog = win->analog;
    v.stick_run = win->stick_run;
    v.camera_invert = win->camera_invert;
    v.top_view = win->top_view;
    v.top_zoom = win->top_zoom;
    v.top_turn = win->top_turn;
    v.top_shown = win->layout == Layout::Single && !win->touch_big && top_shown();
    v.ui_lang = ui_lang();
    v.game_language = win->game_language;
    v.restart_pending = win->game_language != win->running_language;
    v.gpu = win->gpu;
    v.gpu_usable = gl_usable();
    v.fullscreen = win->fullscreen;
    v.panel = win->panel;
    v.row = win->row;
    v.notice = Clock::now() < win->hint_until ? win->notice : std::string();
    for (int row = 0; row < kRows; ++row) put(v.rows[row], win->panel ? win->rows[row] : Rect{});
    return true;
}

void frontend_close() {
    if (!win) return;
    if (win->audio) {
        SDL_DestroyAudioStream(win->audio);
        if (win->audio_dropped) log("sound: " + std::to_string(win->audio_dropped) + " pieces of sound dropped");
    }
    save_changed();
    gl_close();
    gpu3d_set_hires_scale(1);
    gpu3d_set_wide(false);
    gpu3d_set_top_view(false, 1);
    top_view_configure(false, TopZoom::Middle, true);
    const TopViewStats ts = top_view_stats();
    if (ts.cameras)
        log("top view: " + std::to_string(ts.cameras) + " camera frames, " + std::to_string(ts.matrices) + " views from above, " +
            std::to_string(ts.other_views) + " other views, " + std::to_string(ts.drawn_anyway) + " actors drawn although out of sight");
    for (auto& [id, p] : win->pads)
        if (p.handle) SDL_CloseGamepad(p.handle);
    if (win->hires) SDL_DestroyTexture(win->hires);
    if (win->top_tex) SDL_DestroyTexture(win->top_tex);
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
bool frontend_restart_requested(int&) { return false; }
bool frontend_snapshot_requested() { return false; }
void frontend_audio(const std::vector<int16_t>&) {}
void frontend_close() {}
std::vector<uint32_t> frontend_capture(int& width, int& height) {
    width = height = 0;
    return {};
}
bool frontend_slider(float&, float&, float&, int&) { return false; }
bool frontend_view(FrontendView&) { return false; }

}  // namespace ds

#endif
