// The figure's challenge (runtime/src/challenge.hpp): its course of events on the Challenge object itself, its
// file, and the hooks with stand-ins for the game's functions they call (LoadLevelNoReturn, StartExitFaderWipe,
// dActor_c::Spawn) and the memory they read (after the sm64ds decompilation by tangosdev, MIT). The green
// tint in the 3D engine at the end.
#include "challenge.hpp"
#include "fixtures.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "lang.hpp"
#include "test.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

using namespace ds;

namespace {

std::filesystem::path temp_file(const char* name) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove(p);
    return p;
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

bool has(const std::vector<std::string>& lines, const std::string& text) {
    for (const std::string& l : lines)
        if (l.find(text) != std::string::npos) return true;
    return false;
}

constexpr std::array<int32_t, 3> kToadPos = {0x100000, 0x20000, -0x300000};

// Into Bob-omb Battlefield and running there.
void start(Challenge& c) {
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    c.answer(true);
    c.level_started(true);
    c.frame(Challenge::kMainHall);
    c.frame(Challenge::kBobomb);
}

}  // namespace

TEST(challenge_record_file) {
    ChallengeRecord r;
    r.green_stars = 3;
    r.bobomb = ChallengeResult::Won;
    ChallengeRecord back;
    CHECK(challenge_record_parse(challenge_record_text(r), back));
    CHECK_EQ(back.green_stars, 3);
    CHECK(back.bobomb == ChallengeResult::Won);
    CHECK(challenge_record_parse("# x\n\ngreen_stars = 12\r\nking_bobomb=claimed\nlater_thing=1\n", back));
    CHECK_EQ(back.green_stars, 12);
    CHECK(back.bobomb == ChallengeResult::Claimed);
    CHECK(challenge_record_parse("", back));  // empty: nothing yet
    CHECK_EQ(back.green_stars, 0);
    CHECK(back.bobomb == ChallengeResult::Open);
    back.green_stars = 5;
    CHECK(!challenge_record_parse("green_stars=-1\n", back));
    CHECK(!challenge_record_parse("green_stars=lots\n", back));
    CHECK(!challenge_record_parse("king_bobomb=maybe\n", back));
    CHECK(!challenge_record_parse("no equals sign\n", back));
    CHECK_EQ(back.green_stars, 5);  // left as it was
}

// Talking to the figure, saying no, then yes: into the course, King Bob-omb beaten without damage, back at the
// figure the green star, collected: one green star, in the file.
TEST(challenge_won) {
    set_ui_lang(UiLang::De);
    const std::filesystem::path file = temp_file("sm64ds_green_stars_test.txt");
    Challenge c;
    c.open(file);
    CHECK(c.enabled());
    // Elsewhere than the main hall: no box.
    c.talk_ended(5, kToadPos, 0);
    CHECK(!c.box().open);
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    CHECK(c.box().open);
    CHECK(has(c.box().lines, "Koenig Bob-omb"));
    CHECK(has(c.box().lines, "Hast du Bock?"));
    CHECK(c.box().yes == "Ja, los!" && c.box().no == "Nein");
    CHECK(c.blocks_input());
    c.answer(false);
    CHECK(!c.box().open);
    CHECK(c.pending() == ChallengeAction::None);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(!c.blocks_input());

    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    c.answer(true);
    CHECK(c.phase() == ChallengePhase::Starting);
    CHECK(c.pending() == ChallengeAction::StartLevel);
    CHECK(!c.skip_star_select());  // not before the level change was asked for
    c.level_started(true);
    CHECK(c.pending() == ChallengeAction::None);
    CHECK(c.skip_star_select());
    CHECK(c.blocks_input());  // the wipe out of the hall: no input
    for (int i = 0; i < 100; ++i) c.frame(Challenge::kMainHall);
    CHECK(c.phase() == ChallengePhase::Starting);
    c.frame(Challenge::kBobomb);
    CHECK(c.phase() == ChallengePhase::Running);
    CHECK(!c.skip_star_select());
    CHECK(!c.blocks_input());
    CHECK(c.take_notice().find("los!") != std::string::npos);
    CHECK(c.take_notice().empty());
    c.damage(Challenge::kBobomb, 0x100);  // healing is no damage
    CHECK(!c.damaged());
    c.king_defeated(Challenge::kBobomb);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(c.record().bobomb == ChallengeResult::Won);
    CHECK(c.take_notice().find("Hol dir") != std::string::npos);
    CHECK(read_file(file).find("king_bobomb=won") != std::string::npos);  // kept even if the game ends now

    // Reopened (the game started again): still won.
    c.open(file);
    CHECK(c.record().bobomb == ChallengeResult::Won);
    c.frame(Challenge::kBobomb);  // the star's dance, the course left
    c.frame(Challenge::kMainHall);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(c.take_notice().empty());  // no "stopped" for a challenge not running

    // The figure gives the star: above it, in its area.
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    CHECK(c.box().open);
    CHECK(has(c.box().lines, "gruener Stern"));
    CHECK(c.box().no.empty());
    c.answer(false);  // B closes it as well
    CHECK(c.pending() == ChallengeAction::SpawnStar);
    CHECK_EQ(c.star_pos()[0], kToadPos[0]);
    CHECK_EQ(c.star_pos()[1], kToadPos[1] + kStarAbove);
    CHECK_EQ(c.star_area(), 1);
    c.star_spawned(77);
    CHECK_EQ(c.green_star(), 77u);
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);  // while it is out: nothing more
    CHECK(!c.box().open);
    c.star_collected(78);  // another star
    CHECK_EQ(c.record().green_stars, 0);
    c.star_collected(77);
    CHECK_EQ(c.record().green_stars, 1);
    CHECK(c.record().bobomb == ChallengeResult::Claimed);
    CHECK_EQ(c.green_star(), 0u);
    CHECK(c.take_notice().find("1.") != std::string::npos);
    CHECK(read_file(file).find("green_stars=1") != std::string::npos);
    CHECK(read_file(file).find("king_bobomb=claimed") != std::string::npos);

    // Offered again: no second star for it.
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    CHECK(has(c.box().lines, "hast du schon"));
    CHECK(has(c.box().lines, "Gruene Sterne: 1"));
    c.answer(true);
    c.level_started(true);
    c.frame(Challenge::kBobomb);
    c.take_notice();
    c.king_defeated(Challenge::kBobomb);
    CHECK_EQ(c.record().green_stars, 1);
    CHECK(c.record().bobomb == ChallengeResult::Claimed);
    CHECK(c.take_notice().find("schon") != std::string::npos);
    std::filesystem::remove(file);
    set_ui_lang(UiLang::En);
}

TEST(challenge_lost_and_stopped) {
    set_ui_lang(UiLang::En);
    const std::filesystem::path file = temp_file("sm64ds_green_stars_lost.txt");
    Challenge c;
    c.open(file);
    start(c);
    CHECK(c.phase() == ChallengePhase::Running);
    c.take_notice();
    c.damage(Challenge::kBobomb, -0x100);
    CHECK(c.damaged());
    CHECK(c.take_notice().find("lost") != std::string::npos);
    c.damage(Challenge::kBobomb, -0x100);
    CHECK(c.take_notice().empty());  // once
    c.king_defeated(Challenge::kBobomb);
    CHECK(c.record().bobomb == ChallengeResult::Open);
    CHECK(c.take_notice().find("with damage") != std::string::npos);
    CHECK(!std::filesystem::exists(file));  // nothing to keep

    // Leaving the course before the end (a door, a death, the pause menu's exit): stopped.
    start(c);
    c.take_notice();
    c.frame(Challenge::kMainHall);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(c.take_notice().find("stopped") != std::string::npos);
    c.king_defeated(Challenge::kBobomb);  // too late
    CHECK(c.record().bobomb == ChallengeResult::Open);

    // The level change asked for but never coming: given up after a while.
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    c.answer(true);
    c.level_started(true);
    for (int i = 0; i <= Challenge::kStartFrames; ++i) c.frame(Challenge::kMainHall);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(!c.blocks_input());
    CHECK(c.take_notice().find("could not start") != std::string::npos);

    // Not taken by the game.
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    c.answer(true);
    c.level_started(false);
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(!c.blocks_input());

    // The box closes when the room changes under it.
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    CHECK(c.box().open);
    c.frame(4);
    CHECK(!c.box().open);

    // Off: nothing at all.
    c.open({});
    CHECK(!c.enabled());
    c.talk_ended(Challenge::kMainHall, kToadPos, 1);
    CHECK(!c.box().open);
    std::filesystem::remove(file);
}

// ---- The hooks ------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kToad = 0x02200000, kStar = 0x02201000;
constexpr uint32_t kStarUid = 0x1234;

struct Calls {
    std::vector<uint32_t> load_level;  // r0-r3
    int wipes = 0;
    uint32_t wipe_arg = 0;
    std::vector<uint32_t> spawn;  // r0-r3, [sp], [sp + 4], the position r2 points at
    uint32_t sp_seen = 0, lr_seen = 0;
    bool refuse_level = false;
};
Calls calls;

void fake_load_level(recomp::Cpu& cpu) {
    calls.load_level = {cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3]};
    calls.sp_seen = cpu.r[13];
    calls.lr_seen = cpu.r[14];
    if (!calls.refuse_level) recomp::write8(cpu, kNextSublevel, static_cast<uint8_t>(cpu.r[0]));
    recomp::write8(cpu, kCheckpointSublevel, 0xFF);
    cpu.r[4] = 0xDEAD;  // a register the caller keeps (the game's code saves it): restored by call_game
    cpu.r[0] = 0;
}

void fake_wipe(recomp::Cpu& cpu) {
    ++calls.wipes;
    calls.wipe_arg = cpu.r[0];
}

void fake_spawn(recomp::Cpu& cpu) {
    const uint32_t sp = cpu.r[13];
    calls.spawn = {cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3], recomp::read32(cpu, sp), recomp::read32(cpu, sp + 4),
                   recomp::read32(cpu, cpu.r[2]), recomp::read32(cpu, cpu.r[2] + 4), recomp::read32(cpu, cpu.r[2] + 8)};
    recomp::write32(cpu, kStar + kActorUid, kStarUid);
    cpu.r[0] = kStar;
}

// The game's memory as far as the hooks read it: the two functions' literal pools as in the EU ROM, the Toad
// talking in the main hall.
recomp::Cpu game_memory(bool code_ok = true) {
    recomp::Cpu cpu = fixtures::fresh();
    fixtures::register_functions({recomp::FunctionEntry{kActorSpawn, fake_spawn, 0, 0},
                                  recomp::FunctionEntry{kStartExitFaderWipe, fake_wipe, 0, 0},
                                  recomp::FunctionEntry{kLoadLevelNoReturn, fake_load_level, 0, 0}});
    calls = {};
    challenge_check_reset();
    for (uint32_t a = kGiveHealth; a < kGiveHealth + 0x40; a += 4) recomp::write32(cpu, a, 0);
    for (uint32_t a = kLoadLevelNoReturn; a < kLoadLevelNoReturn + 0x40; a += 4) recomp::write32(cpu, a, 0);
    recomp::write32(cpu, kGiveHealth + 0x34, code_ok ? kPlayerHealth : 0x02092148);
    recomp::write32(cpu, kLoadLevelNoReturn + 0x38, kCheckpointSublevel);
    recomp::write8(cpu, kCurrentSublevel, Challenge::kMainHall);
    recomp::write8(cpu, kNextSublevel, 0xFF);
    recomp::write16(cpu, kNextSceneId, 0x187);
    for (uint32_t i = 0; i < 0x220; i += 4) recomp::write32(cpu, kToad + i, 0);
    for (int i = 0; i < 3; ++i) recomp::write32(cpu, kToad + kActorPos + 4u * i, static_cast<uint32_t>(kToadPos[i]));
    recomp::write8(cpu, kToad + kActorArea, 2);
    recomp::write32(cpu, kToad + kToadState, 1);
    cpu.r[13] = 0x02300000;
    return cpu;
}

// daKinopio_c::SetState(0) after the talk.
void talk_ends(recomp::Cpu& cpu) {
    cpu.r[0] = kToad;
    cpu.r[1] = 0;
    hle_toad_state(cpu);
}

}  // namespace

TEST(challenge_hooks) {
    set_ui_lang(UiLang::En);
    const std::filesystem::path file = temp_file("sm64ds_green_stars_hooks.txt");
    recomp::Cpu cpu = game_memory();
    Challenge& c = challenge();
    c.open(file);

    // SetState(0) from another state than the talk's: nothing.
    recomp::write32(cpu, kToad + kToadState, 0);
    talk_ends(cpu);
    CHECK(!c.box().open);
    recomp::write32(cpu, kToad + kToadState, 1);
    cpu.r[0] = kToad;
    cpu.r[1] = 2;
    hle_toad_state(cpu);
    CHECK(!c.box().open);
    talk_ends(cpu);
    CHECK(c.box().open);
    CHECK_EQ(c.star_area(), 2);
    c.answer(true);

    // The next frame of the Toad: the level change, as the castle's doors do it.
    for (int i = 0; i < 13; ++i) cpu.r[i] = 0x100u + static_cast<uint32_t>(i);
    cpu.r[13] = 0x02300000;
    cpu.r[14] = 0x02123456;
    hle_toad_behavior(cpu);
    CHECK((calls.load_level == std::vector<uint32_t>{6, 0, 1, 0}));
    CHECK_EQ(calls.wipes, 1);
    CHECK_EQ(calls.wipe_arg, 6u);
    CHECK(calls.sp_seen < 0x02300000 - 0x3f && (calls.sp_seen & 7) == 0);  // below the caller's stack
    CHECK_EQ(cpu.r[4], 0x104u);  // the hook's caller sees its registers as they were
    CHECK_EQ(cpu.r[13], 0x02300000u);
    CHECK_EQ(cpu.r[14], 0x02123456u);
    CHECK(c.skip_star_select());
    hle_toad_behavior(cpu);
    CHECK_EQ(calls.wipes, 1);  // once

    // The stage asks for the star select: the course instead.
    recomp::write16(cpu, kNextSceneId, kSceneStarSelect);
    hle_stage_behavior_after(cpu);
    CHECK_EQ(recomp::read16(cpu, kNextSceneId), kSceneStage);
    // In the course: running; GiveHealth with damage loses it.
    recomp::write8(cpu, kCurrentSublevel, Challenge::kBobomb);
    challenge_scene_frame(cpu);
    CHECK(c.phase() == ChallengePhase::Running);
    recomp::write16(cpu, kNextSceneId, kSceneStarSelect);  // a star select later is the game's again
    hle_stage_behavior_after(cpu);
    CHECK_EQ(recomp::read16(cpu, kNextSceneId), kSceneStarSelect);
    cpu.r[0] = 0;
    cpu.r[1] = 0x100;
    hle_give_health(cpu);
    CHECK(!c.damaged());
    hle_king_defeated(cpu);
    CHECK(c.record().bobomb == ChallengeResult::Won);

    // Back in the hall: the green star, spawned above the Toad in its area.
    recomp::write8(cpu, kCurrentSublevel, Challenge::kMainHall);
    challenge_scene_frame(cpu);
    talk_ends(cpu);
    CHECK(c.box().open);
    c.answer(true);
    cpu.r[13] = 0x02300000;
    hle_toad_behavior(cpu);
    CHECK_EQ(calls.spawn.size(), 9u);
    if (calls.spawn.size() == 9) {
        CHECK_EQ(calls.spawn[0], kActorStar);
        CHECK_EQ(calls.spawn[1], kGreenStarParam);
        CHECK_EQ(calls.spawn[3], 0u);  // no rotation
        CHECK_EQ(calls.spawn[4], 2u);  // the Toad's area
        CHECK_EQ(calls.spawn[5], 0xFFFFFFFFu);
        CHECK_EQ(calls.spawn[6], static_cast<uint32_t>(kToadPos[0]));
        CHECK_EQ(calls.spawn[7], static_cast<uint32_t>(kToadPos[1] + kStarAbove));
        CHECK_EQ(calls.spawn[8], static_cast<uint32_t>(kToadPos[2]));
    }
    CHECK_EQ(c.green_star(), kStarUid);
    CHECK_EQ(cpu.r[13], 0x02300000u);

    // Drawn green: the tint around its Render only.
    gpu3d_reset();
    cpu.r[0] = kStar;
    hle_star_render_before(cpu);
    hle_star_render_after(cpu);
    // Collected (Collect returns 1): counted.
    cpu.r[0] = kStar;
    hle_star_collect_before(cpu);
    cpu.r[0] = 0;  // not this frame
    hle_star_collect_after(cpu);
    CHECK_EQ(c.record().green_stars, 0);
    cpu.r[0] = kStar;
    hle_star_collect_before(cpu);
    cpu.r[0] = 1;
    hle_star_collect_after(cpu);
    CHECK_EQ(c.record().green_stars, 1);
    CHECK(read_file(file).find("green_stars=1") != std::string::npos);
    c.close();
    std::filesystem::remove(file);
}

// The game's code not as expected (another version): the challenge stays off, the hooks do nothing.
TEST(challenge_code_check) {
    recomp::Cpu cpu = game_memory(false);
    Challenge& c = challenge();
    c.open(temp_file("sm64ds_green_stars_off.txt"));
    talk_ends(cpu);
    CHECK(!c.box().open);
    CHECK(!c.enabled());
    hle_toad_behavior(cpu);
    CHECK(calls.load_level.empty());
    c.close();

    // The game not taking the level change: no star select skipped, input free again.
    cpu = game_memory();
    calls.refuse_level = true;
    c.open(temp_file("sm64ds_green_stars_refused.txt"));
    talk_ends(cpu);
    c.answer(true);
    hle_toad_behavior(cpu);
    CHECK(!calls.load_level.empty());
    CHECK(c.phase() == ChallengePhase::Idle);
    CHECK(!c.skip_star_select());
    CHECK(!c.blocks_input());
    c.close();
}

// The tint: vertex colors between on and off green, a decal polygon drawn modulated; what follows unchanged.
TEST(challenge_green_tint) {
    recomp::Cpu cpu = fixtures::fresh();
    recomp::write32(cpu, 0x04000304, 0x020F);
    auto gx = [&](uint8_t cmd, std::initializer_list<uint32_t> params) {
        const uint32_t port = 0x04000400 + cmd * 4u;
        if (params.size() == 0) recomp::write32(cpu, port, 0);
        for (uint32_t p : params) recomp::write32(cpu, port, p);
    };
    auto tri = [&](uint32_t attr) {
        gx(0x29, {attr});
        gx(0x40, {0});
        gx(0x20, {0x7FFF});  // white
        gx(0x23, {0xF000F000u, 0});
        gx(0x23, {0xF0001000u, 0});
        gx(0x23, {0x10000000u, 0});
        gx(0x41, {});
    };
    gx(0x10, {0});
    gx(0x15, {});
    gx(0x10, {2});
    gx(0x15, {});
    gx(0x60, {0xBFFF0000});
    gpu3d_set_tint(true);
    tri((31u << 16) | 0xC0 | 0x10);  // decal
    gpu3d_set_tint(false);
    tri((31u << 16) | 0xC0 | 0x10);
    gx(0x50, {0});
    advance(cpu, kFrameCycles);
    const RenderList& list = gpu3d_render_list();
    CHECK_EQ(list.polygons.size(), 2u);
    if (list.polygons.size() == 2) {
        const Vertex3D& g = list.polygons[0].v[0];
        CHECK_EQ(g.g, 511);
        CHECK_EQ(g.r, gpu3d_tint_channel(0, 511));
        CHECK_EQ(g.b, gpu3d_tint_channel(2, 511));
        CHECK(g.r < 200 && g.b < 200);
        CHECK_EQ((list.polygons[0].attr >> 4) & 3, 0u);  // modulate
        const Vertex3D& w = list.polygons[1].v[0];
        CHECK(w.r == 511 && w.g == 511 && w.b == 511);
        CHECK_EQ((list.polygons[1].attr >> 4) & 3, 1u);  // still decal
    }
}
