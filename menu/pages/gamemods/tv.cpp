#include "gamemods/tv.hpp"

#include "common/game_lock.hpp"
#include "misc/my_music.hpp"
#include "misc/radio.hpp"

using namespace ol;

/*
 * Custom TV: a still picture on a television of the game.
 *
 * The loader reads a PNG from the tv folder (a test pattern when there is none) and leaves it in
 * the shared block. Here the game's own television tables are read to find screens that are on
 * and the clips they are showing. There are two ways onto the screen:
 *
 * - The clip's own picture, when it is the small 640 by 360, format 28, linear one: the picture
 *   is written into it every frame, because the game draws the clip into it again. Nothing else
 *   is written, and stopping is just stopping writing.
 * - A clip of our own, when the game's clip picture cannot be written. On the console it is
 *   1920 by 1088, format 29 and swizzled (tiling 255), so writing it would come out scrambled.
 *   Then a picture of our own is made (see ol/tv.hpp), a view of it is made here, and both are
 *   registered in a free place in the game's table of clips it makes itself, under a clip id of
 *   ours. Each television's channel is then pointed at that id, and the game itself shows our
 *   picture. The original clip ids are remembered and given back on stop; the place in the table
 *   is emptied once every television has its own clip back. The picture and the view are never
 *   freed: one of each, left behind on purpose, is safer than freeing what the game may still
 *   be showing.
 *
 * The tables are checked before every write, under the game's television lock, and the Status
 * rows show what was found. When what is found is not what a television should look like, or
 * another takeover already has the television, nothing is written and the switch turns itself
 * off with a word about it, as the FPS choice refuses. A picture or view of our own that could
 * not be made does the same, with where it stopped as st= in the Own row; turning the switch
 * on again tries again, so one bad attempt does not brick the session. A television that is merely not there
 * yet, or not on a channel that can be taken, is waited for instead.
 */

bool tvCustom;

namespace {

void stopStream();
void writeStream(TextWriter &out);
void writeStreamDiag(TextWriter &out);

/* The shape of the game's tables. A clip record holds its picture at 72 and its view at 88. */
constexpr uintptr_t recordSize = 144;
constexpr int32_t dynamicRecords = 10; /* tv_clip_count must say this, or the addresses are wrong */
constexpr int32_t builtinRecords = 32;
constexpr uintptr_t screenGroupSize = 8464;  /* 16 screens of 528, and which of them are on */
constexpr uintptr_t screenSize = 528;
constexpr uintptr_t channelGroupSize = 272; /* 16 channels of 16, after 16 bytes of which are on */
constexpr uintptr_t channelSize = 16;
constexpr int32_t mostInGroup = 16;
constexpr uint32_t mostGroups = 65; /* the game never has this many; at or over it, do not trust it */
constexpr int32_t mostTaken = 8;    /* televisions taken at once, as Leonida caps it */
constexpr int32_t mostCandidates = 16;

/* The kinds of screen that are televisions. */
constexpr uint32_t screenHashes[] = {0x84b563a8, 0xa928f050, 0xd5d4cbdb, 0xbff1c174};

/* The clip id a television takeover registers for itself, Leonida's and now ours. If it is there
 * pointing at a picture and view that are not ours, somebody else has the television. */
constexpr uint32_t ourClip = 0x4c454f54;

/* Frames of "not as expected" before the switch gives up, so a clip that is still loading, or a
 * table that is still being made, does not turn it off at once. */
constexpr int32_t badFramesBeforeRefusal = 90;

/* The picture of our own is rewritten this often even when it has not changed, in case the game
 * cleared it. Between rewrites it just stays there; the game is not drawing over it. */
constexpr int32_t framesBetweenRewrites = 60;

/* The view of our own picture is tried this many frames before giving up for now: the picture
 * may still be settling when it is first asked for. Turning Custom TV on again tries again,
 * up to mostViewAttempts view factory calls in a menu session. */
constexpr int32_t viewFramesBeforeRefusal = 30;
constexpr int32_t mostViewAttempts = 90;

/* Frames of waiting for the picture of our own (asked for, or being looked for inside the image
 * the factory made) before the switch turns itself off with a word about it. Not latched: turning
 * it on again asks again. A fresh factory attempt, or the image arriving, starts the count again. */
constexpr int32_t waitFramesBeforeRefusal = 900;

enum class Verdict : uint8_t {
    NotScanned,
    WrongTables,   /* counts or table pointers are not what a television has */
    OtherTakeover, /* another takeover has registered its clip */
    NoScreen,      /* no television screen near: stand near a TV that is on */
    NoChannel,     /* a screen, but no channel for it yet */
    NotEligible,   /* a channel whose flag says it cannot be taken yet */
    UnknownClip,   /* a channel showing a clip that is not one of the game's own */
    Valid,         /* a television that can be taken was found */
};

enum class Route : uint8_t {
    None,
    ClipTexture,  /* written into the clip's own small picture, every frame */
    OwnTexture,   /* our clip, our picture and view, channels pointed at it */
    WaitingImage, /* our clip is needed, but the picture of our own is not made yet */
    Failed,       /* the picture or view of our own could not be made this try */
};

/* One television screen and its channel, as found in the tables. */
struct Candidate {
    uintptr_t screen = 0;
    uintptr_t slot = 0;
    uint64_t key = 0;
    uint32_t clip = 0;      /* what the channel says now; ourClip while we have it */
    uint32_t effective = 0; /* the game's own clip behind it: clip, or the remembered original */
    uint8_t flags = 0;
    bool known = false;    /* effective is one of the game's own clips */
    bool eligible = false; /* and its flag says it may be taken */
};

/* What the last look at the tables found, for the Status rows and the writes. */
struct Diag {
    Verdict verdict = Verdict::NotScanned;
    uint32_t clipCount = 0;
    uint32_t screenCount = 0;
    uint32_t channelCount = 0;
    int32_t freeRecord = -1;  /* first free place for a clip of the game's own making */
    int32_t fakeRecord = -1;  /* the place carrying ourClip, when there is one */
    bool fakePresent = false;
    bool fakeOurs = false;    /* it points at our picture or view */
    bool recordReady = false; /* its flags let televisions be taken this frame */
    int32_t screensFound = 0;
    uint32_t hash = 0;
    uint64_t key = 0;
    uint16_t state = 0;
    uint32_t clip = 0;
    uint8_t flags = 0;
    bool known = false;
    bool eligible = false;
    uintptr_t texture = 0; /* the clip's own picture, of the first television that can be taken */
    uintptr_t view = 0;
    bool textureVtable = false;
    bool viewVtable = false;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t depth = 0;  /* +60: one picture, not an array */
    uint8_t format = 0;  /* +63 */
    uint16_t tiling = 0; /* +64: 0 is linear; anything else is swizzled and must not be written */
    uint8_t byte66 = 0;  /* mip count */
    uint8_t viewFormat = 0;
    uint32_t size = 0;
    uint32_t pitch = 0; /* bytes a row of the clip's picture takes, when it can be written */
    uintptr_t pixels = 0;
    bool smallValid = false; /* the clip's picture is the small linear one that can be written */

    [[nodiscard]] bool isHard() const {
        return verdict == Verdict::WrongTables || verdict == Verdict::OtherTakeover;
    }
};

struct Scan {
    Diag diag;
    Candidate candidates[mostCandidates];
    int32_t candidateCount = 0;
    bool hasScreen = false;
};

/* A television we have taken, and the clip to give it back. Kept while it is out of sight, so
 * it can be given back when it is seen again; the newest clip the game put on it is remembered,
 * so a channel change under us is what it returns to. */
struct Taken {
    uint64_t key = 0;
    uint32_t original = 0;
};

Diag diag;
Route route = Route::None;
Taken taken[mostTaken];
int32_t takenCount = 0;
uintptr_t ourView = 0;
bool viewFailed = false; /* the view could not be made this try; turning Custom TV on tries again */
bool ownBad = false;     /* the picture of our own was not as expected here; likewise */
Tv::OwnStage ownStage = Tv::OwnStage::None; /* where the menu's own checks stopped, for the rows */
Tv::OwnStage viewStage = Tv::OwnStage::None; /* where making the view last stopped; kept at the cap */
int32_t viewTries = 0;                      /* view factory calls this try */
int32_t viewAttempts = 0;                   /* view factory calls this menu session */
int32_t waitFrames = 0;                     /* frames waiting for the picture of our own */
int32_t waitAttempts = 0;                   /* the factory attempt the wait count belongs to */
Tv::OwnState waitState = Tv::OwnState::Idle;
bool recordRegistered = false;
bool stopped = false;
bool writing = false;  /* the clip's picture was written this frame */
bool taking = false;   /* a channel points at our clip this frame */
int32_t badFrames = 0;
uint32_t writes = 0;
uint32_t writtenSerial = 0; /* the picture last written into our own, by Tv::pictureSerial */
uint32_t presentedFrame = 0; /* the movie frame last written into our own, by Tv::frameSerial */
bool ownWritten = false;
int32_t framesSinceWrite = 0;

bool isScreenHash(uint32_t hash) {
    for (const uint32_t known : screenHashes) {
        if (hash == known) {
            return true;
        }
    }
    return false;
}

/* Whether a pointer could be one of the game's objects at all. */
bool plausible(uintptr_t pointer) {
    return pointer >= 0x10000 && (pointer & 7U) == 0 && memory::isReadable(pointer, 1);
}

Taken *takenOf(uint64_t key) {
    for (int32_t place = 0; place < takenCount; place++) {
        if (taken[place].key == key) {
            return &taken[place];
        }
    }
    return nullptr;
}

void dropTaken(int32_t place) {
    taken[place] = taken[--takenCount];
}

/* The channel of the screen with this key, or 0. Fills in the clip and its flags when found. */
uintptr_t channelOf(uintptr_t channels, uint32_t channelCount, uint64_t key, Candidate &out) {
    for (uint32_t group = 0; group < channelCount; group++) {
        const uintptr_t entry = channels + (group * channelGroupSize);
        for (int32_t place = 0; place < mostInGroup; place++) {
            if (memory::read<int8_t>(entry + static_cast<uintptr_t>(place)) < 0) {
                continue;
            }
            const uintptr_t slot = entry + mostInGroup + (static_cast<uintptr_t>(place) * channelSize);
            if (memory::read<uint64_t>(slot) != key) {
                continue;
            }
            out.clip = memory::read<uint32_t>(slot + 8);
            out.flags = memory::read<uint8_t>(slot + 13);
            return slot;
        }
    }
    return 0;
}

/* The game's own clip record with this id, or 0. */
uintptr_t recordOf(uint32_t clip) {
    if (clip == 0 || clip == ourClip) {
        return 0;
    }
    const uintptr_t first = menu::addresses::tvBuiltinClips.get();
    for (int32_t place = 0; place < builtinRecords; place++) {
        const uintptr_t record = first + (static_cast<uintptr_t>(place) * recordSize);
        if (memory::read<uint32_t>(record) == clip) {
            return record;
        }
    }
    return 0;
}

/* The clip's own picture, for the Status rows and to tell whether it can be written directly.
 * Only the small shape is written: 640 by 360, format 28, linear, one mip, pitch from its size
 * as Leonida takes it. The large picture the console showed (1920 by 1088, format 29, swizzled)
 * is not written at all; it goes to the clip of our own instead. */
void readClipTexture(Diag &found, uintptr_t record) {
    found.texture = memory::readPointer(record + 72);
    found.view = memory::readPointer(record + 88);
    if (plausible(found.texture) && memory::isReadable(found.texture, 128)) {
        found.textureVtable = memory::read<uintptr_t>(found.texture) == menu::addresses::tvTextureVtable.get();
        found.width = memory::read<uint16_t>(found.texture + 56);
        found.height = memory::read<uint16_t>(found.texture + 58);
        found.depth = memory::read<uint16_t>(found.texture + 60);
        found.format = memory::read<uint8_t>(found.texture + 63);
        found.tiling = memory::read<uint16_t>(found.texture + 64);
        found.byte66 = memory::read<uint8_t>(found.texture + 66);
        found.size = memory::read<uint32_t>(found.texture + 84);
        found.pixels = memory::readPointer(found.texture + 24);
    }
    if (plausible(found.view) && memory::isReadable(found.view, 32)) {
        found.viewVtable = memory::read<uintptr_t>(found.view) == menu::addresses::tvViewVtable.get();
        found.viewFormat = memory::read<uint8_t>(found.view + 19);
    }
    constexpr uint32_t rowBytes = Tv::width * Tv::pixelSize;
    if (found.width == Tv::width && found.height == Tv::height && found.format == 28 && found.size % Tv::height == 0) {
        found.pitch = found.size / Tv::height;
    }
    found.smallValid = found.textureVtable && found.viewVtable && found.width == Tv::width &&
                       found.height == Tv::height && found.format == 28 && found.depth == 1 && found.tiling == 0 &&
                       found.byte66 == 1 && found.pitch >= rowBytes && found.pitch % 4 == 0 &&
                       static_cast<uint64_t>(found.pitch) * Tv::height <= found.size && plausible(found.pixels) &&
                       memory::isReadable(found.pixels, static_cast<size_t>(found.pitch) * Tv::height);
}

/* Reads the tables and says what is there. The television lock is held by the caller. */
Scan scan() {
    Scan found;
    Diag &out = found.diag;
    out.clipCount = memory::read<uint32_t>(menu::addresses::tvClipCount.get());
    out.screenCount = memory::read<uint32_t>(menu::addresses::tvScreenCount.get());
    out.channelCount = memory::read<uint32_t>(menu::addresses::tvChannelCount.get());
    const uintptr_t screens = memory::readPointer(menu::addresses::tvScreens.get());
    const uintptr_t channels = memory::readPointer(menu::addresses::tvChannels.get());
    if (out.clipCount != dynamicRecords || out.screenCount >= mostGroups || out.channelCount >= mostGroups ||
        (out.screenCount > 0 && !plausible(screens)) || (out.channelCount > 0 && !plausible(channels))) {
        out.verdict = Verdict::WrongTables;
        return found;
    }

    const Tv::OwnTexture own = Tv::ownState() == Tv::OwnState::Ready ? Tv::ownTexture() : Tv::OwnTexture{};
    const uintptr_t dynamic = menu::addresses::tvClipRecords.get();
    for (int32_t place = 0; place < dynamicRecords; place++) {
        const uintptr_t record = dynamic + (static_cast<uintptr_t>(place) * recordSize);
        const uint32_t id = memory::read<uint32_t>(record);
        if (id == ourClip) {
            out.fakePresent = true;
            out.fakeRecord = place;
            out.fakeOurs = (own.texture != 0 && memory::readPointer(record + 72) == own.texture) ||
                           (ourView != 0 && memory::readPointer(record + 88) == ourView);
            out.recordReady = (memory::read<uint8_t>(record + 117) & 0xcU) == 0;
            continue;
        }
        const bool free = id == 0 && memory::read<uint16_t>(record + 4) == 0xffff &&
                          memory::read<uint16_t>(record + 117) == 0 && memory::readPointer(record + 72) == 0 &&
                          memory::readPointer(record + 88) == 0;
        if (free && out.freeRecord < 0) {
            out.freeRecord = place;
        }
    }

    /* Every television screen that has a channel, up to as many as could be taken and a few more
     * for giving back. The first screen at all is remembered for the Status rows. */
    Diag firstScreen;
    bool hasFirstScreen = false;
    for (uint32_t group = 0; group < out.screenCount; group++) {
        const uintptr_t entry = screens + (group * screenGroupSize);
        for (int32_t place = 0; place < mostInGroup; place++) {
            if (memory::read<int8_t>(entry + static_cast<uintptr_t>(place)) < 0) {
                continue;
            }
            const uintptr_t screen = entry + (static_cast<uintptr_t>(place) * screenSize);
            const uint32_t hash = memory::read<uint32_t>(screen + 32);
            const uint64_t key = memory::read<uint64_t>(screen + 16);
            if (!isScreenHash(hash) || key == 0) {
                continue;
            }
            out.screensFound++;
            found.hasScreen = true;
            if (!hasFirstScreen) {
                firstScreen.hash = hash;
                firstScreen.key = key;
                firstScreen.state = memory::read<uint16_t>(screen + 133);
                hasFirstScreen = true;
            }
            if (found.candidateCount >= mostCandidates) {
                continue;
            }
            Candidate candidate;
            candidate.screen = screen;
            candidate.key = key;
            candidate.slot = channelOf(channels, out.channelCount, key, candidate);
            if (candidate.slot == 0) {
                continue;
            }
            const Taken *held = takenOf(key);
            candidate.effective = candidate.clip == ourClip ? (held ? held->original : 0) : candidate.clip;
            candidate.known = recordOf(candidate.effective) != 0;
            candidate.eligible = (candidate.flags & 2U) != 0 && candidate.known;
            found.candidates[found.candidateCount++] = candidate;
        }
    }

    if (out.fakePresent && !out.fakeOurs) {
        out.verdict = Verdict::OtherTakeover;
    } else if (found.candidateCount == 0) {
        out.verdict = found.hasScreen ? Verdict::NoChannel : Verdict::NoScreen;
    } else {
        out.verdict = Verdict::UnknownClip;
        for (int32_t place = 0; place < found.candidateCount; place++) {
            if (found.candidates[place].eligible) {
                out.verdict = Verdict::Valid;
                break;
            }
            if ((found.candidates[place].flags & 2U) == 0) {
                out.verdict = Verdict::NotEligible;
            }
        }
    }

    /* The Status rows show the first television that can be taken, or the first that was found. */
    const Candidate *shown = nullptr;
    for (int32_t place = 0; place < found.candidateCount && !shown; place++) {
        if (found.candidates[place].eligible) {
            shown = &found.candidates[place];
        }
    }
    if (!shown && found.candidateCount > 0) {
        shown = &found.candidates[0];
    }
    if (shown) {
        out.hash = memory::read<uint32_t>(shown->screen + 32);
        out.key = shown->key;
        out.state = memory::read<uint16_t>(shown->screen + 133);
        out.clip = shown->clip;
        out.flags = shown->flags;
        out.known = shown->known;
        out.eligible = shown->eligible;
        if (const uintptr_t record = recordOf(shown->effective)) {
            readClipTexture(out, record);
        }
    } else if (hasFirstScreen) {
        out.hash = firstScreen.hash;
        out.key = firstScreen.key;
        out.state = firstScreen.state;
    }
    return found;
}

/*
 * Writes the picture into the clip's own small picture, row by row at its pitch. The shared
 * picture is blue, green, red, opacity; this path has always written red, green, blue, opacity
 * into the clip's picture, and it is kept as it was. Checked just before.
 */
bool writeClipPicture(const Diag &found) {
    constexpr size_t rowBytes = Tv::width * Tv::pixelSize;
    const uint8_t *const picture = Tv::pixels();
    uint8_t row[rowBytes];
    for (int32_t y = 0; y < Tv::height; y++) {
        const uint8_t *const source = picture + (static_cast<size_t>(y) * rowBytes);
        for (int32_t x = 0; x < Tv::width; x++) {
            uint8_t *const pixel = &row[static_cast<size_t>(x) * Tv::pixelSize];
            pixel[0] = source[x * Tv::pixelSize + 2];
            pixel[1] = source[x * Tv::pixelSize + 1];
            pixel[2] = source[x * Tv::pixelSize];
            pixel[3] = 255;
        }
        if (!memory::writeBytes(found.pixels + (static_cast<uintptr_t>(y) * found.pitch), row, rowBytes)) {
            return false;
        }
    }
    return true;
}

/*
 * Writes the picture into the picture of our own, red, green, blue, opacity: the shared
 * picture is blue, green, red, so red and blue change places, exactly as the clip route
 * does. Frank's channels settled the order the comment here used to debate: skin was blue
 * with walls neutral on this route, which no colour matrix does and a swap does exactly;
 * the stream tags and conversion were probed correct (bt709 limited). Both routes now
 * write the same byte order into the same format 28/29 texture.
 */
bool writeOwnPicture(const Tv::OwnTexture &own) {
    constexpr size_t rowBytes = Tv::width * Tv::pixelSize;
    if (own.pitch < rowBytes || static_cast<uint64_t>(own.pitch) * Tv::height > own.size) {
        return false;
    }
    const uint8_t *const picture = Tv::pixels();
    uint8_t row[rowBytes];
    for (int32_t y = 0; y < Tv::height; y++) {
        const uint8_t *const source = picture + (static_cast<size_t>(y) * rowBytes);
        for (int32_t x = 0; x < Tv::width; x++) {
            uint8_t *const pixel = &row[static_cast<size_t>(x) * Tv::pixelSize];
            pixel[0] = source[x * Tv::pixelSize + 2];
            pixel[1] = source[x * Tv::pixelSize + 1];
            pixel[2] = source[x * Tv::pixelSize];
            pixel[3] = 255; /* fully opaque */
        }
        if (!memory::writeBytes(own.pixels + (static_cast<uintptr_t>(y) * own.pitch), row, rowBytes)) {
            return false;
        }
    }
    return true;
}

/*
 * The picture of our own, checked again here where the vtables are known. Leonida's checks and
 * no more: the picture's own vtable, 640 by 360, format 28 or 29, one mip, a size that divides
 * into whole rows, and the pixels where it said. The wrapper's vtable is not required — the
 * wrapper is not used again once the picture is out of it, and Leonida only reads through it —
 * and neither are depth or tiling, which Leonida never checks. Those three are shown in the
 * Own row instead, so one build either works or says which check it failed, as st=.
 */
Tv::OwnStage ownCheck(const Tv::OwnTexture &own) {
    if (!plausible(own.texture) || !memory::isReadable(own.texture, 128) ||
        memory::read<uintptr_t>(own.texture) != menu::addresses::tvTextureVtable.get()) {
        return Tv::OwnStage::MenuVtable;
    }
    if (memory::read<uint16_t>(own.texture + 56) != Tv::width ||
        memory::read<uint16_t>(own.texture + 58) != Tv::height) {
        return Tv::OwnStage::Dims;
    }
    const uint8_t format = memory::read<uint8_t>(own.texture + 63);
    if ((format != 28 && format != 29) || format != own.format) {
        return Tv::OwnStage::Format;
    }
    if (memory::read<uint8_t>(own.texture + 66) != 1) {
        return Tv::OwnStage::Mips;
    }
    if (memory::read<uint32_t>(own.texture + 84) != own.size || own.pitch < Tv::width * Tv::pixelSize ||
        own.pitch % 4 != 0 || static_cast<uint64_t>(own.pitch) * Tv::height > own.size) {
        return Tv::OwnStage::SizePitch;
    }
    if (!plausible(own.pixels) || memory::readPointer(own.texture + 24) != own.pixels ||
        !memory::isReadable(own.pixels, static_cast<size_t>(own.pitch) * Tv::height)) {
        return Tv::OwnStage::Pixels;
    }
    return Tv::OwnStage::None;
}

/*
 * Makes the view of the picture of our own, as Leonida makes its views from its main loop:
 * view(picture, &{0, 0xfff, format}, 0), in the picture's own format, 28 or 29. Tried once a
 * frame for a while before giving up for now, with where it stopped kept for the rows; turning
 * Custom TV on again tries again. The view is never freed.
 */
void makeView(const Tv::OwnTexture &own) {
    if (viewAttempts >= mostViewAttempts) {
        viewFailed = true; /* the session's view attempts are used up; do not call again */
        return;
    }
    struct ViewDesc {
        uint64_t zero;
        uint32_t mask;
        uint32_t format;
    };
    using CreateView = uintptr_t(uintptr_t texture, const ViewDesc *desc, uint64_t zero);
    const ViewDesc desc = {.zero = 0, .mask = 0xfff, .format = own.format};
    const uintptr_t view = menu::addresses::tvViewCreate.function<CreateView>()(own.texture, &desc, 0);
    viewTries++;
    viewAttempts++;
    if (!plausible(view)) {
        ownStage = viewStage = Tv::OwnStage::ViewNull;
    } else if (!memory::isReadable(view, 32) ||
               memory::read<uintptr_t>(view) != menu::addresses::tvViewVtable.get()) {
        ownStage = viewStage = Tv::OwnStage::ViewVtable;
    } else if (memory::read<uintptr_t>(view + 8) != own.texture) {
        ownStage = viewStage = Tv::OwnStage::ViewBackptr;
    } else {
        ourView = view;
        viewTries = 0;
        ownStage = viewStage = Tv::OwnStage::None;
        log("[ol] tv: view of our own picture ready");
        return;
    }
    if (viewTries >= viewFramesBeforeRefusal || viewAttempts >= mostViewAttempts) {
        viewFailed = true;
        log("[ol] tv: the view of our own picture was not as expected; Custom TV on again tries again");
    }
}

/* Gives one television its own clip back, and takes our view out of its screen. Lock held. */
void restoreCandidate(const Candidate &candidate, const Taken &held) {
    if (candidate.clip == ourClip) {
        memory::write<uint32_t>(candidate.slot + 8, held.original);
    }
    if (ourView != 0 && memory::readPointer(candidate.screen + 104) == ourView) {
        memory::write<uintptr_t>(candidate.screen + 88, 0);
        memory::write<uintptr_t>(candidate.screen + 104, 0);
    }
}

/*
 * Gives back every taken television that can be seen. With drop, the ones given back are
 * forgotten; ones out of sight are kept, to be given back when they are seen again. The place in
 * the clip table is emptied only once nothing is taken any more, id first, so the game never
 * follows our clip id to a place that no longer points at our picture. Lock held.
 */
void restoreSeen(const Scan &found, bool drop) {
    for (int32_t place = takenCount - 1; place >= 0; place--) {
        for (int32_t at = 0; at < found.candidateCount; at++) {
            if (found.candidates[at].key == taken[place].key) {
                restoreCandidate(found.candidates[at], taken[place]);
                if (drop) {
                    dropTaken(place);
                }
                break;
            }
        }
    }
    if (takenCount == 0 && found.diag.fakeOurs) {
        const uintptr_t record =
            menu::addresses::tvClipRecords.get() + (static_cast<uintptr_t>(found.diag.fakeRecord) * recordSize);
        memory::write<uint32_t>(record, 0);
        memory::write<uintptr_t>(record + 72, 0);
        memory::write<uintptr_t>(record + 88, 0);
        recordRegistered = false;
        log("[ol] tv: clip of our own given back");
    }
}

/*
 * Registers the clip of our own in a free place in the game's table, or refreshes it where it
 * already is, every frame while it is wanted: the game may reclaim the place, and this is how
 * Leonida keeps its clip. The id is written last, so the game never sees it before the picture
 * and view it points at. Says whether televisions may be taken this frame. Lock held.
 */
bool registerRecord(Scan &found, const Tv::OwnTexture &own) {
    const int32_t place = found.diag.fakeOurs ? found.diag.fakeRecord : found.diag.freeRecord;
    if (place < 0 || (found.diag.fakePresent && !found.diag.fakeOurs)) {
        return false;
    }
    const uintptr_t record = menu::addresses::tvClipRecords.get() + (static_cast<uintptr_t>(place) * recordSize);
    if (memory::readPointer(record + 72) != own.texture || memory::readPointer(record + 88) != ourView ||
        memory::read<uint32_t>(record) != ourClip) {
        memory::write<uintptr_t>(record + 88, ourView);
        memory::write<uintptr_t>(record + 72, own.texture);
        memory::write<uint32_t>(record, ourClip);
        log("[ol] tv: clip of our own registered");
    }
    recordRegistered = true;
    found.diag.fakePresent = true;
    found.diag.fakeOurs = true;
    found.diag.fakeRecord = place;
    found.diag.recordReady = (memory::read<uint8_t>(record + 117) & 0xcU) == 0;
    return found.diag.recordReady;
}

/*
 * Points every television that can be taken at the clip of our own, up to the cap. A television
 * the game put another known clip on while we had it is taken again, and that clip is what it
 * will be given back. One on an unknown clip, or whose flag cleared, is given its clip back for
 * now and taken again when it can be. Lock held, record registered and ready.
 */
void takeCandidates(const Scan &found) {
    for (int32_t at = 0; at < found.candidateCount; at++) {
        const Candidate &candidate = found.candidates[at];
        Taken *held = takenOf(candidate.key);
        if (candidate.clip == ourClip) {
            if (held && candidate.eligible) {
                taking = true;
            } else if (held) {
                restoreCandidate(candidate, *held);
            }
            continue;
        }
        if (!candidate.eligible) {
            continue; /* an unknown clip is never taken over */
        }
        if (!held) {
            if (takenCount >= mostTaken) {
                continue;
            }
            held = &taken[takenCount++];
            held->key = candidate.key;
        }
        held->original = candidate.clip;
        memory::write<uint32_t>(candidate.slot + 8, ourClip);
        taking = true;
    }
}

void refuse(const char *help, const char *why) {
    stopStream();
    tvCustom = false;
    writing = false;
    taking = false;
    badFrames = 0;
    showProblem(help);
    log(why);
}

void refuseVerdict(Verdict verdict) {
    if (verdict == Verdict::OtherTakeover) {
        refuse("TV: another television takeover is already on, so nothing was changed.",
               "[ol] tv: another takeover has the television; Custom TV turned off");
    } else {
        refuse("TV: the game's television tables were not what was expected, so nothing was changed. "
               "Screenshot the Status rows in TV Menu.",
               "[ol] tv: the television tables were not as expected; Custom TV turned off");
    }
}

/* The stage to show: the menu's own checks when they stopped it, else the base's. */
int32_t shownStage() {
    if (viewFailed) {
        return static_cast<int32_t>(viewStage);
    }
    if (ownBad || (ourView == 0 && viewTries > 0) || ownStage == Tv::OwnStage::WaitTimeout) {
        return static_cast<int32_t>(ownStage);
    }
    return static_cast<int32_t>(Tv::ownDiag().stage);
}

void refuseOwn() {
    route = Route::Failed;
    static char help[192];
    TextWriter(help).append("TV: a picture of our own could not be made for the television (st=", shownStage(),
                            "), so nothing was changed. Turn Custom TV on to try again. "
                            "Screenshot the Status rows in TV Menu.");
    refuse(help, "[ol] tv: the picture or view of our own failed; Custom TV turned off");
}

void refuseWait() {
    route = Route::Failed;
    ownStage = Tv::OwnStage::WaitTimeout;
    refuse("TV: the picture of our own was asked for but never arrived (st=16), so nothing was "
           "changed. Turn Custom TV on to try again. Screenshot the Status rows in TV Menu.",
           "[ol] tv: waiting for the picture of our own timed out; Custom TV turned off");
}

void writeStatus(TextWriter &out) {
    if (Tv::isPlaying()) {
        writeStream(out);
        return;
    }
    if (taking) {
        out.append("own picture on the TV");
        return;
    }
    if (writing) {
        out.append("writing the picture to the TV");
        return;
    }
    if (!tvCustom) {
        out.append(diag.verdict == Verdict::NotScanned ? "off" : "off, diagnostics below");
        return;
    }
    if (route == Route::WaitingImage) {
        out.append("waiting for own picture ", waitFrames);
        if (const int32_t stage = shownStage(); stage != 0) {
            out.append(" st=", stage);
        }
        return;
    }
    if (route == Route::Failed) {
        out.append("own picture failed");
        return;
    }
    switch (diag.verdict) {
    case Verdict::Valid:
        out.append(Tv::state() == Tv::State::Ready ? "ready" : "loading the picture");
        break;
    case Verdict::NoScreen:
        out.append("stand near a TV that is on");
        break;
    case Verdict::NoChannel:
        out.append("TV found, no channel yet");
        break;
    case Verdict::NotEligible:
        out.append("TV found, channel not ready; try L2");
        break;
    case Verdict::UnknownClip:
        out.append("TV found, unknown clip; try L2");
        break;
    case Verdict::WrongTables:
    case Verdict::OtherTakeover:
        out.append("not as expected; see below");
        break;
    case Verdict::NotScanned:
        out.append("looking for a TV");
        break;
    }
}

void writePictureName(TextWriter &out) {
    if (Tv::state() != Tv::State::Ready) {
        out.append(Tv::state() == Tv::State::Loading ? "loading" : "-");
        return;
    }
    out.append(Tv::pictureName());
    if (Tv::pictureCount() > 0) {
        out.append(" (", Tv::pictureIndex() + 1, "/", Tv::pictureCount(), ")");
    }
}

void writeRoute(TextWriter &out) {
    switch (route) {
    case Route::ClipTexture:
        out.append("clip texture");
        break;
    case Route::OwnTexture:
        out.append("own texture");
        break;
    case Route::WaitingImage:
        out.append("waiting image");
        break;
    case Route::Failed:
        out.append("failed");
        break;
    case Route::None:
        out.append("-");
        break;
    }
}

void writeTables(TextWriter &out) {
    if (diag.verdict == Verdict::NotScanned) {
        out.append("-");
        return;
    }
    out.append("clip=", diag.clipCount, " scr=", diag.screenCount, " chn=", diag.channelCount, " free#=");
    if (diag.freeRecord < 0) {
        out.append("none");
    } else {
        out.append(diag.freeRecord);
    }
    out.append(" tvs=", diag.screensFound);
}

void writeFake(TextWriter &out) {
    if (diag.verdict == Verdict::NotScanned) {
        out.append("-");
        return;
    }
    if (!diag.fakePresent) {
        out.append("fake=none free#=");
        if (diag.freeRecord < 0) {
            out.append("none");
        } else {
            out.append(diag.freeRecord);
        }
    } else if (diag.fakeOurs) {
        out.append("fake=ours ready=", diag.recordReady ? "Y" : "N", " taken=", takenCount);
    } else {
        out.append("fake=foreign");
    }
}

void writeScreen(TextWriter &out) {
    if (diag.hash == 0) {
        out.append("-");
        return;
    }
    out.append("hash=", Hex{diag.hash}, " key=", Hex{static_cast<uint32_t>(diag.key)}, " st=", diag.state);
}

void writeChannel(TextWriter &out) {
    if (diag.hash == 0 || diag.verdict == Verdict::NoChannel) {
        out.append("-");
        return;
    }
    if (diag.clip == ourClip) {
        out.append("clip=fake");
    } else {
        out.append("clip=", Hex{diag.clip});
    }
    out.append(" fl=", diag.flags, diag.known ? " known=Y" : " known=N", diag.eligible ? " take=Y" : " take=N");
}

void writeTexture(TextWriter &out) {
    if (diag.texture == 0) {
        out.append("-");
        return;
    }
    out.append(diag.textureVtable ? "vt=OK " : "vt=BAD ", diag.width, "x", diag.height, " f", diag.format,
               " d", diag.depth, " tile=", diag.tiling, " mips=", diag.byte66);
}

void writePointers(TextWriter &out) {
    if (diag.texture == 0) {
        out.append("-");
        return;
    }
    out.append("size=", diag.size, " pitch=", diag.pitch, diag.viewVtable ? " view=OK f" : " view=BAD f",
               diag.viewFormat);
}

/*
 * The picture of our own, as last seen: its state (I idle, W wanted, X extracting, R ready,
 * F failed), where making it stopped as st=, and what the picture inside the image said. Kept
 * after a failure, so a screenshot says which check refused it. The wrapper vtable (wv) is
 * shown but never required.
 */
void writeOwn(TextWriter &out) {
    const Tv::OwnState state = Tv::ownState();
    const Tv::OwnDiag seen = Tv::ownDiag();
    out.append("own=", state == Tv::OwnState::Idle      ? "I"
                       : state == Tv::OwnState::Wanted  ? "W"
                       : state == Tv::OwnState::Extracting ? "X"
                       : state == Tv::OwnState::Ready   ? "R"
                                                        : "F",
               " st=", shownStage(), " att=", seen.attempts);
    if (seen.textureOk || state == Tv::OwnState::Ready) {
        out.append(" ", seen.width, "x", seen.height, " f", seen.format, " d", seen.depth, " tile=", seen.tiling,
                   " m", seen.mips, " sz=", seen.size);
    }
    if (seen.stage == Tv::OwnStage::DescTuple || seen.stage == Tv::OwnStage::DescNull ||
        seen.stage == Tv::OwnStage::FactoryNull) {
        out.append(" desc=", seen.descWidth, "x", seen.descHeight, " dp=", seen.descPitch, " ds=", seen.descSize);
    }
    if (const Tv::OwnTexture own = Tv::ownTexture(); state == Tv::OwnState::Ready && plausible(own.wrapper) &&
                                                     memory::isReadable(own.wrapper, 8)) {
        out.append(memory::read<uintptr_t>(own.wrapper) == menu::addresses::tvImageVtable.get() ? " wv=OK" : " wv=BAD");
    }
    if (state == Tv::OwnState::Wanted || state == Tv::OwnState::Extracting) {
        out.append(" wait=", waitFrames);
    }
}

/* --- Channels and movies ----------------------------------------------------------------------
 *
 * The loader lists playlists from the tv folder and movies from tv/movies. A movie's frames
 * arrive in the shared block and are presented on the television as they come; its sound takes
 * the place of a radio station, like My Music's songs, so the hidden station is tuned to while
 * it plays. One ring, one owner: playing a movie stops the music, playing a song stops the
 * movie. A channel streams over HTTPS the same way, buffering a few segments ahead; one that
 * cannot be played answers Unsupported or Error in the Status rows, with e= saying why.
 */

constexpr StationId streamStation = 0x3844b720; /* the hidden station My Music uses */
bool streamPaused;
bool streamRepeat;
bool stationHeld;
StationId stationBefore;
int32_t stationRetryFrames; /* frames since the hidden station was last asked for again */
bool listAsked;
bool movieAudioHooked; /* the television's own sound is being replaced; the station must not */
int32_t movieRingCount; /* sound rings the taken channels' movie entries gave, for the rows */

/*
 * The sound rings of the movies a clip is showing, as Leonida finds them: the game's movie
 * entries are 2376 bytes apart, the id of one is read at +3600 from where the search stands
 * and the entry it returns is 2376 on from there, with its flags at +1280 (bit 1: it has
 * sound) and its ring at +976. The rings are never read through; they only say which movie
 * sounds in the pool are this channel's. Every entry for the clip is taken, not just the
 * first: several televisions showing the same clip can each have an entry and a ring of
 * their own, and hooking only the first left the rest playing the original channel under
 * the movie (src=2/1). Rings already in the list are not added again. Says how many rings
 * the list holds now.
 */
constexpr int32_t mostMovieRings = 16;
int32_t ringsForClip(uint32_t clip, uintptr_t (&rings)[mostMovieRings], int32_t ringCount) {
    if (clip == 0 || clip == ourClip) {
        return ringCount;
    }
    const uint64_t raw = memory::read<uint64_t>(menu::addresses::tvMovieCount.get());
    const int32_t count = static_cast<int32_t>(raw & ~static_cast<uint64_t>(static_cast<int32_t>(raw) >> 31));
    const int32_t most = count < 64 ? count : 64;
    uintptr_t at = menu::addresses::tvMovieRecords.get();
    for (int32_t place = 0; place < most && ringCount < mostMovieRings; place++) {
        if (!memory::isReadable(at + 3600, sizeof(uint32_t))) {
            break;
        }
        const uint32_t id = memory::read<uint32_t>(at + 3600);
        at += 2376;
        if (id != clip || !memory::isReadable(at + 976, 8) ||
            !memory::isReadable(at + 1280, sizeof(uint32_t)) ||
            (memory::read<uint32_t>(at + 1280) & 2U) == 0) {
            continue;
        }
        const uintptr_t ring = memory::readPointer(at + 976);
        bool seen = !plausible(ring);
        for (int32_t held = 0; held < ringCount; held++) {
            seen = seen || rings[held] == ring;
        }
        if (!seen) {
            rings[ringCount++] = ring;
        }
    }
    return ringCount;
}

void releaseStation() {
    if (!stationHeld) {
        return;
    }
    stationHeld = false;
    if (myMusicIsOn()) {
        return; /* My Music owns the hidden station now; do not tune it away under the song */
    }
    Music::replaceStation(0);
    setOnTheWheel(streamStation, false);
    if (stationNow() == streamStation) {
        using Power = RadioRequest::Power;
        askRadio(stationBefore != 0 ? RadioRequest{.station = stationBefore}
                                    : RadioRequest{.power = Power::Off, .sound = Power::Off});
    }
}

void stopStream() {
    Tv::stopPlay(); /* gives the television's own sound back too */
    movieAudioHooked = false;
    movieRingCount = 0;
    streamPaused = false;
    releaseStation();
}

} // namespace

void tvHandOverStation() {
    stationHeld = false; /* the station, its wheel place and its replacement stay as they are */
}

namespace {

/* The television on, ready to show a movie's frames, as the switch does it. */
void ensureCustomOn() {
    if (tvCustom) {
        return;
    }
    tvCustom = true;
    badFrames = 0;
    ownBad = false;
    viewFailed = false;
    ownStage = Tv::OwnStage::None;
    viewTries = 0;
    waitFrames = 0;
    Tv::retryOwn();
    if (Tv::state() != Tv::State::Ready) {
        Tv::ask();
    }
}

void playEntry(int32_t entry) {
    myMusicGiveUpForTv(); /* one ring: radio stations must not steal TV sound blocks */
    ensureCustomOn();
    streamPaused = false;
    /* The television's own sound is replaced first (see tvFrame); the hidden station is
     * only the fallback when that cannot be hooked, asked for after about a second. */
    stationBefore = stationNow() != streamStation ? stationNow() : stationBefore;
    stationRetryFrames = 120;
    Tv::playEntry(entry);
}

const char *playStateName(Tv::PlayState state) {
    switch (state) {
    case Tv::PlayState::Opening:
        return "Opening";
    case Tv::PlayState::Playing:
        return "Playing";
    case Tv::PlayState::Paused:
        return "Paused";
    case Tv::PlayState::Ended:
        return "Ended";
    case Tv::PlayState::Unsupported:
        return "Unsupported";
    case Tv::PlayState::Error:
        return "Error";
    case Tv::PlayState::Buffering:
        return "Buffering";
    case Tv::PlayState::Idle:
        return "Stopped";
    }
    return "Stopped";
}

void writeMinutesSeconds(TextWriter &out, int32_t ms);

void writeStream(TextWriter &out) {
    const Tv::PlayInfo info = Tv::playInfo();
    out.append(playStateName(info.state));
    if (info.title[0] != '\0') {
        out.append(" ", info.title);
    }
    if (info.error != 0) {
        out.append(" e=", info.error);
    } else if (info.live) {
        if (info.width > 0) {
            out.append(" ", info.width, "x", info.height);
        }
    } else if (info.durationMs > 0) {
        out.append(" ");
        writeMinutesSeconds(out, info.positionMs);
        out.append("/");
        writeMinutesSeconds(out, info.durationMs);
        if (info.width > 0) {
            out.append(" ", info.width, "x", info.height);
        }
    }
}

/* A count that grows all stream long, exact while it is small and in thousands after, so a
 * diag row stays inside the menu: a=123k, fill=123k. */
void writeShortCount(TextWriter &out, uint32_t count) {
    if (count < 10000) {
        out.append(count);
    } else {
        out.append(count / 1000, "k");
    }
}

/* The low four hex digits of a slot, enough to tell which address it held. */
void writeSlotTail(TextWriter &out, uint32_t slot) {
    for (int32_t shift = 12; shift >= 0; shift -= 4) {
        out.append("0123456789abcdef"[(slot >> shift) & 0xfU]);
    }
}

/* Where playing has got to, in numbers a screenshot can carry, over two rows because one
 * row ran off the menu (and past the 80 characters a row value holds) before stg= was
 * reached: pictures decoded, published and acknowledged, sound samples queued and taken
 * in thousands, the pacing clock in seconds, whether that clock is the wall clock because
 * the game is not taking sound (fb=1), and whether the hidden station is the one tuned to
 * (stn=1). A stall says which of these stopped moving. The fetch is the Net diag row. */
void writeStreamDiag(TextWriter &out) {
    const Tv::PlayInfo info = Tv::playInfo();
    out.append("f=", info.framesDecoded, "/", info.framesPresented, "/", info.framesAcked, " a=");
    writeShortCount(out, info.audioQueued);
    out.append("/");
    writeShortCount(out, info.audioRead);
    out.append(" clk=", info.clockMs / 1000, "s fb=", info.audioFallback ? 1 : 0,
               " stn=", stationNow() == streamStation ? 1 : 0);
}

/* A channel's fetch: segments and kilobytes taken, kilobytes of the fetch in hand after
 * the +, seconds of picture buffered, where the fetch is (ent entropy, rld reload, dmx
 * demux, dec decode), seconds in that stage, the attempt, and the last error. A movie
 * has no fetch, so it says -. */
void writeNetDiag(TextWriter &out) {
    const Tv::PlayInfo info = Tv::playInfo();
    if (!info.live) {
        out.append("-");
        return;
    }
    static constexpr const char *stageNames[] = {"idle", "dns",  "tcp",   "ent",   "tls",  "httpw",
                                                 "httph", "httpb", "redir", "plist", "seg",  "key",
                                                 "rld",   "dmx",  "dec",   "stop"};
    out.append("seg=", info.segmentsFetched, " kb=", info.kilobytesFetched, "+", info.netBytes / 1024, " buf=");
    out.appendFixed(static_cast<float>(info.bufferMs) / 1000.0F, 1);
    out.append(" stg=", stageNames[info.netStage < 16 ? info.netStage : 0], " t=", info.netStageSeconds,
               " att=", info.netAttempt, " err=", info.netError, " fet=", info.fetchCount,
               " ret=", info.retiring);
}

/* The television's own sound: whether its table was as expected (OK or BAD, then the
 * stage; a bad table also shows the low digits of its fill and next slots, the addresses
 * it held, which are far too long to show whole), how many sound rings the taken channels'
 * movie entries gave, how many movie sounds the pool has, how many of them are hooked and
 * how many are pointed at another copy like ours, fills and fills with samples to replace
 * in thousands, fills left as the game's, and fills silenced. src with both numbers equal
 * (src=2/2 for two televisions) and fill rising is the movie at the televisions. */
void writeSoundDiag(TextWriter &out) {
    const Tv::AudioDiag seen = Tv::movieAudioDiag();
    out.append(seen.tableOk ? "OK" : "BAD", seen.tableStage);
    if (!seen.tableOk) {
        out.append(" f=");
        writeSlotTail(out, seen.fillSlot);
        out.append(" n=");
        writeSlotTail(out, seen.nextSlot);
    }
    out.append(" ring=", movieRingCount, " src=", seen.sources, "/", seen.hooked, " foreign=", seen.foreign,
               " fill=");
    writeShortCount(out, seen.fillCalls);
    out.append("/");
    writeShortCount(out, seen.fillSamples);
    out.append(" guard=", seen.guardFails, " under=", seen.underruns);
}

void writeMinutesSeconds(TextWriter &out, int32_t ms) {
    const int32_t seconds = ms / 1000;
    out.append(seconds / 60, seconds % 60 < 10 ? ":0" : ":", seconds % 60);
}



/* The list pages, rebuilt each time they are opened, as My Music's song page is. */
constexpr int32_t mostGroupsShown = 64;
struct GroupRow {
    const char *name = "";
    int32_t count = 0;
};
GroupRow groupRows[mostGroupsShown];
int32_t groupCount;
int32_t chosenGroup = -1;
Item groupItems[mostGroupsShown + 1];
int32_t channelEntries[Tv::width]; /* room for every channel the loader lists */
Item channelItems[Tv::width + 1];
int32_t movieEntries[256];
Item movieItems[257];

void writeGroupCount(TextWriter &out, const Item &item) {
    const auto place = static_cast<int32_t>(&item - groupItems) - 1; /* after the Reload row */
    if (place >= 0 && place < groupCount) {
        out.append(groupRows[place].count);
    }
}

void writeEntryState(TextWriter &out, int32_t entry) {
    const Tv::PlayInfo info = Tv::playInfo();
    if (entry >= 0 && entry == info.entry && info.state != Tv::PlayState::Idle) {
        out.append(playStateName(info.state));
    }
}

void openChannels(const Page &page);
/* One page for each group, so opening it says which group it is. */
Page groupPages[mostGroupsShown];

void openGroups(const Page &page);
Page groupsPage = {.title = "M3U channels", .opened = openGroups};

void openGroups(const Page & /*page*/) {
    groupCount = 0;
    for (int32_t entry = 0; entry < Tv::entryCount(); entry++) {
        if (Tv::entryKind(entry) != Tv::EntryKind::Channel) {
            continue;
        }
        const char *group = Tv::entryGroup(entry);
        int32_t place = -1;
        for (int32_t at = 0; at < groupCount; at++) {
            if (sameText(groupRows[at].name, group)) {
                place = at;
            }
        }
        if (place < 0 && groupCount < mostGroupsShown) {
            place = groupCount++;
            groupRows[place] = {.name = group, .count = 0};
        }
        if (place >= 0) {
            groupRows[place].count++;
        }
    }
    groupItems[0] = Action("Reload list", [] { Tv::reloadList(); })
                        .about("Reads the playlists and movies folder again; go back and open this again");
    for (int32_t at = 0; at < groupCount; at++) {
        groupPages[at].title = Name{groupRows[at].name};
        groupPages[at].opened = openChannels;
        groupItems[at + 1] = Submenu(Name{groupRows[at].name}, groupPages[at]).shows(writeGroupCount);
    }
    groupsPage.items = List<const Item>(groupItems, groupCount + 1);
}

void playChannelRow(const Item &item) {
    const auto place = static_cast<int32_t>(&item - channelItems) - 1;
    if (place >= 0 && place < Tv::width && channelEntries[place] >= 0) {
        playEntry(channelEntries[place]);
    }
}

void openChannels(const Page &page) {
    if (&page >= groupPages && &page < groupPages + mostGroupsShown) {
        chosenGroup = static_cast<int32_t>(&page - groupPages);
    }
    channelItems[0] = Action("Reload list", [] { Tv::reloadList(); })
                          .about("Reads the playlists and movies folder again; go back and open this again");
    int32_t count = 0;
    const char *group = chosenGroup >= 0 && chosenGroup < groupCount ? groupRows[chosenGroup].name : nullptr;
    for (int32_t entry = 0; entry < Tv::entryCount() && count < Tv::width; entry++) {
        if (Tv::entryKind(entry) != Tv::EntryKind::Channel ||
            (group != nullptr && !sameText(Tv::entryGroup(entry), group))) {
            continue;
        }
        channelEntries[count] = entry;
        channelItems[count + 1] = Action(Name{Tv::entryName(entry)}, playChannelRow)
                                      .shows([](TextWriter &out, const Item &item) {
                                          const auto place = static_cast<int32_t>(&item - channelItems) - 1;
                                          writeEntryState(out, place >= 0 ? channelEntries[place] : -1);
                                      });
        count++;
    }
    if (count == 0) {
        channelItems[1] = Info("No channels", [](TextWriter &out) { out.append("put a playlist in the tv folder"); });
        count = 1;
    }
    groupPages[chosenGroup >= 0 && chosenGroup < mostGroupsShown ? chosenGroup : 0].items =
        List<const Item>(channelItems, count + 1);
}

/* Album folders under tv/movies arrive as the group of a movie entry, like a channel's
 * group: the top page lists the folders and the loose files, a folder page its files. */
constexpr int32_t mostMovieFolders = 64;
GroupRow movieFolderRows[mostMovieFolders];
int32_t movieFolderCount;
int32_t chosenMovieFolder = -1;
int32_t movieFolderEntries[256];
Item movieFolderPageItems[257];
Page movieFolderPages[mostMovieFolders];

void playMovieRow(const Item &item) {
    const auto place = static_cast<int32_t>(&item - movieItems) - 1;
    if (place >= 0 && place < 256 && movieEntries[place] >= 0) {
        playEntry(movieEntries[place]);
    }
}

void playMovieFolderRow(const Item &item) {
    const auto place = static_cast<int32_t>(&item - movieFolderPageItems) - 1;
    if (place >= 0 && place < 256 && movieFolderEntries[place] >= 0) {
        playEntry(movieFolderEntries[place]);
    }
}

void openMovieFolder(const Page &page) {
    if (&page >= movieFolderPages && &page < movieFolderPages + mostMovieFolders) {
        chosenMovieFolder = static_cast<int32_t>(&page - movieFolderPages);
    }
    movieFolderPageItems[0] = Action("Reload list", [] { Tv::reloadList(); })
                                  .about("Reads the playlists and movies folder again; go back and open this again");
    const char *folder =
        chosenMovieFolder >= 0 && chosenMovieFolder < movieFolderCount ? movieFolderRows[chosenMovieFolder].name : "";
    int32_t count = 0;
    for (int32_t entry = 0; entry < Tv::entryCount() && count < 256; entry++) {
        if (Tv::entryKind(entry) != Tv::EntryKind::Movie || !sameText(Tv::entryGroup(entry), folder)) {
            continue;
        }
        movieFolderEntries[count] = entry;
        movieFolderPageItems[count + 1] =
            Action(Name{Tv::entryName(entry)}, playMovieFolderRow)
                .shows([](TextWriter &out, const Item &item) {
                    const auto place = static_cast<int32_t>(&item - movieFolderPageItems) - 1;
                    writeEntryState(out, place >= 0 ? movieFolderEntries[place] : -1);
                });
        count++;
    }
    if (count == 0) {
        movieFolderPageItems[1] = Info("No movies", [](TextWriter &out) { out.append("in this folder"); });
        count = 1;
    }
    movieFolderPages[chosenMovieFolder >= 0 && chosenMovieFolder < mostMovieFolders ? chosenMovieFolder : 0].items =
        List<const Item>(movieFolderPageItems, count + 1);
}

void openMovies(const Page & /*page*/);
Page moviesPage = {.title = "Custom videos", .opened = openMovies};

void openMovies(const Page & /*page*/) {
    Tv::reloadList(); /* files copied since the last look appear on the next open */
    movieFolderCount = 0;
    for (int32_t entry = 0; entry < Tv::entryCount(); entry++) {
        if (Tv::entryKind(entry) != Tv::EntryKind::Movie || Tv::entryGroup(entry)[0] == '\0') {
            continue;
        }
        const char *folder = Tv::entryGroup(entry);
        int32_t place = -1;
        for (int32_t at = 0; at < movieFolderCount; at++) {
            if (sameText(movieFolderRows[at].name, folder)) {
                place = at;
            }
        }
        if (place < 0 && movieFolderCount < mostMovieFolders) {
            place = movieFolderCount++;
            movieFolderRows[place] = {.name = folder, .count = 0};
        }
        if (place >= 0) {
            movieFolderRows[place].count++;
        }
    }
    movieItems[0] = Action("Reload list", [] { Tv::reloadList(); })
                        .about("Reads the playlists and movies folder again; go back and open this again");
    int32_t count = 0;
    for (int32_t at = 0; at < movieFolderCount && count < 256; at++) {
        movieFolderPages[at].title = Name{movieFolderRows[at].name};
        movieFolderPages[at].opened = openMovieFolder;
        movieEntries[count] = -1;
        movieItems[count + 1] = Submenu(Name{movieFolderRows[at].name}, movieFolderPages[at])
                                    .shows([](TextWriter &out, const Item &item) {
                                        const auto place = static_cast<int32_t>(&item - movieItems) - 1;
                                        if (place >= 0 && place < movieFolderCount) {
                                            out.append(movieFolderRows[place].count);
                                        }
                                    })
                                    .about("An album folder in tv/movies");
        count++;
    }
    for (int32_t entry = 0; entry < Tv::entryCount() && count < 256; entry++) {
        if (Tv::entryKind(entry) != Tv::EntryKind::Movie || Tv::entryGroup(entry)[0] != '\0') {
            continue;
        }
        movieEntries[count] = entry;
        movieItems[count + 1] = Action(Name{Tv::entryName(entry)}, playMovieRow)
                                    .shows([](TextWriter &out, const Item &item) {
                                        const auto place = static_cast<int32_t>(&item - movieItems) - 1;
                                        writeEntryState(out, place >= 0 ? movieEntries[place] : -1);
                                    });
        count++;
    }
    if (count == 0) {
        movieItems[1] =
            Info("No movies", [](TextWriter &out) { out.append("put MP4/MKV/M4A/WAV/FLAC files in tv/movies"); });
        count = 1;
    }
    moviesPage.items = List<const Item>(movieItems, count + 1);
}

void stopTv() {
    stopStream();
    tvCustom = false;
    writing = false;
    badFrames = 0;
    showHelp("TV: stopped. The game draws its own picture again.");
}

constexpr Item items[] = {
    Toggle("Custom TV", tvCustom)
        .icon(icons::screen)
        .onChange([] {
                     badFrames = 0;
                     if (tvCustom) {
                         /* A fresh try: a failure last time does not brick this one. */
                         ownBad = false;
                         viewFailed = false;
                         ownStage = Tv::OwnStage::None;
                         viewTries = 0;
                         waitFrames = 0;
                         Tv::retryOwn();
                         if (Tv::state() != Tv::State::Ready) {
                             Tv::ask(); /* a picture already answered stays usable at once */
                         }
                     } else {
                         writing = false;
                         stopStream();
                     }
                 })
        .needs(tvNeeds)
        .about("A picture from the tv folder on a TV that is on; stand near it first"),
    Action("Next picture", [] { Tv::next(); })
        .needs(tvNeeds)
        .about("The next PNG in the tv folder, after the last again the first"),
    Action("Stop / restore", stopTv)
        .needs(tvNeeds)
        .about("Gives the TVs their own clips back; the game draws its own picture again"),
    Section("Status"),
    Info("Status", writeStatus).needs(tvNeeds).about("What Custom TV is doing now"),
    Info("Stream", writeStream).about("The movie or channel chosen, and how playing is going"),
    Info("Stream diag", writeStreamDiag)
        .about("Pictures decoded/published/acknowledged, sound in thousands, clock seconds, fb and stn"),
    Info("Net diag", writeNetDiag)
        .about("Channel fetch: segments, kilobytes fetched + in hand, buffer seconds, stage, try, error"),
    Info("Sound diag", writeSoundDiag)
        .about("Television sound replaced: table OK/BAD and stage, ring, sources/hooked, fills, guard, under"),
    Info("Picture", writePictureName).about("The PNG being shown, or the test pattern"),
    Info("Route", writeRoute)
        .needs(tvNeeds)
        .about("clip texture writes into the clip's own picture; own texture registers a clip of our own"),
    Info("Tables", writeTables).needs(tvNeeds).about("clip must be 10; scr and chn are the game's TV tables"),
    Info("Fake clip", writeFake).needs(tvNeeds).about("The clip of our own in the game's table, and TVs taken"),
    Info("Own", writeOwn)
        .needs(tvNeeds)
        .about("The picture of our own: state, where making it stopped as st=, and what it said"),
    Info("Screen", writeScreen).needs(tvNeeds).about("The television screen that was found"),
    Info("Channel", writeChannel).needs(tvNeeds).about("The clip it is showing, and whether it can be taken"),
    Info("Texture", writeTexture)
        .needs(tvNeeds)
        .about("The clip's picture; only 640 by 360 format 28 linear is written directly, the rest uses our own"),
    Info("Pointers", writePointers).needs(tvNeeds).about("How big the clip's picture is, its row pitch, and its view"),
    Info("Writes", [](TextWriter &out) { out.append(writes); }).needs(tvNeeds).about("Pictures written so far"),
    Section("Stream"),
    Submenu("M3U channels", groupsPage)
        .icon(icons::screen)
        .about("Channels from playlists in the tv folder, by group, streamed over HTTPS"),
    Submenu("Custom videos", moviesPage)
        .icon(icons::screen)
        .about("MP4/MKV movies and WAV/FLAC/MP3 sound from tv/movies, on the television"),
    Action("Reload list", [] { Tv::reloadList(); })
        .about("Reads the playlists in the tv folder and the movies in tv/movies again"),
    Toggle("Pause stream", streamPaused)
        .onChange([] { Tv::pausePlay(streamPaused); })
        .about("Pauses the movie or channel and its sound where they are"),
    Action("Seek back 10s", [] { Tv::seekBy(-10); }).about("Ten seconds back in the movie; a live channel has nowhere to seek"),
    Action("Seek forward 10s", [] { Tv::seekBy(10); }).about("Ten seconds forward in the movie; a live channel has nowhere to seek"),
    Toggle("Repeat movie", streamRepeat)
        .onChange([] { Tv::setRepeat(streamRepeat); })
        .about("Starts the movie again when it ends"),
    Action("Stop stream", stopStream).about("Stops the movie or channel and gives the radio station back"),
    Info("Folder", [](TextWriter &out) { out.append(files::tv); })
        .about("PNG pictures and playlists here; movies and sound in tv/movies"),
};

} // namespace

const Page tvPage = {.title = "TV Menu", .items = items};

void tvInit() {
    stopped = false;
    writing = false;
    taking = false;
    badFrames = 0;
    writes = 0;
    route = Route::None;
    diag = {};
    takenCount = 0;
    ourView = 0;
    viewFailed = false;
    ownBad = false;
    ownStage = Tv::OwnStage::None;
    viewStage = Tv::OwnStage::None;
    viewTries = 0;
    viewAttempts = 0;
    waitFrames = 0;
    waitAttempts = 0;
    waitState = Tv::OwnState::Idle;
    recordRegistered = false;
    writtenSerial = 0;
    presentedFrame = 0;
    ownWritten = false;
    framesSinceWrite = 0;
    streamPaused = false;
    stationHeld = false;
    movieAudioHooked = false;
    movieRingCount = 0;
    listAsked = false;
    Tv::reloadList();
    listAsked = true;
    if (tvCustom) {
        Tv::ask();
    }
}

void tvFrame() {
    if (stopped || !areKnown(tvNeeds)) {
        return;
    }
    if (!tvCustom && !isMenuOpen() && takenCount == 0 && !recordRegistered) {
        writing = false;
        taking = false;
        return;
    }
    if (tvCustom && Tv::state() == Tv::State::Idle) {
        Tv::ask();
    }
    if (!listAsked) {
        Tv::reloadList();
        listAsked = true;
    }
    /* The switches follow the player, so ending or pausing elsewhere does not leave them wrong. */
    const Tv::PlayInfo play = Tv::playInfo();
    if (play.state == Tv::PlayState::Paused || play.state == Tv::PlayState::Playing) {
        streamPaused = play.state == Tv::PlayState::Paused;
    } else if (play.state == Tv::PlayState::Ended || play.state == Tv::PlayState::Idle) {
        streamPaused = false;
        if (stationHeld && play.state == Tv::PlayState::Ended) {
            releaseStation();
        }
    }
    const bool streaming = Tv::isPlaying();
    const bool ready = Tv::state() == Tv::State::Ready || Tv::frameSerial() != 0;
    /* The movie's sound is only taken while the hidden station is being heard. On foot the
     * first ask may go nowhere (My Music has the same wait), so ask again every few seconds,
     * quietly, while a movie plays and the station is not the one tuned to. */
    if (streaming && !movieAudioHooked &&
        (play.state == Tv::PlayState::Playing || play.state == Tv::PlayState::Buffering) &&
        (stationNow() != streamStation || !stationHeld)) {
        if (++stationRetryFrames >= 180) {
            stationRetryFrames = 0;
            setOnTheWheel(streamStation, true);
            static_cast<void>(askRadio({.station = streamStation}));
            if (const uint16_t number = soundNumberOf(streamStation); number != 0) {
                Music::replaceStation(number);
                stationHeld = true;
            }
        }
    } else {
        stationRetryFrames = 0;
    }

    Scan found;
    {
        const GameLock lock(menu::addresses::tvLock.get());
        found = scan();
    }
    diag = found.diag;
    writing = false;
    taking = false;

    /* Which way onto the screen. Once televisions are taken, or our clip is registered, it stays
     * the clip of our own until they are given back; the clip's own picture is only written when
     * nothing is taken and it is the small linear one. */
    const bool ownWanted = tvCustom && found.diag.verdict == Verdict::Valid &&
                           (takenCount > 0 || recordRegistered || found.diag.fakeOurs || !found.diag.smallValid);
    if (ownWanted) {
        Tv::wantOwn();
        if (Tv::ownState() == Tv::OwnState::Ready && !ownBad) {
            if (const Tv::OwnStage stage = ownCheck(Tv::ownTexture()); stage != Tv::OwnStage::None) {
                ownBad = true;
                ownStage = stage;
                log("[ol] tv: the picture of our own was not as expected here; not used");
            }
        }
        if (Tv::ownState() == Tv::OwnState::Ready && !ownBad && ourView == 0 && !viewFailed) {
            makeView(Tv::ownTexture());
        }
    }
    const bool ownFailed = Tv::ownState() == Tv::OwnState::Failed || viewFailed || ownBad;
    const bool ownReady = Tv::ownState() == Tv::OwnState::Ready && !ownBad && ourView != 0;

    /* Waiting for the picture of our own is bounded: asked for but never arriving, or an image
     * whose picture never becomes readable, turns the switch off with st=16 instead of waiting
     * for ever. Nothing is latched; turning it on again asks again. Progress — the image
     * arriving, or a fresh factory attempt — starts the count again. */
    const Tv::OwnState ownNow = Tv::ownState();
    const bool waiting = ownWanted && !ownReady && !ownFailed &&
                         (ownNow == Tv::OwnState::Wanted || ownNow == Tv::OwnState::Extracting);
    if (waiting) {
        if (ownNow != waitState || Tv::ownDiag().attempts != waitAttempts) {
            waitFrames = 0;
            waitState = ownNow;
            waitAttempts = Tv::ownDiag().attempts;
        }
        if (++waitFrames > waitFramesBeforeRefusal) {
            const GameLock lock(menu::addresses::tvLock.get());
            Scan again = scan();
            diag = again.diag;
            restoreSeen(again, true);
            refuseWait();
            return;
        }
    } else {
        waitFrames = 0;
        waitState = ownNow;
        waitAttempts = Tv::ownDiag().attempts;
    }

    if (ownWanted && ownFailed) {
        /* Nothing was pointed at our clip yet, or what was is given back below before refusing. */
        const GameLock lock(menu::addresses::tvLock.get());
        Scan again = scan();
        diag = again.diag;
        restoreSeen(again, true);
        refuseOwn();
        return;
    }

    route = Route::None;
    if (tvCustom && found.diag.verdict == Verdict::Valid) {
        route = !ownWanted ? Route::ClipTexture : ownReady ? Route::OwnTexture : Route::WaitingImage;
    }

    bool hard = false;
    {
        const GameLock lock(menu::addresses::tvLock.get());
        Scan again = scan(); /* the tables may have moved while the view was made */
        diag = again.diag;
        if (!tvCustom || again.diag.verdict == Verdict::OtherTakeover) {
            restoreSeen(again, !tvCustom);
            hard = tvCustom && again.diag.isHard();
        } else if (again.diag.isHard()) {
            hard = true; /* the tables cannot be trusted; nothing is written */
        } else if (ready && again.diag.verdict == Verdict::Valid && route == Route::ClipTexture &&
                   again.diag.smallValid) {
            writing = writeClipPicture(again.diag);
            writes += writing ? 1 : 0;
            if (writing && streaming) {
                Tv::ackFrame(Tv::frameSerial());
            }
        } else if (ready && again.diag.verdict == Verdict::Valid && route == Route::OwnTexture && ownReady) {
            const Tv::OwnTexture own = Tv::ownTexture();
            framesSinceWrite++;
            if (streaming) {
                /* A movie frame is presented when it arrives, not on the still picture's
                 * slower refresh; acknowledging it lets the loader use that buffer again. */
                const uint32_t serial = Tv::frameSerial();
                if (serial != 0 && serial != presentedFrame && writeOwnPicture(own)) {
                    writes++;
                    ownWritten = true;
                    presentedFrame = serial;
                    framesSinceWrite = 0;
                    Tv::ackFrame(serial);
                }
            } else if (!ownWritten || writtenSerial != Tv::pictureSerial() ||
                       framesSinceWrite >= framesBetweenRewrites) {
                if (writeOwnPicture(own)) {
                    writes++;
                    ownWritten = true;
                    writtenSerial = Tv::pictureSerial();
                    framesSinceWrite = 0;
                }
            }
            /* The picture is in before any channel is pointed at it. */
            const bool shown = streaming ? presentedFrame != 0 && presentedFrame == Tv::frameSerial()
                                         : ownWritten && writtenSerial == Tv::pictureSerial();
            if (shown && registerRecord(again, own)) {
                takeCandidates(again);
            } else if (takenCount > 0 && again.diag.fakeOurs && !again.diag.recordReady) {
                restoreSeen(again, false); /* the game says not now; given back, taken again when it can be */
            }
            diag = again.diag;
        } else if (takenCount > 0) {
            /* No television that can be taken just now: one that came back on an unknown clip, or
             * whose flag cleared, is given its clip back; the rest stay as they are. */
            for (int32_t at = 0; at < again.candidateCount; at++) {
                const Candidate &candidate = again.candidates[at];
                if (const Taken *held = takenOf(candidate.key); held && candidate.clip == ourClip &&
                    !candidate.eligible) {
                    restoreCandidate(candidate, *held);
                }
            }
            taking = takenCount > 0 && again.diag.fakeOurs;
        }
    }

    /* The television's own sound, replaced while a movie plays on a taken television. When
     * it hooks, the hidden station is given back: one ring, one owner, and the movie is
     * heard at the television with the original channel silenced. When it cannot hook, the
     * station fallback above is what carries the sound, and the Sound diag row says why. */
    uintptr_t rings[mostMovieRings] = {};
    int32_t ringCount = 0;
    if (streaming && tvCustom && (taking || writing)) {
        /* Every television that can be taken, not just the first: each one left unhooked
         * goes on playing its original channel under the movie. */
        for (int32_t at = 0; at < found.candidateCount && ringCount < mostMovieRings; at++) {
            if (found.candidates[at].eligible) {
                ringCount = ringsForClip(found.candidates[at].effective, rings, ringCount);
            }
        }
    }
    movieRingCount = ringCount;
    const bool hookedNow = Tv::setMovieAudioRings({rings, ringCount});
    if (hookedNow && !movieAudioHooked) {
        log("[ol] tv: television sound hooked; the movie replaces the channel");
        releaseStation();
    } else if (!hookedNow && movieAudioHooked) {
        log("[ol] tv: television sound unhooked; the station fallback carries it");
        stationRetryFrames = 150;
    }
    movieAudioHooked = hookedNow;
    if (hookedNow) {
        stationRetryFrames = 150; /* if it drops, the fallback is asked for again soon */
    }

    if (hard) {
        if (++badFrames >= badFramesBeforeRefusal) {
            refuseVerdict(diag.verdict);
        }
    } else {
        badFrames = 0;
    }
}

void tvStop() {
    /* Give every television that can be seen its own clip back, and empty the place in the table
     * even if some are out of sight: after this the menu is leaving, and a clip id pointing at a
     * place nobody refreshes would be worse. The picture and view are left, unfreed. */
    stopped = true;
    writing = false;
    taking = false;
    stopStream();
    if (!areKnown(tvNeeds)) {
        return;
    }
    const GameLock lock(menu::addresses::tvLock.get());
    Scan found = scan();
    diag = found.diag;
    if (found.diag.verdict != Verdict::WrongTables) {
        restoreSeen(found, true);
        if (found.diag.fakeOurs) {
            const uintptr_t record =
                menu::addresses::tvClipRecords.get() + (static_cast<uintptr_t>(found.diag.fakeRecord) * recordSize);
            memory::write<uint32_t>(record, 0);
            memory::write<uintptr_t>(record + 72, 0);
            memory::write<uintptr_t>(record + 88, 0);
            recordRegistered = false;
        }
    }
    takenCount = 0;
}

void tvRender() {
    Tv::renderOwn();
}

void tvHudGone() {
    Tv::forgetOwnHud();
}

void tvLeaveHud() {
    Tv::leaveOwnHud();
}
