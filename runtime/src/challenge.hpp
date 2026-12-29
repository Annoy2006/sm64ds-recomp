// The figure's challenge: talk to a Toad in the castle's main hall (Castle 1F, sublevel 2; with a replacement
// model it is the user's own figure) and it offers a challenge in the window's own text box: beat King
// Bob-omb without taking damage. Yes takes Mario straight into Bob-omb Battlefield, star 1, without the star
// select. Won, the figure gives a green star at the next talk: a Power Star of the game (actor 0xb2, as a
// Toad's own star) with star number 8, for which the game's save has no place, drawn green; collecting it
// counts in the program's own collection (green_stars.txt next to the save file). The game's save is not
// touched (star numbers 0-7 are a course's stars; daStar_c::Collect saves only those, and a bit 8 would not
// fit into the save's byte either).
//
// Hooks (config/overrides.txt), with the layout of the tangosdev decomp (EU, the decomp config's):
// - daKinopio_c::SetState (ov085, 0x02129524) at its start: r0 the Toad, r1 the new state; from 1 (talk) to
//   0 (wait) the talk has ended (St_Talk_Main after Message::EndTalk).
// - daKinopio_c::Behavior (ov085, 0x02129878) at its start: where the challenge calls the game (the level
//   change, the green star), in an actor's frame as the Toad does for its own star.
// - GiveHealth (0x0202a814) at its start: r1 < 0 is damage (daPly_c::TakeDamage through Heal).
// - daBombking_c::EnterDefeated (ov078, 0x02123a3c) at its start: King Bob-omb is beaten.
// - dScStage_c::Behavior (0x0202bbbc) at its end: with a level change pending into a course from the castle
//   the stage asks for the star select (scene 4) each frame; during the challenge's change it becomes the
//   course itself (scene 3), as the star select would start it. The scene hook (scene.hpp) does the same at
//   the start of each frame and follows the level.
// - daStar_c::Collect (ov002, 0x020e8ef0) before and after: the green star taken (Collect returned 1).
// - daStar_c::Render (ov002, 0x020eacf4) before and after: the green star's vertices tinted green
//   (gpu3d_set_tint, in order with its display lists).
// The level change is the game's own: LoadLevelNoReturn(6, 0, 1, 0) as the castle's doors and the title's
// level list call it, then StartExitFaderWipe(6) as the doors do. Before the first use the hooks check that
// GiveHealth and LoadLevelNoReturn hold the addresses they use (gPlayerHealth, gCheckpointSublevel) in their
// literal pools; otherwise the challenge stays off.
//
// The hooks, the window and the game all run on the game's thread (the window in the poll hook).
#pragma once

#include "recomp/ops.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

namespace ds {

// The challenge's result, kept in the file: open (not won yet), won (the green star not taken yet), claimed.
enum class ChallengeResult : uint8_t { Open, Won, Claimed };

// What the file keeps.
struct ChallengeRecord {
    int green_stars = 0;
    ChallengeResult bobomb = ChallengeResult::Open;
};
std::string challenge_record_text(const ChallengeRecord& r);
// False (and `r` unchanged) on a line it does not understand.
bool challenge_record_parse(const std::string& text, ChallengeRecord& r);

// The window's text box.
struct ChallengeBox {
    bool open = false;
    std::vector<std::string> lines;  // in the program's language, ASCII (the window's font)
    std::string yes, no;             // what A and B do; `no` empty: A (or B) only closes it, with `yes`
};

// What the challenge asks the game for, in the Toad's Behavior.
enum class ChallengeAction : uint8_t { None, StartLevel, SpawnStar };

enum class ChallengePhase : uint8_t {
    Idle,      // nothing going on (maybe a box open)
    Starting,  // the level change asked for (or done): waiting for Bob-omb Battlefield
    Running,   // in Bob-omb Battlefield
};

// The challenge's logic without the game: the hooks feed it what they see; tests drive it directly.
class Challenge {
public:
    // The file (empty: no file, nothing kept; the challenge is on only with a file, and only with a window).
    void open(const std::filesystem::path& file);
    void close();
    bool enabled() const { return enabled_; }
    void set_enabled(bool on) { enabled_ = on; }

    // A Toad's talk ended in `sublevel`, the Toad at `pos` (fx32 world units) in area `area`.
    void talk_ended(int sublevel, const std::array<int32_t, 3>& pos, int area);
    // The window's answer to the box: A (yes / OK) or B (no / OK).
    void answer(bool yes);
    // Each frame (the scene hook): the current level, -1 if none.
    void frame(int sublevel);
    void damage(int sublevel, int amount);
    void king_defeated(int sublevel);
    // The action the hooks are to do now (in the Toad's Behavior), and that they did it (`uid`: the star
    // Spawn returned, 0 if it failed).
    ChallengeAction pending() const { return action_; }
    const std::array<int32_t, 3>& star_pos() const { return star_pos_; }
    int star_area() const { return star_area_; }
    void level_started(bool ok);
    void star_spawned(uint32_t uid);
    // daStar_c::Collect returned true for the star with `uid`.
    void star_collected(uint32_t uid);
    uint32_t green_star() const { return green_uid_; }

    // During the level change and while the box is open the window keeps the game's buttons up.
    bool blocks_input() const { return box_.open || (phase_ == ChallengePhase::Starting && level_called_); }
    // During the challenge's level change the stage is to start the course itself (no star select).
    bool skip_star_select() const { return phase_ == ChallengePhase::Starting && level_called_; }
    const ChallengeBox& box() const { return box_; }
    ChallengePhase phase() const { return phase_; }
    bool damaged() const { return damaged_; }
    const ChallengeRecord& record() const { return record_; }
    int sublevel() const { return sublevel_; }
    // A line for the window's notice (in the program's language), once; empty if none.
    std::string take_notice();

    // The levels: the castle's main hall (Castle 1F) and Bob-omb Battlefield.
    static constexpr int kMainHall = 2, kBobomb = 6;
    // Frames the level change may take before the challenge gives up (10 s).
    static constexpr int kStartFrames = 600;

private:
    void save();
    void offer();
    void notice(const std::string& s) { notice_ = s; }

    bool enabled_ = false;
    std::filesystem::path file_;
    ChallengeRecord record_;
    ChallengeBox box_;
    bool reward_box_ = false;  // the box gives the green star
    ChallengePhase phase_ = ChallengePhase::Idle;
    ChallengeAction action_ = ChallengeAction::None;
    bool level_called_ = false;
    int start_frames_ = 0;
    bool damaged_ = false;
    int sublevel_ = -1;
    std::array<int32_t, 3> star_pos_{};
    int star_area_ = -1;
    uint32_t green_uid_ = 0;
    std::string notice_;
};

// The one the hooks and the window use.
Challenge& challenge();

// Calls the game's ARM function at `addr` from a hook: r0-r3 from `regs`, `stack` words at the stack pointer
// call_game_sp gives (below the caller's, 8-aligned, with room). Returns r0; every register and flag is as
// before afterwards.
uint32_t call_game(recomp::Cpu& cpu, uint32_t addr, std::initializer_list<uint32_t> regs,
                   std::initializer_list<uint32_t> stack = {});
uint32_t call_game_sp(const recomp::Cpu& cpu, size_t stack_words);

// Whether the game's code holds what the hooks expect (the literal pools above); checked once, true after a
// good check. challenge_check_reset makes the next hook check again (tests).
bool challenge_code_ok(recomp::Cpu& cpu);
void challenge_check_reset();

// The addresses (EU, the decomp config's).
inline constexpr uint32_t kCurrentSublevel = 0x0209f2f8;  // s8
inline constexpr uint32_t kNextSublevel = 0x02092110;     // s8, -1: no change pending
inline constexpr uint32_t kCheckpointSublevel = 0x02092118;
inline constexpr uint32_t kNextSceneId = 0x02092664;      // u16, 0x187: none
inline constexpr uint32_t kPlayerHealth = 0x02092144;     // s16[4]
inline constexpr uint32_t kGiveHealth = 0x0202a814, kGiveHealthSize = 0x3c;
inline constexpr uint32_t kLoadLevelNoReturn = 0x0202acc0, kLoadLevelNoReturnSize = 0x3c;
inline constexpr uint32_t kStartExitFaderWipe = 0x020298fc;
inline constexpr uint32_t kActorSpawn = 0x02010e2c;       // dActor_c::Spawn(id, param, pos&, rot*, area, death)
inline constexpr uint32_t kSceneStage = 3, kSceneStarSelect = 4;
inline constexpr uint32_t kActorStar = 0xb2;
// The green star's param1: star number 8 (no place in the save), kind 2 (a Toad's star: it rises and flies
// out, STATE_LAUNCH).
inline constexpr uint32_t kGreenStarParam = 0x28;
inline constexpr int32_t kStarAbove = 0xc8000;  // 200 units above the Toad, as its own star
// Offsets: an actor's uniqueID, position, area; a Toad's state.
inline constexpr uint32_t kActorUid = 0x04, kActorPos = 0x5c, kActorArea = 0xcc, kToadState = 0x1fc;

}  // namespace ds

// config/overrides.txt
void hle_toad_state(recomp::Cpu& cpu);         // daKinopio_c::SetState, entry
void hle_toad_behavior(recomp::Cpu& cpu);      // daKinopio_c::Behavior, entry
void hle_give_health(recomp::Cpu& cpu);        // GiveHealth, entry
void hle_king_defeated(recomp::Cpu& cpu);      // daBombking_c::EnterDefeated, entry
void hle_stage_behavior_after(recomp::Cpu& cpu);  // dScStage_c::Behavior, return
void hle_star_collect_before(recomp::Cpu& cpu);   // daStar_c::Collect, entry
void hle_star_collect_after(recomp::Cpu& cpu);    // daStar_c::Collect, return
void hle_star_render_before(recomp::Cpu& cpu);    // daStar_c::Render, entry
void hle_star_render_after(recomp::Cpu& cpu);     // daStar_c::Render, return
// The scene hook's part (scene.cpp): each frame.
void challenge_scene_frame(recomp::Cpu& cpu);
