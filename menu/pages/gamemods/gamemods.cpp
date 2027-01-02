#include "gamemods/gamemods.hpp"

#include "gamemods/rewind.hpp"
#include "gamemods/tv.hpp"

#include "misc/misc.hpp"

using namespace ol;

/*
 * Game Mods: the radio, which already has a page of its own in Screen & sound, and the FPS choice of
 * Leonida's VI-Patches page.
 *
 * Leonida patches four places in the game's code at startup and then writes four data variables
 * and a frame-lock divider byte every frame. This menu cannot write code, so it does what Leonida
 * itself does when the code is locked: it holds the choice as data only. The variable the patched
 * code would read (fps_var) is therefore only read here, to tell whether another FPS patch has
 * claimed it; it is never written. The divider byte is never given Leonida's 0xff, which only its
 * own 120 Hz code patches understand.
 */

namespace {

enum FpsChoice : int32_t { fpsGame = 0, fps40 = 1, fps60 = 2, fpsUnlock = 3 };

int32_t fpsChoice;
constexpr const char *fpsNames[] = {"Game", "40 FPS", "60 FPS", "Unlock FPS", nullptr};

/* What the game had before the choice was first changed, to give it back on Game and on stop. */
bool hasSaved;
uint32_t savedTarget;
float savedFloatA;
float savedFloatB;
uint8_t savedDivider;

/* A choice that was refused is not tried again until the player chooses again. */
bool refused;

/* After stop, frame runs on for a while; it must not put the choice back. */
bool stopped;

constexpr float frameFloat = 0.00033333F; /* the value Leonida writes for every choice but Game */

void writeValues(uint32_t target, float floatA, float floatB, uint8_t divider) {
    memory::write<uint32_t>(menu::addresses::fpsFrameTarget.get(), target);
    memory::write<float>(menu::addresses::fpsFloatA.get(), floatA);
    memory::write<float>(menu::addresses::fpsFloatB.get(), floatB);
    memory::write<uint8_t>(menu::addresses::fpsFrameLock.get(), divider);
}

void giveBack() {
    if (hasSaved) {
        writeValues(savedTarget, savedFloatA, savedFloatB, savedDivider);
        hasSaved = false;
    }
}

void refuse(const char *why) {
    refused = true;
    fpsChoice = fpsGame;
    showProblem(why);
}

/* Takes the snapshot, unless the game does not look as expected or another patch is on. */
bool takeSnapshot() {
    constexpr uint32_t shortestTarget = 8000;  /* 125 frames a second */
    constexpr uint32_t longestTarget = 50000;  /* 20 frames a second */
    const auto target = memory::read<uint32_t>(menu::addresses::fpsFrameTarget.get());
    if (target < shortestTarget || target > longestTarget) {
        refuse("FPS: the game's frame target was not what was expected, so nothing was changed.");
        return false;
    }
    const auto fpsVar = memory::read<uint32_t>(menu::addresses::fpsVar.get());
    const uint32_t gameFps = (1000000U + (target / 2U)) / target;
    if (fpsVar != 0 && fpsVar != gameFps) {
        /* As in Leonida's loader: a claimed variable with no patch of ours means another FPS patch. */
        refuse("FPS: another FPS patch seems to be on, so nothing was changed.");
        return false;
    }
    savedTarget = target;
    savedFloatA = memory::read<float>(menu::addresses::fpsFloatA.get());
    savedFloatB = memory::read<float>(menu::addresses::fpsFloatB.get());
    savedDivider = memory::read<uint8_t>(menu::addresses::fpsFrameLock.get());
    hasSaved = true;
    return true;
}

void frame() {
    if (stopped || !areKnown(fpsNeeds)) {
        return;
    }
    if (fpsChoice == fpsGame) {
        giveBack();
        return;
    }
    if (refused || (!hasSaved && !takeSnapshot())) {
        return;
    }
    /* Written every frame: without the code patches, the game puts its own values back. */
    switch (fpsChoice) {
    case fps40:
        writeValues(25000, frameFloat, frameFloat, 3);
        break;
    case fps60:
        /* Leonida at a 60 Hz display changes only the two floats. */
        writeValues(savedTarget, frameFloat, frameFloat, savedDivider);
        break;
    case fpsUnlock:
        writeValues(16666, frameFloat, frameFloat, 2);
        break;
    default:
        break;
    }
}

void writeTarget(TextWriter &out) {
    const auto target = memory::read<uint32_t>(menu::addresses::fpsFrameTarget.get());
    if (target == 0) {
        out.append("-");
        return;
    }
    out.append(target, " us (", (1000000U + (target / 2U)) / target, " FPS)");
}

constexpr Setting settings[] = {
    {"gamemods_fps", fpsChoice, fpsNames, fpsGame},
    {"gamemods_tv", tvCustom, false},
    {"gamemods_rewind", rewindOn, true},
    {"gamemods_rewind_speed", rewindSpeed, rewindSpeedNames, 1},
    {"gamemods_rewind_sound", rewindSound, true},
    {"gamemods_rewind_effect", rewindEffect, rewindEffectNames, 0},
    {"gamemods_rewind_strength", rewindStrength, rewindStrengthRange},
    {"gamemods_rewind_trail", rewindTrail, rewindTrailRange},
};

constexpr Item items[] = {
    Section("Radio"),
    Submenu("Radio Menu", radioPage).about("Station, songs and volume; the same page as in Screen & sound"),
    Section("VI-Patches"),
    Choice("FPS", fpsChoice, fpsNames)
        .icon(icons::bolt)
        .onChange([] { refused = false; })
        .needs(fpsNeeds)
        .about("Experimental: held as data only, no code is patched; 40 FPS needs a 120 Hz display"),
    Info("Frame target", writeTarget).needs(fpsNeeds).about("What the game aims at now, to check the choice"),
    Section("Time rewind"),
    Toggle("Rewind (hold L1 + R1)", rewindOn)
        .icon(icons::clock)
        .needs(rewindNeeds)
        .about("Hold L1 + R1 with the menu closed; letting go keeps the moment reached"),
    Choice("Rewind speed", rewindSpeed, rewindSpeedNames).needs(rewindNeeds).about("How fast time runs backwards"),
    Toggle("Reverse sound", rewindSound)
        .needs(rewindNeeds)
        .about("Radio turned down and a loop plays; the game's own sound is not reversed"),
    Choice("Rewind effect", rewindEffect, rewindEffectNames)
        .needs(rewindNeeds)
        .about("The colour wash and trail marks shown while rewinding"),
    Number("Effect strength", rewindStrength, rewindStrengthRange, " %")
        .needs(rewindNeeds)
        .about("How strong the colour wash and trail marks are"),
    Number("Trail length", rewindTrail, rewindTrailRange)
        .needs(rewindNeeds)
        .about("Ghost marks behind you while rewinding; 0 is none"),
    Info("Rewind diagnostics", rewindWriteDiag)
        .needs(rewindNeeds)
        .about("Seconds and snapshots of history held, then vehicles, people and objects tracked"),
    Info("Rewind raw", rewindWriteRaw)
        .needs(rewindNeeds)
        .about("Raw nearby counts before filters, identity/truncated skips or nearest distance"),
    Info("Rewind detail", rewindWriteDetail)
        .needs(rewindNeeds)
        .about("Applied, skipped, seat, future-held, gone, ejections, warps, and last refusal"),
    Info("Rewind applied", rewindWriteApplied)
        .needs(rewindNeeds)
        .about("Vehicles, people and objects playback applied last frame, and the total"),
    Section("TV"),
    Submenu("TV Menu", tvPage)
        .icon(icons::screen)
        .about("A picture from the tv folder on a TV of the game that is on"),
};

} // namespace

const Feature gameModsFeature = {
    .settings = settings,
    .init =
        [] {
            stopped = false;
            refused = false;
            hasSaved = false;
            rewindInit();
            tvInit();
        },
    .frame =
        [] {
            frame();
            rewindFrame();
            tvFrame();
        },
    .render = tvRender,
    .hudGone = tvHudGone,
    .stop =
        [] {
            stopped = true;
            giveBack();
            rewindStop();
            tvStop();
            return true;
        },
    .leaveHud = tvLeaveHud,
};

const Page gameModsPage = {.title = "Game Mods Menu", .items = items};
