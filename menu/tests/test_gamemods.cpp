#include "check.hpp"
#include "recorded.hpp"

#include "gamemods/gamemods.hpp"
#include "ol/ol.hpp"

using namespace ol;

namespace {

/* The game's frame-rate numbers, as the menu finds them. */
uint32_t fpsVar;
uint32_t frameTarget;
float floatA;
float floatB;
uint8_t frameLock;

constexpr float stockFloat = 0.001F;
constexpr float frameFloat = 0.00033333F;

void putFps() {
    fpsVar = 0;
    frameTarget = 33333;
    floatA = stockFloat;
    floatB = stockFloat;
    frameLock = 2;
    test::put(menu::addresses::fpsVar, &fpsVar);
    test::put(menu::addresses::fpsFrameTarget, &frameTarget);
    test::put(menu::addresses::fpsFloatA, &floatA);
    test::put(menu::addresses::fpsFloatB, &floatB);
    test::put(menu::addresses::fpsFrameLock, &frameLock);
}

void openGameMods() {
    putFps();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::select("FPS"));
}

} // namespace

TEST(showsTheRadioAndTheFpsChoice) {
    test::start();
    openGameMods();
    CHECK(test::shows("Radio Menu"));
    CHECK(test::shows("Game"));
    CHECK(test::shows("33333 us (30 FPS)"));
    CHECK_EQUAL(frameTarget, 33333U);
}

TEST(holdsEachFpsChoiceAsDataAndGivesTheGameBack) {
    test::start();
    openGameMods();

    test::press(buttons::padRight); /* 40 FPS */
    test::frame();
    CHECK_EQUAL(frameTarget, 25000U);
    CHECK_EQUAL(floatA, frameFloat);
    CHECK_EQUAL(floatB, frameFloat);
    CHECK_EQUAL(frameLock, 3);

    /* The game puts its own float back; the next frame holds the choice again. */
    floatB = stockFloat;
    test::frame();
    CHECK_EQUAL(floatB, frameFloat);

    test::press(buttons::padRight); /* 60 FPS: only the floats change */
    test::frame();
    CHECK_EQUAL(frameTarget, 33333U);
    CHECK_EQUAL(floatA, frameFloat);
    CHECK_EQUAL(frameLock, 2);

    test::press(buttons::padRight); /* Unlock FPS */
    test::frame();
    CHECK_EQUAL(frameTarget, 16666U);
    CHECK_EQUAL(frameLock, 2); /* never Leonida's 0xff */

    test::press(buttons::padLeft);
    test::press(buttons::padLeft);
    test::press(buttons::padLeft); /* Game again */
    test::frame();
    CHECK_EQUAL(frameTarget, 33333U);
    CHECK_EQUAL(floatA, stockFloat);
    CHECK_EQUAL(floatB, stockFloat);
    CHECK_EQUAL(frameLock, 2);
}

TEST(refusesWhenAnotherFpsPatchClaimedTheVariable) {
    test::start();
    openGameMods();
    fpsVar = 99;
    test::press(buttons::padRight);
    test::frame();
    CHECK_EQUAL(frameTarget, 33333U);
    CHECK_EQUAL(floatA, stockFloat);
    CHECK_EQUAL(test::game.message, "FPS: another FPS patch seems to be on, so nothing was changed.");
    CHECK(test::shows("Game"));
}

TEST(refusesWhenTheFrameTargetIsNotAsExpected) {
    test::start();
    openGameMods();
    frameTarget = 123;
    test::press(buttons::padRight);
    test::frame();
    CHECK_EQUAL(frameTarget, 123U);
    CHECK_EQUAL(floatA, stockFloat);
    CHECK(test::shows("Game"));
}

TEST(appliesTheSavedFpsChoice) {
    test::start("gamemods_fps=2\n"); /* 60 FPS */
    putFps();
    test::openMenu();
    test::frames(10);
    CHECK_EQUAL(frameTarget, 33333U);
    CHECK_EQUAL(floatA, frameFloat);
    CHECK_EQUAL(floatB, frameFloat);
}
