#pragma once

#include "common/screen_box.hpp"
#include "common/sound_loop.hpp"
#include "common/sound_volume.hpp"

#include "ol/ol.hpp"

/*
 * Time rewind, folded into the Game Mods feature like the television: see gamemods.cpp.
 * The settings are kept in settings.ini as gamemods_rewind*.
 */
extern bool rewindOn;          /* hold L1 + R1 to go back */
extern int32_t rewindSpeed;    /* 0..3: 0.5x, 1x, 1.5x, 2x */
extern bool rewindSound;       /* duck the radio and play a loop while going back */
extern int32_t rewindEffect;   /* 0 Aurora, 1 Sunset, 2 Minimal, 3 Off */
extern int32_t rewindStrength; /* 0..100 */
extern int32_t rewindTrail;    /* 0..12 ghost marks behind the player */

inline constexpr const char *rewindSpeedNames[] = {"0.5x", "1x", "1.5x", "2x", nullptr};
inline constexpr const char *rewindEffectNames[] = {"Aurora", "Sunset", "Minimal", "Off", nullptr};
inline constexpr ol::IntRange rewindStrengthRange = {.min = 0, .max = 100, .step = 5, .initial = 75};
inline constexpr ol::IntRange rewindTrailRange = {.min = 0, .max = 12, .step = 1, .initial = 6};

/* Everything the recorder and the playback touch. All of it is in the offsets already;
 * no native was added for rewind. */
inline constexpr const ol::OffsetId *rewindNeeds = ol::needs<
    ol::nearbyNeeds, ol::Entity::velocityNeeds, ol::Entity::spinNeeds, ol::Entity::turnNeeds,
    ol::Person::healthNeeds, ol::Person::reviveNeeds, ol::Person::enterNeeds, ol::Player::wantedNeeds,
    ol::Inventory::weaponNeeds, ol::World::slowMotionNeeds, screenBoxNeeds, SoundLoop::needs,
    SoundVolume::needs, ol::natives::entityMove, ol::natives::entityFreeze, menu::natives::entityHold, ol::natives::entityWake,
    ol::natives::pedVehicle, ol::natives::pedStopTasks, menu::natives::pedSeat, menu::natives::pedLeaveVehicle,
    menu::natives::pedAmmoType, menu::natives::pedSetAmmo, ol::addresses::entityObject, ol::values::entityKind,
    ol::values::entityPresence, ol::values::entityRight, ol::values::entityForward, ol::values::entityPlace,
    ol::values::entityCell, ol::values::entityOrigin, ol::values::entityArchetype, ol::values::archetypeModel>;

void rewindInit();
void rewindFrame();
void rewindStop();

/* The diagnostics rows: history held and what is tracked, then applied/skipped/seat
 * counts and why it last refused. Two rows so neither value overlaps its label. */
void rewindWriteDiag(ol::TextWriter &out);
void rewindWriteRaw(ol::TextWriter &out);
void rewindWriteDetail(ol::TextWriter &out);
void rewindWriteApplied(ol::TextWriter &out);
