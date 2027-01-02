#include "check.hpp"
#include "fake_entities.hpp"
#include "fake_natives.hpp"
#include "recorded.hpp"

#include "gamemods/rewind.hpp"
#include "ol/ol.hpp"

#include <cmath>
#include <cstring>

using namespace ol;

namespace {

using People = test::FakeEntities<20>; /* room for the no-handle overflow test */
using Move = test::Recorded<natives::entityMove>;
using Freeze = test::Recorded<natives::entityFreeze>;
using Hold = test::Recorded<menu::natives::entityHold>;
using DrawBar = test::Recorded<menu::natives::drawBar>;
using SoundStart = test::Recorded<menu::natives::soundStart>;

constexpr uint32_t combo = buttons::l1 | buttons::r1;
constexpr Weapon rifle = Weapon::Duke556;
constexpr Weapon pistol = Weapon::ArcadePistol;
constexpr uint32_t rifleAmmo = 777;

/* The pretend game: one player on foot, and one person nearby when a test puts them there. */
Vec3 playerPlace;
Vec3 playerSpeed;
int32_t playerHealth;
int32_t wanted;
Weapon heldWeapon;
int32_t ammo;
int32_t ammoSets;
Vec3 pedPlace;
int32_t pedHealth;
int32_t resurrects;
float timeScale;
void *soundCategories;
uint8_t inventoryComponent[64];
InventoryData inventoryBag;
uint64_t pedModel;
bool seated;
Vec3 carPlace;
int32_t playerMoves;
int32_t enters;
int32_t carFreezes;
uint64_t playerHandleHi;

bool isPlayer(const NativeContext *context) {
    return context->args[0].u == fake::player.lo;
}

Vec3 argumentPlace(const NativeContext *context) {
    Vec3 place;
    std::memcpy(&place, &context->args[2], sizeof place);
    return place;
}

void answerPlace(NativeContext *context, const Vec3 &place) {
    std::memcpy(context->result, &place, sizeof place);
}

void setup(const char *settings = nullptr) {
    test::start(settings);
    People::use(EntityKind::Person);
    Move::use();
    Freeze::use();
    Hold::use();
    DrawBar::use();
    SoundStart::use();

    playerPlace = {.x = 0.0F, .y = 0.0F, .z = 30.0F};
    playerSpeed = {.x = 10.0F};
    playerHealth = 200;
    wanted = 2;
    heldWeapon = rifle;
    ammo = 10;
    ammoSets = 0;
    pedPlace = {.x = 2.0F, .y = 0.0F, .z = 30.0F};
    pedHealth = 100;
    resurrects = 0;
    timeScale = 1.0F;
    soundCategories = nullptr;
    pedModel = 0x12345678;
    seated = false;
    carPlace = {.z = 30.0F};
    playerMoves = 0;
    enters = 0;
    carFreezes = 0;
    playerHandleHi = fake::player.hi;
    const Vec3 east = {.x = 1.0F};
    std::memcpy(fake::playerObject + 0x40, &east, sizeof east); /* the player's right side */
    InventoryData *bag = &inventoryBag;
    std::memcpy(inventoryComponent + 0x18, &bag, sizeof bag);

    test::put(values::entityRight, 0x40);
    test::put(values::entityPlace, 0x70);
    test::put(values::entityCell, 0x7c);
    test::put(values::entityOrigin, 0xe8);
    test::put(values::entityArchetype, 0x20);
    test::put(values::archetypeModel, 0);
    test::put(values::entityId, 0x9c);
    test::put(addresses::scriptTimeScale, &timeScale);
    test::put(menu::addresses::soundCategories, &soundCategories);
    test::put(addresses::inventoryOf,
              +[](uint32_t) { return reinterpret_cast<uintptr_t>(inventoryComponent); });
    test::put(addresses::inventoryAmount,
              +[](const void *, ItemId) { return ammo; });

    test::put(natives::entityPosition, +[](NativeContext *context) {
        answerPlace(context, context->args[0].u == 0x101 ? carPlace : isPlayer(context) ? playerPlace : pedPlace);
    });
    test::put(natives::entityMove, +[](NativeContext *context) {
        Move::count++;
        std::memcpy(Move::args, context->args, sizeof(NativeSlot) * static_cast<size_t>(context->argumentCount));
        if (context->args[0].u == 0x101) {
            carPlace = argumentPlace(context);
        } else if (isPlayer(context)) {
            playerMoves++;
            playerPlace = argumentPlace(context);
        } else {
            pedPlace = argumentPlace(context);
        }
    });
    test::put(natives::entityVelocity, +[](NativeContext *context) {
        answerPlace(context, isPlayer(context) ? playerSpeed : Vec3{});
    });
    test::put(natives::entitySetVelocity, +[](NativeContext *context) {
        if (isPlayer(context)) {
            playerSpeed = argumentPlace(context);
        }
    });
    test::put(natives::entityHealth, +[](NativeContext *context) {
        context->result[0].i = isPlayer(context) ? playerHealth : pedHealth;
    });
    test::put(natives::entitySetHealth, +[](NativeContext *context) {
        if (isPlayer(context)) {
            playerHealth = static_cast<int32_t>(context->args[2].i);
        } else {
            pedHealth = static_cast<int32_t>(context->args[2].i);
        }
    });
    test::put(natives::pedMaxHealth, +[](NativeContext *context) { context->result[0].i = 200; });
    test::put(natives::pedResurrect, +[](NativeContext *context) {
        resurrects++;
        if (!isPlayer(context)) {
            pedHealth = 1;
        }
    });
    test::put(natives::pedVehicle, +[](NativeContext *context) {
        context->result[0].u = seated ? 0x101 : 0;
        context->result[1].u = 0;
    });
    test::put(natives::pedIntoVehicle, +[](NativeContext *) {
        enters++;
        seated = true;
    });
    test::put(menu::natives::pedLeaveVehicle, +[](NativeContext *) { seated = false; });
    test::put(natives::entityFreeze, +[](NativeContext *context) {
        Freeze::count++;
        if (context->args[0].u == 0x101 && context->args[2].u != 0) {
            carFreezes++; /* freezing the driven car is what threw Frank out of it */
        }
    });
    test::put(menu::natives::pedSeat, +[](NativeContext *context) { context->result[0].i = -1; });
    test::put(natives::wantedLevel, +[](NativeContext *context) { context->result[0].i = wanted; });
    test::put(natives::wantedMax, +[](NativeContext *context) { context->result[0].i = 6; });
    test::put(natives::wantedSet, +[](NativeContext *context) {
        wanted = static_cast<int32_t>(context->args[2].i);
    });
    test::put(natives::pedCurrentWeapon, +[](NativeContext *context) {
        std::memcpy(context->args[2].p, &heldWeapon, sizeof heldWeapon);
    });
    test::put(natives::pedHasWeapon, +[](NativeContext *context) { context->result[0].u = 1; });
    test::put(natives::pedEquipWeapon, +[](NativeContext *context) {
        heldWeapon = static_cast<Weapon>(context->args[2].u);
    });
    test::put(menu::natives::pedAmmoType,
              +[](NativeContext *context) { context->result[0].u = rifleAmmo; });
    test::put(menu::natives::pedSetAmmo, +[](NativeContext *context) {
        ammoSets++;
        ammo = static_cast<int32_t>(context->args[3].i);
    });
    test::put(menu::natives::screenPosition, +[](NativeContext *context) {
        *static_cast<float *>(context->args[2].p) = 0.5F;
        *static_cast<float *>(context->args[3].p) = 0.5F;
        context->result[0].u = 1;
    });
    test::put(natives::playerHandle, +[](NativeContext *context) {
        const Handle handle = {.lo = fake::player.lo, .hi = playerHandleHi};
        std::memcpy(context->result, &handle, sizeof handle);
    });
    test::putRest(rewindNeeds);
}

/* One frame, 50 ms of clock later unless said otherwise: the recorder's own rate. */
uint32_t step(uint32_t buttons = 0, uint64_t milliseconds = 50) {
    test::game.clock += milliseconds * 1000;
    return test::frame(buttons);
}

/* Runs east at 10 m/s for the given seconds, recording. Ends at x = 10 * seconds. */
void runEast(float seconds) {
    const int32_t frames = static_cast<int32_t>(seconds * 20.0F);
    for (int32_t i = 0; i <= frames; i++) {
        playerPlace.x = static_cast<float>(i) * 0.5F;
        step();
    }
}

bool near(float value, float wantedValue) {
    return std::fabs(value - wantedValue) < 0.26F;
}

void putPedNearby() {
    People::set(0, 0x20, &pedModel); /* archetype, whose first word is the model */
    People::set(0, 0x30, EntityKind::Person);
    const Vec3 east = {.x = 1.0F};
    const Vec3 north = {.y = 1.0F};
    People::set(0, 0x40, east);
    People::set(0, 0x50, north);
    People::set(0, 0x70, pedPlace);
}

} // namespace

TEST(theRowsAreOnTheGameModsPageWithTheirDefaults) {
    setup();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("Time rewind"));
    CHECK(test::shows("Rewind (hold L1 + R1)"));
    CHECK(test::shows("Rewind speed"));
    CHECK(test::shows("1x"));
    CHECK(test::shows("Reverse sound"));
    CHECK(test::shows("Rewind effect"));
    CHECK(test::shows("Aurora"));
    CHECK(test::shows("Effect strength"));
    CHECK(test::shows("75 %"));
    CHECK(test::shows("Trail length"));
    CHECK(test::shows("Rewind diagnostics"));
    CHECK(test::shows("Rewind raw"));
    CHECK(test::shows("Rewind detail"));
    CHECK(test::shows("Rewind applied"));
}

TEST(savedSettingsAreApplied) {
    setup("gamemods_rewind_speed=3\ngamemods_rewind_effect=1\ngamemods_rewind_strength=40\n"
          "gamemods_rewind_trail=2\ngamemods_rewind_sound=0\n");
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("2x"));
    CHECK(test::shows("Sunset"));
    CHECK(test::shows("40 %"));
}

TEST(holdingBothButtonsPlaysTheLastSecondsBackwards) {
    setup();
    runEast(2.0F); /* x = 20, two seconds held */
    step(combo);
    const uint32_t hidden = step(combo);
    CHECK((hidden & combo) == combo); /* the game does not see L1 + R1, from the next pad read */
    CHECK(near(playerPlace.x, 19.5F));
    for (int32_t i = 0; i < 9; i++) {
        step(combo);
    }
    CHECK(near(playerPlace.x, 15.0F)); /* half a second back at 1x */
    CHECK_EQUAL(timeScale, 0.1F);       /* the game is slowed while scrubbing */
    CHECK(DrawBar::count > 0);          /* the colour wash and trail */
    CHECK(SoundStart::count > 0);       /* the reverse loop was attempted */
    CHECK(Freeze::count >= 1);
    step(); /* let go */
    CHECK(near(playerSpeed.x, 10.0F)); /* the speed they had then is given back */
    step();
    CHECK_EQUAL(timeScale, 1.0F);
}

TEST(theSpeedChoiceScalesThePlayback) {
    setup("gamemods_rewind_speed=3\n"); /* 2x */
    runEast(2.0F);
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(near(playerPlace.x, 10.0F)); /* a whole second back in half a second of holding */
    step();

    setup("gamemods_rewind_speed=0\n"); /* 0.5x */
    runEast(2.0F);
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(near(playerPlace.x, 17.5F));
    step();
}

TEST(lettingGoRestoresHealthWantedWeaponAndAmmoAndTruncates) {
    setup();
    runEast(2.0F); /* health 200, 2 stars, rifle, 10 rounds, x = 20 */
    playerHealth = 120;
    wanted = 4;
    heldWeapon = pistol;
    ammo = 3;
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    step(); /* let go at x = 15 */
    CHECK_EQUAL(playerHealth, 200);
    CHECK_EQUAL(wanted, 2);
    CHECK(heldWeapon == rifle);
    CHECK_EQUAL(ammo, 10);
    CHECK_EQUAL(ammoSets, 1);

    /* The rewound-away future is gone: record a new one and go back again, and x = 20
     * never comes back. */
    for (int32_t i = 1; i <= 20; i++) {
        playerPlace.x = 15.0F + (static_cast<float>(i) * 0.1F);
        step();
    }
    float furthest = 0.0F;
    step(combo);
    for (int32_t i = 0; i < 60; i++) {
        step(combo);
        furthest = playerPlace.x > furthest ? playerPlace.x : furthest;
    }
    CHECK(furthest < 17.5F);
    step();
}

TEST(ammoIsOnlyEverGivenBack) {
    setup();
    runEast(1.0F);
    ammo = 50; /* more than was recorded */
    step(combo);
    for (int32_t i = 0; i < 5; i++) {
        step(combo);
    }
    step();
    CHECK_EQUAL(ammo, 50);
    CHECK_EQUAL(ammoSets, 0);
}

TEST(theRingHoldsFifteenSecondsAndHoldingAtTheOldestStaysThere) {
    setup();
    for (int32_t i = 0; i <= 400; i++) { /* 20 seconds east at 2 m/s, x = 40 */
        playerPlace.x = static_cast<float>(i) * 0.1F;
        step();
    }
    step(combo);
    for (int32_t i = 0; i < 320; i++) { /* hold far longer than the history */
        step(combo);
    }
    CHECK(near(playerPlace.x, 10.0F)); /* 15 seconds back, and no further */
    const float oldest = playerPlace.x;
    const int32_t bars = DrawBar::count;
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK_EQUAL(playerPlace.x, oldest); /* held at the oldest moment */
    CHECK(DrawBar::count > bars);       /* the effect stays alive there */
    step();
}

TEST(aLoneButtonHeldFirstDoesNotTurnIntoARewind) {
    setup();
    runEast(2.0F);
    for (int32_t i = 0; i < 20; i++) {
        step(buttons::l1); /* L1 doing its ordinary job */
    }
    const int32_t moves = Move::count;
    for (int32_t i = 0; i < 10; i++) {
        step(combo); /* R1 joins late */
    }
    CHECK_EQUAL(Move::count, moves);
    CHECK(near(playerPlace.x, 20.0F));
    step(); /* both let go: the next proper hold works, back through the standing-still part */
    step(combo);
    for (int32_t i = 0; i < 50; i++) {
        step(combo);
    }
    CHECK(playerPlace.x < 19.0F);
    step();
}

TEST(itDoesNotStartWithTheMenuOpenOrCustomTvOn) {
    setup();
    runEast(2.0F);
    test::openMenu();
    const int32_t moves = Move::count;
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK_EQUAL(Move::count, moves);
    test::press(test::openCombo);
    test::frames(2);

    setup("gamemods_tv=1\n");
    runEast(2.0F);
    const int32_t tvMoves = Move::count;
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK_EQUAL(Move::count, tvMoves);
    CHECK(near(playerPlace.x, 20.0F));
}

TEST(aHitchKeepsTheHistoryAndALoadingGapOrTeleportStartsItOver) {
    setup();
    runEast(2.0F);
    step(0, 400); /* a 400 ms hitch: a screenshot or a heavy snapshot, not a loading screen */
    step(combo);
    for (int32_t i = 0; i < 20; i++) {
        step(combo);
    }
    CHECK(playerPlace.x < 19.0F); /* the history survived the hitch */
    step();

    setup();
    runEast(2.0F);
    step(0, 2500); /* a loading screen */
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("0.0s n1 rec"));   /* cleared, then recording again with the menu open */
    CHECK(test::shows("!loading"));      /* the reason, on the detail row where it fits */
    test::press(test::openCombo);
    test::frames(2);
    const int32_t moves = Move::count;
    for (int32_t i = 0; i < 5; i++) {
        step(combo);
    }
    CHECK_EQUAL(Move::count, moves); /* not enough history any more */
    step();

    setup();
    runEast(2.0F);
    playerPlace.x += 500.0F; /* teleported */
    step();
    const int32_t teleportMoves = Move::count;
    for (int32_t i = 0; i < 5; i++) {
        step(combo);
    }
    CHECK_EQUAL(Move::count, teleportMoves);
    step();
}

TEST(recordingCarriesOnWithTheMenuOpenSoTheHistorySurvivesReadingIt) {
    setup();
    runEast(16.0F); /* x = 160, the ring full at 15 seconds */
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("15.0s n301 rec"));
    step(0, 400); /* a hitch with the menu open, as a screenshot makes */
    CHECK(test::shows("15.0s"));
    for (int32_t i = 0; i < 60; i++) { /* a minute in the menu, the world still moving east */
        playerPlace.x += 1.0F;
        step(0, 1000);
    }
    /* Still 15 seconds held, now of the menu minute: it neither aged away nor collapsed
     * to the frame or two the old pause left after closing. */
    CHECK(test::shows("15.0s n16 rec"));
    test::press(test::openCombo);
    test::frames(2);
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(playerPlace.x < 219.8F); /* and it rewinds at once on closing, no refill wait */
    CHECK(playerPlace.x > 218.0F);
    step();
}

TEST(atSixtyFramesASecondTheRingFillsInFifteenSeconds) {
    setup();
    for (int32_t i = 0; i < 900; i++) { /* 15.3 s of 17 ms frames, east at 10 m/s */
        playerPlace.x = static_cast<float>(i) * 0.17F;
        step(0, 17);
    }
    /* A snapshot every 50 ms of wall clock, so about 295 held spanning 15.0 s: the
     * frame rate does not set the fill rate, and waiting 15 s menu-closed is enough. */
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("15.0s n29"));
}

TEST(aNewHighWordOnThePlayerHandleDoesNotClearTheHistory) {
    setup();
    runEast(2.0F);
    playerHandleHi = 0x9999; /* the same player, read back with a different high word */
    test::put(addresses::entityObject, +[](const Handle *handle) {
        const uint64_t slot = handle->lo - People::firstHandle;
        return slot < 20 ? People::object(static_cast<int32_t>(slot))
                         : handle->lo == fake::player.lo ? reinterpret_cast<uintptr_t>(fake::playerObject)
                                                         : uintptr_t{0};
    });
    step();
    step();
        step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(playerPlace.x < 19.0F);
    step();
}

TEST(theClockGoingBackwardsKeepsTheHistoryAndTheDiagnosticsSane) {
    setup();
    runEast(2.0F);
    test::game.clock -= 1'000'000; /* rebased under the snapshots */
    step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
        CHECK(test::shows("2.0s n41 rec")); /* not an unsigned wrap of billions of seconds */
    test::press(test::openCombo);
    test::frames(2);
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(playerPlace.x < 19.0F);
    step();
}

TEST(aNearbyPersonIsRewoundAndBroughtBack) {
    setup();
    putPedNearby();
    runEast(2.0F); /* the person stands at x = 2 the whole time */
    pedHealth = 0;
    pedPlace.x = 9.0F; /* dead, and somewhere else */
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(resurrects >= 1);
    CHECK_EQUAL(pedHealth, 100);
    CHECK(near(pedPlace.x, 2.0F));
    step();
    CHECK_EQUAL(pedHealth, 100);
}

TEST(switchedOffItRecordsAndRewindsNothing) {
    setup("gamemods_rewind=0\n");
    runEast(2.0F);
    const int32_t moves = Move::count;
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK_EQUAL(Move::count, moves);
    step();
}

TEST(rewindingInACarKeepsThePlayerSeated) {
    setup();
    People::set(1, 0x20, &pedModel);
    People::set(1, 0x30, EntityKind::Vehicle);
    test::put(values::entityKind, 0x30);
    seated = true;
    for (int32_t i = 0; i <= 40; i++) { /* drive east 2 s, x = 20 */
        carPlace.x = static_cast<float>(i) * 0.5F;
        playerPlace = carPlace;
        step();
    }
    const int32_t movesBefore = playerMoves;
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(seated);                        /* never teleported out */
    CHECK_EQUAL(playerMoves, movesBefore); /* ped coords never set while seated */
    CHECK_EQUAL(carFreezes, 0); /* the car is never frozen: that throws the driver out */
    CHECK_EQUAL(enters, 0);                    /* and no warp is tried while the seat is right */
    CHECK(near(carPlace.x, 15.0F));        /* the car scrubbed back */
    seated = false;                        /* even if something ejects them mid-scrub... */
    step(combo);
    CHECK(seated); /* ...the next frame warps them back in */
    CHECK(enters >= 1);
    step(); /* let go, still driving */
    CHECK(seated);
    CHECK(near(carPlace.x, 14.5F));
}

TEST(aNearbyTrafficVehicleIsHeldAndRewound) {
    setup();
    /* Slot 1 is a traffic car (handle 0x101, carPlace), listed as a vehicle too. The
     * player stays on foot: this is somebody else's car, so playback must hold it with
     * entityHold (the person freeze native does nothing a driver respects) and scrub it. */
    People::listAs(EntityKind::Vehicle);
    People::set(1, 0x20, &pedModel);
    People::set(1, 0x30, EntityKind::Vehicle);
    const Vec3 east = {.x = 1.0F};
    const Vec3 north = {.y = 1.0F};
    People::set(1, 0x40, east);
    People::set(1, 0x50, north);
    for (int32_t i = 0; i <= 40; i++) { /* traffic drives east 2 s, x = 20 */
        carPlace.x = static_cast<float>(i) * 0.5F;
        People::set(1, 0x70, carPlace);
        step();
    }
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(near(carPlace.x, 15.0F)); /* the traffic car scrubbed back with the player */
    CHECK(Hold::count > 0);         /* held with entityHold, not the person freeze */
    CHECK_EQUAL(Hold::args[0].u, 0x101ULL);
    CHECK(Hold::args[2].u != 0); /* last hold call was on */
    step();                      /* let go: the car is unheld and keeps its recorded speed */
    CHECK_EQUAL(Hold::args[0].u, 0x101ULL);
    CHECK_EQUAL(Hold::args[2].u, 0ULL);
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::choose("Rewind applied"));
    CHECK(test::shows("av2 p0 o0"));
}

TEST(aPermanentPersonWithNoModelIsTrackedAndAMissionPersonIsNot) {
    setup();
    putPedNearby();
    pedModel = 0; /* modelOf reads 0: that must not drop them (tv33 tracked 0/0/0) */
    People::set(0, 0xe8, static_cast<uint32_t>(6U << 18U)); /* origin 6: permanent */
    runEast(2.0F);
    pedHealth = 0;
    pedPlace.x = 9.0F;
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK(resurrects >= 1); /* tracked and scrubbed back */
    CHECK(near(pedPlace.x, 2.0F));
    step();

    setup();
    putPedNearby();
    People::set(0, 0xe8, static_cast<uint32_t>(7U << 18U)); /* origin 7: a mission's own */
    runEast(2.0F);
    pedHealth = 0;
    pedPlace.x = 9.0F;
    step(combo);
    for (int32_t i = 0; i < 10; i++) {
        step(combo);
    }
    CHECK_EQUAL(resurrects, 0); /* left alone */
    CHECK(near(pedPlace.x, 9.0F));
    step();
}

TEST(noHandleNearestVehiclesDoNotWasteTheTrackedCap) {
    setup();
    People::listAs(EntityKind::Vehicle);
    for (int32_t slot = 1; slot < 20; slot++) {
        People::set(slot, 0x30, EntityKind::Vehicle);
        /* 101-119 m east: inside the vehicle radius, outside the people radius. */
        People::set(slot, 0x70, Vec3{.x = 100.0F + static_cast<float>(slot), .z = 30.0F});
    }
    /* The 17 nearest have no handle to spare; only the two farthest can be recorded.
     * Truncating to the 16 nearest before asking for handles tracked none at all. */
    test::put(addresses::entityHandle, +[](uintptr_t object, Handle *out, int32_t /*mode*/) {
        const int32_t slot = static_cast<int32_t>((object - People::object(0)) / 0x200);
        *out = slot >= 18 ? People::handle(slot) : Handle{};
    });
    step();
    step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("rec v2 p0 o0")); /* short rows, clear of their labels */
    CHECK(test::shows("rv19 rp0 ro0 np101")); /* raw before filters; nearest person beyond */
    CHECK(test::shows("h17"));
}

TEST(theRawRowCountsBeforeFiltersAndNamesTheNearestBeyondTheRadius) {
    setup();
    putPedNearby();
    People::set(0, 0xe8, static_cast<uint32_t>(7U << 18U)); /* origin 7: raw, then skipped */
    step();
    step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("rec v0 p0 o0"));        /* tracked: the mission person is left out */
    CHECK(test::shows("rv0 rp1 ro0 nv-"));     /* raw: one person came back; no vehicle at all */
    CHECK(test::shows("m1"));                  /* and the skip is on the detail row */
    test::press(test::openCombo);
    test::frames(2);

    setup();
    People::listAs(EntityKind::Vehicle);
    People::set(1, 0x30, EntityKind::Vehicle);
    People::set(1, 0x70, Vec3{.x = 200.0F, .z = 30.0F}); /* visible down the road, too far */
    step();
    step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("rec v0 p0 o0"));
    CHECK(test::shows("rv0 rp0 ro0 nv200 np200")); /* how far the nearest actually was */
}

TEST(aVehicleDownTheRoadInsideTheTrafficRadiusIsTracked) {
    setup();
    People::listAs(EntityKind::Vehicle);
    People::set(1, 0x30, EntityKind::Vehicle);
    /* 120 m east: outside the old 80 m reach that read v0 in traffic, inside the World
     * traffic page's 150 m the recorder now matches, outside the people radius. */
    People::set(1, 0x70, Vec3{.x = 120.0F, .z = 30.0F});
    step();
    step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("rec v1 p0 o0"));
    CHECK(test::shows("rv1 rp0 ro0 np120"));
}

TEST(aDenseStreetSharingThePlayersHandleLoStillTracksToTheCaps) {
    setup();
    /* tv36 in traffic: raw rv108 rp106 ro501, m1 h0, yet tracked v0 p0 o0. Every
     * counted gate was near zero, so the one uncounted gate -- the snapshot loop's
     * lo-only sameEntity exclusion against the player/ride -- dropped them all: in a
     * dense street the handle lo is evidently not unique. The player and ride are
     * already excluded by object identity, so that gate is gone. Here 120 entities
     * (one pool listed as vehicles, people and objects alike) all mint handles
     * sharing the player's lo, the player seated in slot 1 (handle 0x101, as the
     * pedVehicle native answers), and slot 2 is a mission entity. */
    using Dense = test::FakeEntities<160>;
    Dense::use(EntityKind::Person);
    Dense::listAs(EntityKind::Vehicle);
    Dense::listAs(EntityKind::Object);
    seated = true;
    carPlace = {.x = 2.0F, .z = 30.0F};
    for (int32_t slot = 0; slot < 120; slot++) {
        Dense::set(slot, 0x70,
                   Vec3{.x = 1.0F + (0.5F * static_cast<float>(slot % 30)),
                        .y = static_cast<float>(slot / 30),
                        .z = 30.0F});
    }
    Dense::set(2, 0xe8, static_cast<uint32_t>(7U << 18U)); /* origin 7: a mission's own */
    test::put(addresses::entityHandle, +[](uintptr_t /*object*/, Handle *out, int32_t /*mode*/) {
        *out = {.lo = fake::player.lo, .hi = 1}; /* every handle shares the player's lo */
    });
    for (int32_t i = 0; i < 10; i++) step();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::shows("rec v16 p24 o8")); /* tracked to the caps, lo collision or not */
    /* Raw: the ride is left out of the vehicle list by visitNear, but the same pool
     * cross-lists it as a person and an object, where collectInto's identity gate
     * drops it (i2). t306: sort truncation 70+46+94 and keep-cap stops 32+48+16. */
    CHECK(test::shows("rv119 rp120 ro120 i2 t306"));
    CHECK(test::shows("m3 h0 s-1/-1")); /* the mission entity, skipped once per kind */
}