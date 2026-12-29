#include "challenge.hpp"

#include "gpu3d.hpp"
#include "lang.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace ds {

namespace {

const char* result_key(ChallengeResult r) {
    switch (r) {
        case ChallengeResult::Won: return "won";
        case ChallengeResult::Claimed: return "claimed";
        default: return "open";
    }
}

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

Challenge the_challenge;

// call_game's return address: none of the game's (returns are plain returns in the generated code).
constexpr uint32_t kReturnMark = 0xFFFF0B10u;

int sublevel_now(recomp::Cpu& cpu) { return static_cast<int8_t>(recomp::read8(cpu, kCurrentSublevel)); }

int code_check = 0;  // 0 not yet, 1 good, -1 bad

// Whether the words of a function (and a little after it) hold `value`: its literal pool.
bool pool_holds(recomp::Cpu& cpu, uint32_t addr, uint32_t size, uint32_t value) {
    for (uint32_t a = addr; a < addr + size + 0x10; a += 4)
        if (cpu_readable(a) && recomp::read32(cpu, a) == value) return true;
    return false;
}

uint32_t star_self = 0;  // daStar_c::Collect's star, between its two hooks
bool tinting = false;

}  // namespace

std::string challenge_record_text(const ChallengeRecord& r) {
    std::ostringstream out;
    out << "# SM64DS-Recomp: the green stars from the figure's challenges (the game's save is not touched).\n"
        << "green_stars=" << r.green_stars << "\n"
        << "king_bobomb=" << result_key(r.bobomb) << "\n";
    return out.str();
}

bool challenge_record_parse(const std::string& text, ChallengeRecord& r) {
    ChallengeRecord out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return false;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (key == "green_stars") {
            if (value.empty() || value.size() > 6 || value.find_first_not_of("0123456789") != std::string::npos) return false;
            out.green_stars = std::stoi(value);
        } else if (key == "king_bobomb") {
            if (value == "open") out.bobomb = ChallengeResult::Open;
            else if (value == "won") out.bobomb = ChallengeResult::Won;
            else if (value == "claimed") out.bobomb = ChallengeResult::Claimed;
            else return false;
        }  // other keys: from a later version, kept out of the way
    }
    r = out;
    return true;
}

// ---- The logic ------------------------------------------------------------------------------------------

void Challenge::open(const std::filesystem::path& file) {
    *this = Challenge{};
    file_ = file;
    enabled_ = !file.empty();
    if (!enabled_) return;
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        std::ifstream in(file, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        if (!challenge_record_parse(text.str(), record_))
            log("challenge: " + path_text(file) + " not understood, starting from 0 green stars (the file stays until a star is taken)");
    }
    log("challenge: on, green stars " + std::to_string(record_.green_stars) + ", King Bob-omb " + result_key(record_.bobomb) +
        " (" + path_text(file) + ")");
}

void Challenge::close() { *this = Challenge{}; }

void Challenge::save() {
    if (file_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    std::ofstream out(file_, std::ios::binary | std::ios::trunc);
    out << challenge_record_text(record_);
    if (!out) log("challenge: cannot write " + path_text(file_));
}

void Challenge::offer() {
    box_ = {};
    box_.open = true;
    box_.lines = {tr("Challenge!", "Challenge!"), tr("Beat King Bob-omb without", "Besiege Koenig Bob-omb, ohne"),
                  tr("taking any damage.", "Schaden zu nehmen.")};
    box_.lines.push_back(record_.bobomb == ChallengeResult::Claimed
                             ? tr("(You already have its green star.)", "(Den gruenen Stern dafuer hast du schon.)")
                             : tr("Win and you get a green star!", "Gewinnst du, kriegst du einen gruenen Stern!"));
    box_.lines.push_back(tr("Up for it?", "Hast du Bock?"));
    if (record_.green_stars > 0)
        box_.lines.push_back(tr("Green stars: ", "Gruene Sterne: ") + std::to_string(record_.green_stars));
    box_.yes = tr("Yes, let's go!", "Ja, los!");
    box_.no = tr("No", "Nein");
}

void Challenge::talk_ended(int sublevel, const std::array<int32_t, 3>& pos, int area) {
    sublevel_ = sublevel;
    if (!enabled_ || sublevel != kMainHall || box_.open || phase_ != ChallengePhase::Idle || action_ != ChallengeAction::None)
        return;
    if (green_uid_ != 0) return;  // its green star is out already
    star_pos_ = {pos[0], pos[1] + kStarAbove, pos[2]};
    star_area_ = area;
    if (record_.bobomb == ChallengeResult::Won) {
        box_ = {};
        box_.open = true;
        box_.lines = {tr("Great! You beat King Bob-omb", "Super! Du hast Koenig Bob-omb"),
                      tr("without taking any damage.", "ohne Schaden besiegt."), tr("Here is your green star!", "Hier ist dein gruener Stern!")};
        box_.yes = tr("Thanks!", "Danke!");
        reward_box_ = true;
        log("challenge: the figure gives the green star");
    } else {
        offer();
        reward_box_ = false;
        log("challenge: the figure offers King Bob-omb without damage");
    }
}

void Challenge::answer(bool yes) {
    if (!box_.open) return;
    box_.open = false;
    if (reward_box_) {
        reward_box_ = false;
        action_ = ChallengeAction::SpawnStar;
        return;
    }
    if (!yes) {
        log("challenge: declined");
        return;
    }
    log("challenge: accepted, into Bob-omb Battlefield, star 1");
    phase_ = ChallengePhase::Starting;
    action_ = ChallengeAction::StartLevel;
    level_called_ = false;
    start_frames_ = 0;
    damaged_ = false;
}

void Challenge::level_started(bool ok) {
    if (action_ != ChallengeAction::StartLevel) return;
    action_ = ChallengeAction::None;
    start_frames_ = 0;
    if (ok) {
        level_called_ = true;
        return;
    }
    phase_ = ChallengePhase::Idle;
    notice(tr("The challenge could not start.", "Die Challenge liess sich nicht starten."));
}

void Challenge::star_spawned(uint32_t uid) {
    if (action_ != ChallengeAction::SpawnStar) return;
    action_ = ChallengeAction::None;
    green_uid_ = uid;
    if (uid == 0) {
        log("challenge: the green star could not be spawned");
        notice(tr("The green star could not appear. Talk to the figure again.",
                  "Der gruene Stern konnte nicht erscheinen. Sprich die Figur nochmal an."));
    } else {
        log("challenge: green star out (actor " + std::to_string(uid) + ")");
    }
}

void Challenge::star_collected(uint32_t uid) {
    if (uid == 0 || uid != green_uid_) return;
    green_uid_ = 0;
    ++record_.green_stars;
    record_.bobomb = ChallengeResult::Claimed;
    save();
    log("challenge: green star taken, now " + std::to_string(record_.green_stars));
    notice(tr("Green star! You now have ", "Gruener Stern! Du hast jetzt ") + std::to_string(record_.green_stars) + ".");
}

void Challenge::frame(int sublevel) {
    if (sublevel != sublevel_) {
        if (sublevel != kMainHall) green_uid_ = 0;  // gone with the room
        if (box_.open) box_.open = false, reward_box_ = false;
        if (action_ == ChallengeAction::SpawnStar) action_ = ChallengeAction::None;
        sublevel_ = sublevel;
    }
    switch (phase_) {
        case ChallengePhase::Starting:
            if (level_called_ && sublevel == kBobomb) {
                phase_ = ChallengePhase::Running;
                damaged_ = false;
                log("challenge: running");
                notice(tr("Challenge: beat King Bob-omb without damage - go!", "Challenge: Koenig Bob-omb ohne Schaden besiegen - los!"));
            } else if (++start_frames_ > kStartFrames) {
                log("challenge: Bob-omb Battlefield did not come, given up");
                phase_ = ChallengePhase::Idle;
                action_ = ChallengeAction::None;
                level_called_ = false;
                notice(tr("The challenge could not start.", "Die Challenge liess sich nicht starten."));
            }
            break;
        case ChallengePhase::Running:
            if (sublevel != kBobomb) {
                phase_ = ChallengePhase::Idle;
                log(std::string("challenge: left Bob-omb Battlefield") + (damaged_ ? " (lost)" : " (stopped)"));
                if (!damaged_) notice(tr("Challenge stopped.", "Challenge abgebrochen."));
            }
            break;
        default: break;
    }
}

void Challenge::damage(int sublevel, int amount) {
    if (phase_ != ChallengePhase::Running || sublevel != kBobomb || amount >= 0 || damaged_) return;
    damaged_ = true;
    log("challenge: damage (" + std::to_string(amount) + "), lost");
    notice(tr("Damage! The challenge is lost. Try again at the figure.", "Schaden! Die Challenge ist verloren. Versuch es nochmal bei der Figur."));
}

void Challenge::king_defeated(int sublevel) {
    if (phase_ != ChallengePhase::Running || sublevel != kBobomb) return;
    phase_ = ChallengePhase::Idle;
    if (damaged_) {
        log("challenge: King Bob-omb beaten with damage");
        notice(tr("King Bob-omb beaten, but with damage. Try again!", "Koenig Bob-omb besiegt, aber mit Schaden. Versuch es nochmal!"));
        return;
    }
    log("challenge: won");
    if (record_.bobomb == ChallengeResult::Claimed) {
        notice(tr("Done! (You already have its green star.)", "Geschafft! (Den gruenen Stern dafuer hast du schon.)"));
        return;
    }
    record_.bobomb = ChallengeResult::Won;
    save();
    notice(tr("Done! Get your green star from the figure.", "Geschafft! Hol dir bei der Figur deinen gruenen Stern."));
}

std::string Challenge::take_notice() { return std::exchange(notice_, {}); }

Challenge& challenge() { return the_challenge; }

// ---- Calling the game -----------------------------------------------------------------------------------

uint32_t call_game_sp(const recomp::Cpu& cpu, size_t stack_words) {
    return (cpu.r[13] - 0x40u - 4u * static_cast<uint32_t>(stack_words)) & ~7u;
}

uint32_t call_game(recomp::Cpu& cpu, uint32_t addr, std::initializer_list<uint32_t> regs, std::initializer_list<uint32_t> stack) {
    const recomp::Cpu saved = cpu;
    const uint32_t sp = call_game_sp(cpu, stack.size());
    uint32_t a = sp;
    for (uint32_t w : stack) {
        recomp::write32(cpu, a, w);
        a += 4;
    }
    unsigned i = 0;
    for (uint32_t r : regs)
        if (i < 4) cpu.r[i++] = r;
    cpu.r[13] = sp;
    cpu.r[14] = kReturnMark;
    cpu.cpsr_ctrl &= ~0x20u;  // ARM
    recomp::call(cpu, addr & ~1u);
    const uint32_t result = cpu.r[0];
    const uint32_t poll = cpu.poll_pending;
    cpu = saved;
    cpu.poll_pending |= poll;
    return result;
}

bool challenge_code_ok(recomp::Cpu& cpu) {
    if (code_check == 0) {
        const bool health = pool_holds(cpu, kGiveHealth, kGiveHealthSize, kPlayerHealth);
        const bool level = pool_holds(cpu, kLoadLevelNoReturn, kLoadLevelNoReturnSize, kCheckpointSublevel);
        code_check = health && level ? 1 : -1;
        log(code_check > 0 ? "challenge: the game's code is as expected"
                           : std::string("challenge: off, the game's code is not as expected (") + (health ? "" : "GiveHealth ") +
                                 (level ? "" : "LoadLevelNoReturn ") + "differ)");
        if (code_check < 0) the_challenge.set_enabled(false);
    }
    return code_check > 0;
}

void challenge_check_reset() {
    code_check = 0;
    star_self = 0;
    tinting = false;
}

}  // namespace ds

using namespace ds;

namespace {
bool active(recomp::Cpu& cpu) { return the_challenge.enabled() && challenge_code_ok(cpu); }
}  // namespace

void hle_toad_state(recomp::Cpu& cpu) {
    const uint32_t toad = cpu.r[0], next = cpu.r[1];
    if (!active(cpu) || !cpu_readable(toad) || !cpu_readable(toad + kToadState)) return;
    if (recomp::read32(cpu, toad + kToadState) != 1 || next != 0) return;
    const std::array<int32_t, 3> pos = {static_cast<int32_t>(recomp::read32(cpu, toad + kActorPos)),
                                        static_cast<int32_t>(recomp::read32(cpu, toad + kActorPos + 4)),
                                        static_cast<int32_t>(recomp::read32(cpu, toad + kActorPos + 8))};
    the_challenge.talk_ended(sublevel_now(cpu), pos, static_cast<int8_t>(recomp::read8(cpu, toad + kActorArea)));
}

void hle_toad_behavior(recomp::Cpu& cpu) {
    if (!active(cpu)) return;
    switch (the_challenge.pending()) {
        case ChallengeAction::StartLevel: {
            // As the castle's doors: the level (Bob-omb Battlefield, entrance 0, star 1, load mode 0), then
            // the exit wipe. The stage asks for the star select; the stage hook makes it the course.
            call_game(cpu, kLoadLevelNoReturn, {static_cast<uint32_t>(Challenge::kBobomb), 0, 1, 0});
            call_game(cpu, kStartExitFaderWipe, {6});
            const bool ok = static_cast<int8_t>(recomp::read8(cpu, kNextSublevel)) == Challenge::kBobomb;
            log(std::string("challenge: level change ") + (ok ? "asked for" : "not taken"));
            the_challenge.level_started(ok);
            break;
        }
        case ChallengeAction::SpawnStar: {
            const auto& p = the_challenge.star_pos();
            const uint32_t sp = call_game_sp(cpu, 5);
            const uint32_t star = call_game(cpu, kActorSpawn, {kActorStar, kGreenStarParam, sp + 8, 0},
                                            {static_cast<uint32_t>(the_challenge.star_area()), 0xFFFFFFFFu,
                                             static_cast<uint32_t>(p[0]), static_cast<uint32_t>(p[1]), static_cast<uint32_t>(p[2])});
            the_challenge.star_spawned(star && cpu_readable(star + kActorUid) ? recomp::read32(cpu, star + kActorUid) : 0);
            break;
        }
        default: break;
    }
}

void hle_give_health(recomp::Cpu& cpu) {
    if (the_challenge.phase() != ChallengePhase::Running || !active(cpu)) return;
    the_challenge.damage(sublevel_now(cpu), static_cast<int32_t>(cpu.r[1]));
}

void hle_king_defeated(recomp::Cpu& cpu) {
    if (the_challenge.phase() != ChallengePhase::Running || !active(cpu)) return;
    the_challenge.king_defeated(sublevel_now(cpu));
}

namespace {
// During the challenge's level change: the course itself instead of the star select.
void skip_star_select(recomp::Cpu& cpu) {
    if (!the_challenge.skip_star_select()) return;
    if (static_cast<int8_t>(recomp::read8(cpu, kNextSublevel)) != Challenge::kBobomb) return;
    if (recomp::read16(cpu, kNextSceneId) == kSceneStarSelect) recomp::write16(cpu, kNextSceneId, kSceneStage);
}
}  // namespace

void hle_stage_behavior_after(recomp::Cpu& cpu) {
    if (the_challenge.enabled()) skip_star_select(cpu);
}

void challenge_scene_frame(recomp::Cpu& cpu) {
    if (!the_challenge.enabled()) return;
    skip_star_select(cpu);
    the_challenge.frame(sublevel_now(cpu));
}

void hle_star_collect_before(recomp::Cpu& cpu) { star_self = the_challenge.green_star() ? cpu.r[0] : 0; }

void hle_star_collect_after(recomp::Cpu& cpu) {
    const uint32_t self = std::exchange(star_self, 0);
    if (!self || cpu.r[0] == 0 || !cpu_readable(self + kActorUid)) return;
    the_challenge.star_collected(recomp::read32(cpu, self + kActorUid));
}

void hle_star_render_before(recomp::Cpu& cpu) {
    const uint32_t self = cpu.r[0], green = the_challenge.green_star();
    if (!green || !cpu_readable(self + kActorUid) || recomp::read32(cpu, self + kActorUid) != green) return;
    gpu3d_set_tint(true);
    tinting = true;
}

void hle_star_render_after(recomp::Cpu&) {
    if (!tinting) return;
    tinting = false;
    gpu3d_set_tint(false);
}
