#include "check.hpp"
#include "game.hpp"

#include "core/host.hpp"
#include "core/music.hpp"
#include "gamemods/tv.hpp"
#include "misc/my_music.hpp"
#include "ol/ol.hpp"

#include <cstring>
#include <string>

using namespace ol;

namespace {

/* The game's television tables, as the menu finds them: one screen, one channel, one clip. */
constexpr uint32_t clipId = 0x11223344;
constexpr uint32_t otherClipId = 0x55667788;
constexpr uint32_t fakeClipId = 0x4c454f54;
constexpr uint64_t screenKey = 0x0000a41f12345678;
constexpr uint64_t secondScreenKey = 0x0000a41f12345679;
constexpr uint32_t pitch = 2600; /* wider than the picture, as the game's may be */
constexpr uint32_t ownPitch = 2600;

alignas(16) uint8_t screens[8464];
alignas(16) uint8_t channels[272];
alignas(16) uint8_t builtinClips[32 * 144];
alignas(16) uint8_t dynamicClips[10 * 144];
alignas(16) uint8_t texture[128];
alignas(16) uint8_t view[64];
alignas(16) uint8_t tvPixels[pitch * 360];
alignas(16) uint8_t bigPixels[8847360]; /* the game's own 1920 by 1088 clip picture */

/* The picture of our own, as the game's image factory and view factory make them. */
alignas(16) uint8_t ownImage[128];
alignas(16) uint8_t ownWrapper[128];
alignas(16) uint8_t ownDescriptor[64];
alignas(16) uint8_t ownTexture[128];
alignas(16) uint8_t ownView[64];
alignas(16) uint8_t ownPixels[ownPitch * 360];
uintptr_t ownHolder;

/* The channel's movie sound: its table, the pool it lives in, and where its samples land. */
alignas(16) uint8_t movieTable[0x100];
alignas(16) uint8_t movieRecords[8192];
alignas(16) uint8_t audioPool[576]; /* room for two movie sounds */
alignas(16) uint8_t soundMixer[64];
alignas(16) float soundBuffers[2][256];
alignas(16) uint8_t soundClockPlace[0x1600];
uint64_t movieCount;
uintptr_t audioPoolAt;
uintptr_t soundMixerAt;
uintptr_t soundClockAt;
uint32_t audioBitmap;
uint8_t audioTypes[2];
uint32_t audioCount;
uint32_t audioStride;
uint64_t movieRingObject;
uint64_t secondMovieRingObject;
int32_t movieFillCalls;

int64_t fakeMovieFill(void * /*source*/) {
    movieFillCalls++;
    for (auto &channel : soundBuffers) {
        for (float &sample : channel) {
            sample = 0.25F; /* the original channel, to be overwritten */
        }
    }
    return 1;
}

void fakeMovieNext() {}

uint32_t clipCount;
uint32_t screenCount;
uint32_t channelCount;
uintptr_t screensAt;
uintptr_t channelsAt;
uint64_t lockObject;
uint64_t textureVtable;
uint64_t viewVtable;
uint64_t imageVtable;
int32_t lockEnters;
int32_t lockLeaves;
int32_t imageCreates;
int32_t imageMode; /* 0 good, 1 the factory gives nothing */
int32_t imageReleases;
int32_t viewCreates;
int32_t viewMode; /* 0 good, 1 bad vtable, 2 view of another picture, 3 nothing */
uint32_t lastViewFormat;

void fakeEnter(uintptr_t /*lock*/) {
    lockEnters++;
}

void fakeLeave(uintptr_t /*lock*/) {
    lockLeaves++;
}

struct FakeSize {
    uint32_t width;
    uint32_t height;
};

void *fakeCreateImage(uint64_t /*a*/, uint64_t /*b*/, FakeSize *size, uint64_t /*c*/, uint64_t /*d*/,
                      uint64_t /*e*/) {
    imageCreates++;
    if (imageMode == 1 || size->width != 640 || size->height != 360) {
        return nullptr;
    }
    return ownImage;
}

void fakeReleaseImage(void * /*image*/) {
    imageReleases++;
}

/* The image's vtable, for the release the menu calls when a descriptor is not as expected. */
void *imageFunctions[8] = {nullptr, nullptr, nullptr, reinterpret_cast<void *>(fakeReleaseImage)};

struct FakeViewDesc {
    uint64_t zero;
    uint32_t mask;
    uint32_t format;
};

uintptr_t fakeViewCreate(uintptr_t shownTexture, const FakeViewDesc *desc, uint64_t /*zero*/) {
    viewCreates++;
    lastViewFormat = desc->format;
    if (desc->zero != 0 || desc->mask != 0xfff || (desc->format != 28 && desc->format != 29) || viewMode == 3) {
        return 0;
    }
    if (viewMode == 1) {
        return reinterpret_cast<uintptr_t>(ownView) + 8; /* begins with the picture, not a view vtable */
    }
    const uintptr_t shown = viewMode == 2 ? reinterpret_cast<uintptr_t>(texture) : shownTexture;
    std::memcpy(ownView + 8, &shown, sizeof shown);
    return reinterpret_cast<uintptr_t>(ownView);
}

template <typename T> void putAt(uint8_t *place, size_t offset, T value) {
    std::memcpy(place + offset, &value, sizeof value);
}

void setup() {
    std::memset(screens, 0, sizeof screens);
    std::memset(channels, 0, sizeof channels);
    std::memset(builtinClips, 0, sizeof builtinClips);
    std::memset(dynamicClips, 0, sizeof dynamicClips);
    std::memset(texture, 0, sizeof texture);
    std::memset(view, 0, sizeof view);
    std::memset(tvPixels, 0xee, sizeof tvPixels);
    std::memset(bigPixels, 0xee, sizeof bigPixels);
    std::memset(ownImage, 0, sizeof ownImage);
    std::memset(ownWrapper, 0, sizeof ownWrapper);
    std::memset(ownDescriptor, 0, sizeof ownDescriptor);
    std::memset(ownTexture, 0, sizeof ownTexture);
    std::memset(ownView, 0, sizeof ownView);
    std::memset(ownPixels, 0xee, sizeof ownPixels);
    std::memset(movieTable, 0, sizeof movieTable);
    std::memset(movieRecords, 0, sizeof movieRecords);
    std::memset(audioPool, 0, sizeof audioPool);
    std::memset(soundMixer, 0, sizeof soundMixer);
    std::memset(soundBuffers, 0, sizeof soundBuffers);
    std::memset(soundClockPlace, 0, sizeof soundClockPlace);
    movieFillCalls = 0;
    /* The table's fill slot and the slot after it, as the core checks them. */
    putAt<uintptr_t>(movieTable, 0x10, reinterpret_cast<uintptr_t>(fakeMovieFill));
    putAt<uintptr_t>(movieTable, 0x18, reinterpret_cast<uintptr_t>(fakeMovieNext));
    /* One movie entry for the clip: id where the search reads it, ring and flags returned. */
    movieCount = 1;
    putAt<uint32_t>(movieRecords, 3600, clipId);
    putAt<uintptr_t>(movieRecords, 2376 + 976, reinterpret_cast<uintptr_t>(&movieRingObject));
    putAt<uint32_t>(movieRecords, 2376 + 1280, 2);
    /* One type 5 sound in the pool, pointing at the table's fill slot, with our ring. */
    audioPoolAt = reinterpret_cast<uintptr_t>(audioPool);
    audioBitmap = 1;
    audioTypes[0] = 5;
    audioTypes[1] = 0;
    audioCount = 1;
    audioStride = 288;
    putAt<uintptr_t>(audioPool, 0, reinterpret_cast<uintptr_t>(movieTable + 0x10));
    putAt<uint16_t>(audioPool, 8, 0);
    putAt<uint16_t>(audioPool, 10, 1);
    putAt<uint16_t>(audioPool, 12, 0xffff);
    putAt<uint16_t>(audioPool, 14, 0xffff);
    putAt<uintptr_t>(audioPool, 72, reinterpret_cast<uintptr_t>(&movieRingObject));
    soundMixerAt = reinterpret_cast<uintptr_t>(soundMixer);
    putAt<uintptr_t>(soundMixer, 0x28, reinterpret_cast<uintptr_t>(soundBuffers));
    soundClockAt = reinterpret_cast<uintptr_t>(soundClockPlace);
    lockEnters = 0;
    lockLeaves = 0;
    imageCreates = 0;
    imageMode = 0;
    imageReleases = 0;
    viewCreates = 0;
    viewMode = 0;
    lastViewFormat = 0;

    /* Screen 0 is on and is a television; the rest are off. */
    for (int32_t place = 0; place < 16; place++) {
        screens[place] = static_cast<uint8_t>(place == 0 ? 0 : -1);
        channels[place] = static_cast<uint8_t>(place == 0 ? 0 : -1);
    }
    putAt<uint64_t>(screens, 16, screenKey);
    putAt<uint32_t>(screens, 32, 0x84b563a8);
    putAt<uintptr_t>(screens, 88, reinterpret_cast<uintptr_t>(texture));
    putAt<uintptr_t>(screens, 104, reinterpret_cast<uintptr_t>(view));

    /* Its channel shows the clip, and may be taken. */
    putAt<uint64_t>(channels, 16, screenKey);
    putAt<uint32_t>(channels, 16 + 8, clipId);
    channels[16 + 13] = 2;

    /* The clip's picture and view. */
    putAt<uint32_t>(builtinClips, 0, clipId);
    putAt<uintptr_t>(builtinClips, 72, reinterpret_cast<uintptr_t>(texture));
    putAt<uintptr_t>(builtinClips, 88, reinterpret_cast<uintptr_t>(view));
    putAt<uintptr_t>(texture, 0, reinterpret_cast<uintptr_t>(&textureVtable));
    putAt<uintptr_t>(texture, 24, reinterpret_cast<uintptr_t>(tvPixels));
    putAt<uint16_t>(texture, 56, 640);
    putAt<uint16_t>(texture, 58, 360);
    putAt<uint16_t>(texture, 60, 1); /* one picture, linear, one mip */
    texture[63] = 28;
    texture[66] = 1;
    putAt<uint32_t>(texture, 84, pitch * 360);
    putAt<uintptr_t>(view, 0, reinterpret_cast<uintptr_t>(&viewVtable));
    view[19] = 28;

    /* A second clip of the game's, for a channel change under us. */
    putAt<uint32_t>(builtinClips, 144, otherClipId);
    putAt<uintptr_t>(builtinClips, 144 + 72, reinterpret_cast<uintptr_t>(texture));
    putAt<uintptr_t>(builtinClips, 144 + 88, reinterpret_cast<uintptr_t>(view));

    /* One free place for a clip of the game's own making. */
    putAt<uint16_t>(dynamicClips, 4, 0xffff);

    /* The picture of our own: image, wrapper, holder, picture, and its descriptor and view. */
    putAt<uintptr_t>(ownImage, 0, reinterpret_cast<uintptr_t>(imageFunctions));
    putAt<uint32_t>(ownImage, 8, 1); /* its count of uses */
    putAt<uintptr_t>(ownImage, 16, reinterpret_cast<uintptr_t>(ownWrapper));
    putAt<uintptr_t>(ownImage, 56, reinterpret_cast<uintptr_t>(ownDescriptor));
    putAt<uintptr_t>(ownWrapper, 0, reinterpret_cast<uintptr_t>(&imageVtable));
    ownHolder = reinterpret_cast<uintptr_t>(ownTexture);
    putAt<uintptr_t>(ownWrapper, 96, reinterpret_cast<uintptr_t>(&ownHolder));
    putAt<uint32_t>(ownDescriptor, 0, 640);
    putAt<uint32_t>(ownDescriptor, 4, 360);
    putAt<uint64_t>(ownDescriptor, 8, ownPitch);
    putAt<uint64_t>(ownDescriptor, 16, sizeof ownPixels);
    putAt<uintptr_t>(ownDescriptor, 24, reinterpret_cast<uintptr_t>(ownPixels));
    putAt<uintptr_t>(ownTexture, 0, reinterpret_cast<uintptr_t>(&textureVtable));
    putAt<uintptr_t>(ownTexture, 24, reinterpret_cast<uintptr_t>(ownPixels));
    putAt<uint16_t>(ownTexture, 56, 640);
    putAt<uint16_t>(ownTexture, 58, 360);
    putAt<uint16_t>(ownTexture, 60, 1);
    ownTexture[63] = 28;
    ownTexture[66] = 1;
    putAt<uint32_t>(ownTexture, 84, static_cast<uint32_t>(sizeof ownPixels));
    putAt<uintptr_t>(ownView, 0, reinterpret_cast<uintptr_t>(&viewVtable));
    putAt<uintptr_t>(ownView, 8, reinterpret_cast<uintptr_t>(ownTexture));
    ownView[19] = 28;

    clipCount = 10;
    screenCount = 1;
    channelCount = 1;
    screensAt = reinterpret_cast<uintptr_t>(screens);
    channelsAt = reinterpret_cast<uintptr_t>(channels);
    test::put(menu::addresses::tvLock, &lockObject);
    test::put(menu::addresses::tvClipCount, &clipCount);
    test::put(menu::addresses::tvClipRecords, dynamicClips);
    test::put(menu::addresses::tvBuiltinClips, builtinClips);
    test::put(menu::addresses::tvScreenCount, &screenCount);
    test::put(menu::addresses::tvScreens, &screensAt);
    test::put(menu::addresses::tvChannelCount, &channelCount);
    test::put(menu::addresses::tvChannels, &channelsAt);
    test::put(menu::addresses::tvTextureVtable, &textureVtable);
    test::put(menu::addresses::tvViewVtable, &viewVtable);
    test::put(menu::addresses::tvImageVtable, &imageVtable);
    test::put(menu::addresses::tvViewCreate, fakeViewCreate);
    test::put(addresses::gfxCreateImage, fakeCreateImage);
    test::put(menu::addresses::tvMovieCount, &movieCount);
    test::put(menu::addresses::tvMovieRecords, movieRecords);
    test::put(addresses::tvMovieTable, movieTable);
    test::put(addresses::tvMovieFill, fakeMovieFill);
    test::put(addresses::tvMovieNext, fakeMovieNext);
    test::put(addresses::tvAudioPool, &audioPoolAt);
    test::put(addresses::tvAudioCount, &audioCount);
    test::put(addresses::tvAudioStride, &audioStride);
    test::put(addresses::tvAudioBitmap, &audioBitmap);
    test::put(addresses::tvAudioTypes, audioTypes);
    test::put(addresses::soundBuffers, &soundMixerAt);
    test::put(addresses::soundClock, &soundClockAt);
    test::put(addresses::lockEnter, fakeEnter);
    test::put(addresses::lockLeave, fakeLeave);
}

void openTv() {
    setup();
    test::openMenu();
    CHECK(test::choose("Screen & sound"));
    CHECK(test::choose("Game Mods Menu"));
    CHECK(test::choose("TV Menu"));
}

/* What the loader does with the picture that was asked for. */
void answer(const char *name, uint8_t seed) {
    auto &box = test::game.host.shared->tv;
    for (size_t i = 0; i < sizeof box.pixels[0]; i++) {
        box.pixels[0][i] = static_cast<uint8_t>(seed + (i % 251));
    }
    box.answer.source = 1;
    std::strcpy(box.answer.name, name);
    box.answer.count = 2;
    box.answer.index = seed == 0 ? 0 : 1;
    box.answer.wanted = box.wanted.picture;
}

uint8_t expectedByte(uint8_t seed, size_t place) {
    /* Red and blue change places on the way into the game's picture; opacity is full. */
    const size_t channel = place % 4;
    if (channel == 3) {
        return 255;
    }
    const size_t from = place - channel + (channel == 1 ? 1 : 2 - channel);
    return static_cast<uint8_t>(seed + (from % 251));
}

bool pictureWritten(uint8_t seed) {
    for (int32_t y = 0; y < 360; y++) {
        for (int32_t x = 0; x < 640 * 4; x++) {
            const size_t place = static_cast<size_t>(y) * 640 * 4 + x;
            if (tvPixels[static_cast<size_t>(y) * pitch + x] != expectedByte(seed, place)) {
                return false;
            }
        }
        if (tvPixels[static_cast<size_t>(y) * pitch + 640 * 4] != 0xee) { /* the padding is left alone */
            return false;
        }
    }
    return true;
}

/* The game's own clip picture, as Frank's console showed it. */
void makeBigTexture() {
    putAt<uintptr_t>(texture, 24, reinterpret_cast<uintptr_t>(bigPixels));
    putAt<uint16_t>(texture, 56, 1920);
    putAt<uint16_t>(texture, 58, 1088);
    texture[63] = 29;
    putAt<uint32_t>(texture, 84, 8847360);
    view[19] = 29;
}

bool bigUntouched() {
    for (const uint8_t byte : bigPixels) {
        if (byte != 0xee) {
            return false;
        }
    }
    return true;
}

bool untouched() {
    for (const uint8_t byte : tvPixels) {
        if (byte != 0xee) {
            return false;
        }
    }
    return true;
}

/* Asks the image hook for the picture of our own, as the hidden loader does through GFx. */
void *askOwnPicture() {
    alignas(8) uint8_t string[0x80] = {};
    std::strcpy(reinterpret_cast<char *>(string) + 0xc, "img://0/1869375493");
    uintptr_t tagged = reinterpret_cast<uintptr_t>(string) | 1U;
    return ol_core_image(nullptr, nullptr, &tagged);
}

void makeOwnPicture() {
    CHECK(askOwnPicture() == ownImage);
}

uint32_t slotClip() {
    uint32_t clip = 0;
    std::memcpy(&clip, channels + 16 + 8, sizeof clip);
    return clip;
}

template <typename T> T recordField(size_t offset) {
    T value{};
    std::memcpy(&value, dynamicClips + offset, sizeof value);
    return value;
}

/* The picture of our own is written red, green, blue, opacity: the shared picture is
 * blue, green, red, so the outer channels swap (Frank's blue skin on channels, tv12). */
bool ownPictureWritten(uint8_t seed) {
    for (int32_t y = 0; y < 360; y++) {
        for (int32_t x = 0; x < 640 * 4; x++) {
            const size_t place = static_cast<size_t>(y) * 640 * 4 + x;
            const size_t source = place + (x % 4 == 0 ? 2 : x % 4 == 2 ? -2 : 0);
            const uint8_t want = x % 4 == 3 ? 255 : static_cast<uint8_t>(seed + (source % 251));
            if (ownPixels[static_cast<size_t>(y) * ownPitch + x] != want) {
                return false;
            }
        }
        if (ownPixels[static_cast<size_t>(y) * ownPitch + 640 * 4] != 0xee) { /* padding left alone */
            return false;
        }
    }
    return true;
}

bool ownUntouched() {
    for (const uint8_t byte : ownPixels) {
        if (byte != 0xee) {
            return false;
        }
    }
    return true;
}

/* A second television in the same groups, on the same clip. */
void addSecondScreen() {
    screens[1] = 0;
    channels[1] = 0;
    putAt<uint64_t>(screens, 528 + 16, secondScreenKey);
    putAt<uint32_t>(screens, 528 + 32, 0xa928f050);
    putAt<uint64_t>(channels, 16 + 16, secondScreenKey);
    putAt<uint32_t>(channels, 16 + 16 + 8, clipId);
    channels[16 + 16 + 13] = 2;
}

uint32_t secondSlotClip() {
    uint32_t clip = 0;
    std::memcpy(&clip, channels + 16 + 16 + 8, sizeof clip);
    return clip;
}

/* A second movie entry, for the same clip or another one, with a ring of its own. */
void addSecondMovieRecord(uint32_t clip, uint64_t &ringObject) {
    movieCount = 2;
    putAt<uint32_t>(movieRecords, 2376 + 3600, clip);
    putAt<uintptr_t>(movieRecords, 4752 + 976, reinterpret_cast<uintptr_t>(&ringObject));
    putAt<uint32_t>(movieRecords, 4752 + 1280, 2);
}

/* A second type 5 sound in the pool, with that ring, writing to the same buffers. */
void addSecondMovieSource(uint64_t &ringObject) {
    audioCount = 2;
    audioBitmap = 3;
    audioTypes[1] = 5;
    putAt<uintptr_t>(audioPool, 288, reinterpret_cast<uintptr_t>(movieTable + 0x10));
    putAt<uint16_t>(audioPool, 288 + 8, 0);
    putAt<uint16_t>(audioPool, 288 + 10, 1);
    putAt<uint16_t>(audioPool, 288 + 12, 0xffff);
    putAt<uint16_t>(audioPool, 288 + 14, 0xffff);
    putAt<uintptr_t>(audioPool, 288 + 72, reinterpret_cast<uintptr_t>(&ringObject));
}

uintptr_t sourceVptr(size_t offset) {
    uintptr_t vptr = 0;
    std::memcpy(&vptr, audioPool + offset, sizeof vptr);
    return vptr;
}

using MovieFill = int64_t(void *);
MovieFill *sourceFill(size_t offset) {
    MovieFill *fill = nullptr;
    const uintptr_t vptr = sourceVptr(offset);
    std::memcpy(&fill, reinterpret_cast<const void *>(vptr), sizeof fill);
    return fill;
}

/* Chooses the movie and answers as the loader does, so a frame takes the televisions. */
void playFilm() {
    CHECK(test::choose("Custom videos"));
    CHECK(test::choose("Film One"));
    auto &box = test::game.host.shared->tv;
    box.play.state = 2; /* Playing */
    box.play.entry = 1;
    std::strcpy(box.play.title, "Film One");
    box.play.frameBuffer = 1;
    box.play.frameSeq = 1;
    makeOwnPicture();
    test::frame();
}

} // namespace

TEST(showsTheTvRowsAndDiagnostics) {
    test::start();
    openTv();
    test::frames(2);
    CHECK(test::shows("Custom TV"));
    CHECK(test::shows("Next picture"));
    CHECK(test::shows("Stop / restore"));
    CHECK(test::shows("off, diagnostics below"));
    CHECK(test::shows("clip=10 scr=1 chn=1"));
    CHECK(test::shows("hash=0x84b563a8"));
    CHECK(test::shows("known=Y"));
    CHECK(test::shows("vt=OK 640x360 f28"));
    CHECK(test::shows("tile=0"));
    CHECK(test::shows("size=936000 pitch=2600"));
    CHECK(test::shows("fake=none free#=0"));
    CHECK(test::shows("free#=0 tvs=1"));
    CHECK(test::shows("own=I st=0 att=0"));
    CHECK(untouched());
    CHECK_EQUAL(slotClip(), clipId);
}

TEST(writesThePictureIntoTheClipTextureAndStops) {
    test::start();
    openTv();
    CHECK(test::choose("Custom TV"));
    CHECK(test::game.host.shared->tv.wanted.picture != 0); /* the loader was asked */
    test::frame();
    CHECK(untouched()); /* not before the loader answers */
    answer("first.png", 0);
    test::frame();
    CHECK(pictureWritten(0));
    CHECK(lockEnters > 0);
    CHECK_EQUAL(lockEnters, lockLeaves);
    CHECK(test::shows("writing the picture to the TV"));
    CHECK(test::shows("clip texture"));
    CHECK(test::shows("first.png (1/2)"));
    CHECK_EQUAL(slotClip(), clipId); /* the clip's own picture: no channel was pointed anywhere */
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);

    /* The game draws its clip again; the next frame writes the picture again. */
    std::memset(tvPixels, 0xee, sizeof tvPixels);
    test::frame();
    CHECK(pictureWritten(0));

    CHECK(test::choose("Next picture"));
    answer("second.png", 7);
    test::frame();
    CHECK(pictureWritten(7));
    CHECK(test::shows("second.png (2/2)"));

    CHECK(test::choose("Stop / restore"));
    CHECK(!tvCustom);
    CHECK_EQUAL(test::game.message, "TV: stopped. The game draws its own picture again.");
    std::memset(tvPixels, 0xee, sizeof tvPixels);
    test::frames(3);
    CHECK(untouched());
}

TEST(refusesWhenTheClipCountIsNotTen) {
    test::start();
    openTv();
    clipCount = 9;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frames(100);
    CHECK(!tvCustom);
    CHECK(untouched());
    CHECK(test::game.message.find("television tables were not what was expected") != std::string::npos);
}

TEST(takesOverWithAPictureOfOurOwnAndGivesItBack) {
    test::start();
    openTv();
    makeBigTexture(); /* the game's clip picture as the console showed it: large, not written */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    CHECK(test::shows("waiting for own picture"));
    CHECK(test::shows("waiting image"));
    CHECK_EQUAL(slotClip(), clipId); /* nothing pointed at our clip before the picture exists */
    CHECK(bigUntouched());

    makeOwnPicture();
    CHECK_EQUAL(imageCreates, 1);
    uint32_t uses = 0;
    std::memcpy(&uses, ownImage + 8, sizeof uses);
    CHECK_EQUAL(uses, 2U); /* kept, so GFx letting go does not free it */
    test::frame();
    CHECK_EQUAL(viewCreates, 1);
    CHECK(ownPictureWritten(0));
    CHECK(bigUntouched());
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(recordField<uint32_t>(0), fakeClipId);
    CHECK_EQUAL(recordField<uintptr_t>(72), reinterpret_cast<uintptr_t>(ownTexture));
    CHECK_EQUAL(recordField<uintptr_t>(88), reinterpret_cast<uintptr_t>(ownView));
    CHECK(test::shows("own picture on the TV"));
    CHECK(test::shows("own texture"));
    CHECK(test::shows("own=R st=0 att=1 640x360 f28 d1 tile=0 m1 sz=936000 wv=OK"));
    CHECK(test::shows("fake=ours ready=Y taken=1"));
    CHECK(test::select("Channel"));
    CHECK(test::shows("clip=fake"));
    CHECK_EQUAL(lockEnters, lockLeaves);

    /* The next picture is written into the same picture of our own; no new one is made. */
    CHECK(test::choose("Next picture"));
    answer("second.png", 7);
    test::frame();
    CHECK(ownPictureWritten(7));
    CHECK_EQUAL(imageCreates, 1);
    CHECK_EQUAL(viewCreates, 1);
    CHECK_EQUAL(slotClip(), fakeClipId);

    /* The game installed our picture and view in the screen; stopping takes them out again. */
    putAt<uintptr_t>(screens, 88, reinterpret_cast<uintptr_t>(ownTexture));
    putAt<uintptr_t>(screens, 104, reinterpret_cast<uintptr_t>(ownView));
    CHECK(test::choose("Stop / restore"));
    CHECK(!tvCustom);
    test::frames(2);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
    CHECK_EQUAL(recordField<uintptr_t>(72), uintptr_t{0});
    CHECK_EQUAL(recordField<uintptr_t>(88), uintptr_t{0});
    uintptr_t installed = 1;
    std::memcpy(&installed, screens + 104, sizeof installed);
    CHECK_EQUAL(installed, uintptr_t{0});
    std::memcpy(&installed, screens + 88, sizeof installed);
    CHECK_EQUAL(installed, uintptr_t{0});
}

TEST(takesOverWhenTheClipPictureIsSwizzledOrTheWrongShape) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uint16_t>(texture, 64, 255); /* swizzled, as Frank's console showed */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
    CHECK(bigUntouched());
    CHECK(test::shows("tile=255"));
}

TEST(takesOverWhenTheSmallClipPictureIsNotAsExpected) {
    test::start();
    openTv();
    texture[63] = 27; /* not the format a television picture has, so it is not written directly */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
    CHECK(untouched());
}

TEST(takesEveryTelevisionThatCanBeTaken) {
    test::start();
    openTv();
    makeBigTexture();
    addSecondScreen();
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(secondSlotClip(), fakeClipId);
    CHECK(test::shows("fake=ours ready=Y taken=2"));
    CHECK(test::choose("Stop / restore"));
    test::frames(2);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(secondSlotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
}

TEST(aChannelChangeUnderUsIsWhatItReturnsTo) {
    test::start();
    openTv();
    makeBigTexture();
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);

    putAt<uint32_t>(channels, 16 + 8, otherClipId); /* the game changed the channel under us */
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId); /* taken again */
    CHECK(test::choose("Stop / restore"));
    test::frames(2);
    CHECK_EQUAL(slotClip(), otherClipId); /* and given back to the newest clip */
}

TEST(givesBackATelevisionWhenItIsSeenAgain) {
    test::start();
    openTv();
    makeBigTexture();
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);

    screenCount = 0; /* walked away from it */
    CHECK(test::choose("Stop / restore"));
    test::frames(3);
    CHECK_EQUAL(slotClip(), fakeClipId); /* not seen, so not yet given back */
    CHECK_EQUAL(recordField<uint32_t>(0), fakeClipId);
    screenCount = 1;
    test::frame();
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
}

TEST(refusesWhenAnotherTakeoverHasTheTelevision) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uint32_t>(dynamicClips, 0, fakeClipId); /* registered, but not by us */
    putAt<uintptr_t>(dynamicClips, 72, reinterpret_cast<uintptr_t>(texture));
    putAt<uintptr_t>(dynamicClips, 88, reinterpret_cast<uintptr_t>(view));
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frames(100);
    CHECK(!tvCustom);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), fakeClipId); /* theirs, left alone */
    CHECK(ownUntouched());
    CHECK(test::game.message.find("another television takeover") != std::string::npos);
}

TEST(neverTakesOverAnUnknownClip) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uint32_t>(channels, 16 + 8, 0x99999999); /* not one of the game's own clips */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frames(20);
    CHECK(tvCustom); /* waited for, not refused */
    CHECK_EQUAL(slotClip(), 0x99999999U);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
    CHECK(test::shows("unknown clip"));
    CHECK(ownUntouched());

    putAt<uint32_t>(channels, 16 + 8, clipId); /* a channel that can be taken */
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
}

TEST(refusesWhenTheViewOfOurOwnPictureIsNotAsExpected) {
    test::start();
    openTv();
    makeBigTexture();
    viewMode = 1; /* the view factory gives back something that is not a view */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK(tvCustom); /* tried again for a while first, not refused at once */
    CHECK_EQUAL(viewCreates, 1);
    test::frames(40);
    CHECK(!tvCustom);
    CHECK_EQUAL(viewCreates, 30);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
    CHECK(test::game.message.find("a picture of our own could not be made") != std::string::npos);
    CHECK(test::game.message.find("st=14") != std::string::npos);
    CHECK(test::shows("own=R st=14"));

    test::frames(20);
    CHECK_EQUAL(viewCreates, 30); /* off: not tried again until it is turned on */
    CHECK(test::choose("Custom TV")); /* turning it on tries again */
    test::frames(40);
    CHECK(!tvCustom);
    CHECK_EQUAL(viewCreates, 60);
    CHECK(test::choose("Custom TV"));
    test::frames(40);
    CHECK(!tvCustom);
    CHECK_EQUAL(viewCreates, 90); /* the session's view attempts are used up */
    CHECK(test::choose("Custom TV"));
    test::frames(5);
    CHECK(!tvCustom);
    CHECK_EQUAL(viewCreates, 90);
}

TEST(refusesWhenTheViewIsOfAnotherPicture) {
    test::start();
    openTv();
    makeBigTexture();
    viewMode = 2;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frames(40);
    CHECK(!tvCustom);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
    CHECK(test::game.message.find("st=15") != std::string::npos);
    CHECK(test::shows("own=R st=15"));
}

TEST(aViewThatFailsOnceWorksWhenTurnedOnAgain) {
    test::start();
    openTv();
    makeBigTexture();
    viewMode = 1;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frames(40);
    CHECK(!tvCustom);

    viewMode = 0; /* the transient failure is over */
    CHECK(test::choose("Custom TV"));
    test::frame();
    CHECK(tvCustom);
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
}

TEST(waitsForATelevisionInsteadOfRefusing) {
    test::start();
    openTv();
    screenCount = 0;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frames(120);
    CHECK(tvCustom);
    CHECK(untouched());
    CHECK(test::shows("stand near a TV that is on"));
    screenCount = 1;
    test::frame();
    CHECK(pictureWritten(0));
}

TEST(appliesTheSavedCustomTv) {
    test::start("gamemods_tv=1\n");
    setup();
    test::frame(); /* the features start, and the saved switch asks the loader */
    CHECK(test::game.host.shared->tv.wanted.picture != 0);
    answer("first.png", 0);
    test::frames(2);
    CHECK(pictureWritten(0));
}

TEST(takesOverWithATiledDeepOwnPictureAndABadWrapperVtable) {
    test::start();
    openTv();
    makeBigTexture();
    /* What Leonida never checks: tiling and depth of our own picture, and the wrapper's vtable.
     * The game's own television picture has tiling 255, so requiring 0 could refuse this. */
    putAt<uint16_t>(ownTexture, 60, 7);
    putAt<uint16_t>(ownTexture, 64, 255);
    putAt<uintptr_t>(ownWrapper, 0, reinterpret_cast<uintptr_t>(&textureVtable));
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
    CHECK(test::shows("own=R st=0 att=1 640x360 f28 d7 tile=255 m1 sz=936000 wv=BAD"));
}

TEST(takesOverWithAFormat29OwnPictureAndAsksTheViewFor29) {
    test::start();
    openTv();
    makeBigTexture();
    ownTexture[63] = 29; /* the same picture with sRGB on top, as the game's clip picture is */
    ownView[19] = 29;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(lastViewFormat, 29U); /* the view is asked for in the picture's own format */
    CHECK(ownPictureWritten(0));
    CHECK(test::shows("f29 d1 tile=0"));
}

TEST(takesOverWhenTheDescriptorSizeIsSmallerThanThePicture) {
    test::start();
    openTv();
    makeBigTexture();
    /* Leonida never reads the descriptor's size; requiring it to cover pitch by height may have
     * been refusing a good picture. It is recorded, and the black fill stays inside it. */
    putAt<uint64_t>(ownDescriptor, 16, 100);
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    CHECK_EQUAL(ownPixels[200], 0xee); /* the fill did not run past the descriptor's size */
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0)); /* written in full through the picture's own checked size */
}

TEST(waitsInsideTheImageUntilThePictureIsThere) {
    test::start();
    openTv();
    makeBigTexture();
    ownHolder = 0; /* the factory made the image, but the picture inside it is not there yet */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK(tvCustom); /* waiting, not refused and not latched */
    CHECK_EQUAL(slotClip(), clipId);
    CHECK(test::shows("own=X st=6 att=1"));
    CHECK(test::shows("waiting for own picture"));

    ownHolder = reinterpret_cast<uintptr_t>(ownTexture); /* the game finished filling it in */
    Tv::renderOwn();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
    CHECK_EQUAL(imageCreates, 1); /* the same image, looked at again */
}

TEST(asksForAFreshImageWhenThePictureNeverAppearsInside) {
    test::start();
    openTv();
    makeBigTexture();
    ownHolder = 0;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    for (int32_t render = 0; render < 605; render++) {
        Tv::renderOwn();
    }
    CHECK(Tv::ownState() == Tv::OwnState::Wanted); /* given up on that image, asking again */
    CHECK_EQUAL(Tv::ownDiag().attempts, 1);
    CHECK(Tv::ownDiag().stage == Tv::OwnStage::ChainTexture);

    ownHolder = reinterpret_cast<uintptr_t>(ownTexture);
    makeOwnPicture(); /* the fresh attempt the hidden loader was asked for */
    CHECK_EQUAL(Tv::ownDiag().attempts, 2);
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
}

TEST(showsTheStageWhenTheFactoryGivesNothing) {
    test::start();
    openTv();
    makeBigTexture();
    imageMode = 1;
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    CHECK(askOwnPicture() == nullptr);
    CHECK(Tv::ownState() == Tv::OwnState::Wanted); /* a fresh attempt is asked for */
    CHECK(askOwnPicture() == nullptr);
    CHECK(askOwnPicture() == nullptr);
    CHECK(Tv::ownState() == Tv::OwnState::Failed); /* three factory attempts, no more */
    test::frame();
    CHECK(!tvCustom);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK(test::game.message.find("st=1") != std::string::npos);
    CHECK(test::shows("own=F st=1 att=3"));

    imageMode = 0;
    CHECK(test::choose("Custom TV")); /* the attempts are used up; refused with the same stage */
    test::frame();
    CHECK(!tvCustom);
    CHECK_EQUAL(imageCreates, 3);
    CHECK(test::game.message.find("st=1") != std::string::npos);
}

TEST(showsTheStageWhenTheDescriptorIsNotAsExpected) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uint64_t>(ownDescriptor, 8, 100); /* a pitch Leonida would refuse */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    CHECK(askOwnPicture() == nullptr);
    CHECK_EQUAL(imageReleases, 1);
    CHECK(Tv::ownDiag().stage == Tv::OwnStage::DescTuple);
    CHECK(Tv::ownState() == Tv::OwnState::Wanted);

    putAt<uint64_t>(ownDescriptor, 8, ownPitch);
    makeOwnPicture(); /* the fresh attempt */
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(Tv::ownDiag().attempts, 2);
}

TEST(showsTheStageWhenTheOwnPictureHasTheWrongVtable) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uintptr_t>(ownTexture, 0, reinterpret_cast<uintptr_t>(&viewVtable));
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture(); /* the base cannot see vtables; the menu refuses it here */
    test::frame();
    CHECK(!tvCustom);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK_EQUAL(recordField<uint32_t>(0), 0U);
    CHECK(test::game.message.find("st=12") != std::string::npos);
    CHECK(test::shows("own=R st=12"));
}

TEST(waitsInsideTheImageWhenTheSizeIsNotWholeRows) {
    test::start();
    openTv();
    makeBigTexture();
    putAt<uint32_t>(ownTexture, 84, 936001); /* not a whole number of rows yet */
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frame();
    makeOwnPicture();
    test::frame();
    CHECK(tvCustom);
    CHECK(test::shows("own=X st=10 att=1"));
    putAt<uint32_t>(ownTexture, 84, static_cast<uint32_t>(sizeof ownPixels));
    Tv::renderOwn();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
}

TEST(givesUpWaitingForTheOwnPictureAndTriesAgainWhenTurnedOn) {
    test::start();
    openTv();
    makeBigTexture();
    CHECK(test::choose("Custom TV"));
    answer("first.png", 0);
    test::frames(950); /* the image hook never answers */
    CHECK(!tvCustom);
    CHECK_EQUAL(slotClip(), clipId);
    CHECK(test::game.message.find("st=16") != std::string::npos);
    CHECK(test::shows("own=W st=16"));

    CHECK(test::choose("Custom TV")); /* not latched: turning it on asks again */
    makeOwnPicture();
    test::frame();
    CHECK(tvCustom);
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(0));
}

TEST(showsFreeNoneWhenNoPlaceIsFree) {
    test::start();
    openTv();
    putAt<uint16_t>(dynamicClips, 4, 0); /* the one place is not free any more */
    test::frames(2);
    CHECK(test::shows("fake=none free#=none"));
    CHECK(test::shows("free#=none tvs=1"));
}

/* What the loader lists: one channel in a group, and one movie. */
void listEntries() {
    auto &box = test::game.host.shared->tv;
    std::strcpy(box.entries[0].name, "Weazel News");
    std::strcpy(box.entries[0].group, "News");
    box.entries[0].kind = 0; /* a channel */
    std::strcpy(box.entries[1].name, "Film One");
    box.entries[1].group[0] = '\0';
    box.entries[1].kind = 1; /* a movie */
    box.listCount = 2;
    box.listDone = box.wanted.list;
}

TEST(listsChannelsByGroupAndAnswersUnsupported) {
    test::start();
    openTv();
    listEntries();
    CHECK(test::shows("Stream diag"));
    CHECK(test::shows("Net diag"));
    CHECK(test::shows("Sound diag"));
    CHECK(test::choose("M3U channels"));
    CHECK(test::shows("News"));
    CHECK(test::choose("News"));
    CHECK(test::shows("Weazel News"));
    CHECK(test::choose("Weazel News"));
    auto &box = test::game.host.shared->tv;
    CHECK_EQUAL(box.wanted.command & 0xfU, 1U);          /* Play */
    CHECK_EQUAL((box.wanted.command >> 4) & 0xfffU, 0U); /* the channel */
    /* The loader answers honestly, and the menu reads it back as Unsupported. */
    box.play.state = 5; /* Unsupported */
    box.play.error = 3;
    box.play.entry = 0;
    std::strcpy(box.play.title, "Weazel News");
    test::frame();
    CHECK_EQUAL(Tv::playInfo().state, Tv::PlayState::Unsupported);
    CHECK_EQUAL(Tv::playInfo().error, 3);

    /* The diag rows, short enough to stay on the menu: the fetch numbers that used to run
     * off the right edge (stg, t, att, err) are on the Net diag row of their own. */
    box.play.framesDecoded = 1234;
    box.play.framesPresented = 1230;
    box.play.framesAcked = 1228;
    box.play.audioQueued = 123456;
    box.play.audioRead = 123000;
    box.play.clockMs = 123456;
    box.play.audioFallback = 0;
    box.play.segmentsFetched = 42;
    box.play.kilobytesFetched = 12345;
    box.play.bufferMs = 8000;
    box.play.streamDiag = 14U | (2U << 8) | (3U << 24); /* decode, attempt 2, 3 seconds in it */
    box.play.streamError = 0;
    box.play.streamBytes = 123U * 1024;
    test::press(buttons::circle); /* back to the groups, then to the TV Menu */
    test::press(buttons::circle);
    test::frame();
    CHECK(test::shows("f=1234/1230/1228 a=123k/123k clk=123s fb=0 stn=0"));
    CHECK(test::shows("seg=42 kb=12345+123 buf=8.0 stg=dec t=3 att=2 err=0"));
    CHECK(test::shows("guard=0 under=0"));
}

TEST(playsAMovieFrameAndAcknowledgesIt) {
    test::start();
    openTv();
    makeBigTexture();
    listEntries();
    CHECK(test::choose("Custom videos"));
    CHECK(test::shows("Film One"));
    CHECK(test::choose("Film One"));
    auto &box = test::game.host.shared->tv;
    CHECK_EQUAL(box.wanted.command & 0xfU, 1U);
    CHECK_EQUAL((box.wanted.command >> 4) & 0xfffU, 1U); /* the movie */
    CHECK(tvCustom);                                      /* choosing a movie turns the television on */

    /* The loader publishes a frame in buffer 1 and says it is playing. */
    for (size_t i = 0; i < sizeof box.pixels[1]; i++) {
        box.pixels[1][i] = static_cast<uint8_t>(9 + (i % 251));
    }
    box.play.state = 2; /* Playing */
    box.play.entry = 1;
    std::strcpy(box.play.title, "Film One");
    box.play.width = 1280;
    box.play.height = 720;
    box.play.positionMs = 65000;
    box.play.durationMs = 120000;
    box.play.frameBuffer = 1;
    box.play.frameSeq = 1;
    makeOwnPicture();
    test::frame();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK(ownPictureWritten(9));
    CHECK_EQUAL(box.wanted.frameAck, 1U);

    /* The television's own sound is hooked, so the channel is replaced, not heard under. */
    CHECK_EQUAL(Tv::movieAudioDiag().hooked, 1);
    CHECK(Tv::movieAudioDiag().tableOk);
    CHECK_EQUAL(Tv::movieAudioDiag().tableStage, 0);
    auto &music = test::game.host.shared->music;
    music.ring[0] = {.left = 16384, .right = -16384};
    music.framesWritten = 256;
    music.wanted.framesRead = 0;
    putAt<uint32_t>(soundClockPlace, 0x1548, 1);
    using Fill = int64_t(void *);
    uintptr_t vptr = 0;
    std::memcpy(&vptr, audioPool, sizeof vptr);
    CHECK(vptr != reinterpret_cast<uintptr_t>(movieTable + 0x10));
    Fill *fill = nullptr;
    std::memcpy(&fill, reinterpret_cast<const void *>(vptr), sizeof fill);
    CHECK_EQUAL(fill(audioPool), 1);
    CHECK_EQUAL(movieFillCalls, 1);          /* the game's fill ran first */
    CHECK(soundBuffers[0][0] == 0.5F);       /* then the movie's samples replaced it */
    CHECK(soundBuffers[1][0] == -0.5F);
    CHECK_EQUAL(music.wanted.framesRead, 256U);

    /* Pause and seek are commands to the loader. */
    test::press(buttons::circle); /* back to the TV Menu */
    test::frame();
    CHECK(test::shows("Playing Film One 1:05/2:00 1280x720"));
    CHECK(test::choose("Pause stream"));
    CHECK_EQUAL(box.wanted.command & 0xfU, 2U);
    CHECK_EQUAL(box.wanted.arg, 1);
    CHECK(test::choose("Seek forward 10s"));
    CHECK_EQUAL(box.wanted.command & 0xfU, 4U);
    CHECK_EQUAL(box.wanted.arg, 10);
    CHECK(test::choose("Stop stream"));
    CHECK_EQUAL(box.wanted.command & 0xfU, 3U);
    box.play.state = 0; /* the loader answers: stopped */
    test::frame();
    uintptr_t restored = 0;
    std::memcpy(&restored, audioPool, sizeof restored);
    CHECK_EQUAL(restored, reinterpret_cast<uintptr_t>(movieTable + 0x10));
}

TEST(hooksEveryTelevisionShowingTheSameClip) {
    test::start();
    openTv();
    makeBigTexture();
    addSecondScreen(); /* two televisions, one clip, a movie entry and ring for each */
    addSecondMovieRecord(clipId, secondMovieRingObject);
    addSecondMovieSource(secondMovieRingObject);
    listEntries();
    playFilm();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(secondSlotClip(), fakeClipId);
    const Tv::AudioDiag diag = Tv::movieAudioDiag();
    CHECK_EQUAL(diag.rings, 2);
    CHECK_EQUAL(diag.sources, 2);
    CHECK_EQUAL(diag.hooked, 2); /* not src=2/1, with one television still audible */
    CHECK_EQUAL(diag.foreign, 0);
    CHECK(sourceVptr(0) != reinterpret_cast<uintptr_t>(movieTable + 0x10));
    CHECK(sourceVptr(288) != reinterpret_cast<uintptr_t>(movieTable + 0x10));

    /* Both fills in one sound-clock tick: the first takes the movie's block, the second
     * is silent, and framesRead advances exactly once. */
    auto &music = test::game.host.shared->music;
    music.ring[0] = {.left = 16384, .right = -16384};
    music.framesWritten = 256;
    music.wanted.framesRead = 0;
    putAt<uint32_t>(soundClockPlace, 0x1548, 1);
    CHECK_EQUAL(sourceFill(0)(audioPool), 1);
    CHECK(soundBuffers[0][0] == 0.5F);
    CHECK(soundBuffers[1][0] == -0.5F);
    CHECK_EQUAL(music.wanted.framesRead, 256U);
    CHECK_EQUAL(sourceFill(288)(audioPool + 288), 1);
    CHECK(soundBuffers[0][0] == 0.0F); /* silenced, not the original channel */
    CHECK(soundBuffers[1][0] == 0.0F);
    CHECK_EQUAL(music.wanted.framesRead, 256U); /* taken once, however many televisions */
    CHECK_EQUAL(movieFillCalls, 2);             /* both game fills still ran first */

    test::press(buttons::circle); /* back to the TV Menu */
    test::frame();
    CHECK(test::shows("ring=2 src=2/2 foreign=0"));
    CHECK(test::choose("Stop stream"));
    auto &box = test::game.host.shared->tv;
    box.play.state = 0; /* the loader answers: stopped */
    test::frame();
    CHECK_EQUAL(sourceVptr(0), reinterpret_cast<uintptr_t>(movieTable + 0x10));
    CHECK_EQUAL(sourceVptr(288), reinterpret_cast<uintptr_t>(movieTable + 0x10));
    CHECK_EQUAL(Tv::movieAudioDiag().rings, 0);
    CHECK_EQUAL(Tv::movieAudioDiag().hooked, 0);
}

TEST(hooksTelevisionsShowingDifferentClips) {
    test::start();
    openTv();
    makeBigTexture();
    addSecondScreen();
    putAt<uint32_t>(channels, 16 + 16 + 8, otherClipId); /* the second shows another clip */
    addSecondMovieRecord(otherClipId, secondMovieRingObject);
    addSecondMovieSource(secondMovieRingObject);
    listEntries();
    playFilm();
    CHECK_EQUAL(slotClip(), fakeClipId);
    CHECK_EQUAL(secondSlotClip(), fakeClipId);
    const Tv::AudioDiag diag = Tv::movieAudioDiag();
    CHECK_EQUAL(diag.rings, 2);
    CHECK_EQUAL(diag.sources, 2);
    CHECK_EQUAL(diag.hooked, 2);
    CHECK_EQUAL(diag.foreign, 0);

    test::press(buttons::circle);
    test::frame();
    CHECK(test::shows("ring=2 src=2/2 foreign=0"));
    CHECK(test::choose("Stop stream"));
    auto &box = test::game.host.shared->tv;
    box.play.state = 0;
    test::frame();
    CHECK_EQUAL(sourceVptr(0), reinterpret_cast<uintptr_t>(movieTable + 0x10));
    CHECK_EQUAL(sourceVptr(288), reinterpret_cast<uintptr_t>(movieTable + 0x10));
    CHECK_EQUAL(Tv::movieAudioDiag().hooked, 0);
}

TEST(givingUpForTvLeavesTheFallbackStationWhenMyMusicIsOff) {
    test::start();
    openTv();
    CHECK(!myMusicIsOn());
    Tv::setMovieAudioRings({});
    /* The hidden station is the television's fallback, replaced so the movie is heard. */
    Music::replaceStation(64);
    myMusicGiveUpForTv(); /* choosing a movie does this; My Music was never on */
    CHECK(!myMusicIsOn());

    /* The replacement is still there: a sound of that station gets the ring's samples. */
    alignas(16) uint8_t sound[288] = {};
    putAt<uint16_t>(sound, 8, 0);
    putAt<uint16_t>(sound, 10, 1);
    putAt<uint16_t>(sound, 0x34, 64);
    putAt<uint16_t>(sound, 0x78, 2);
    auto &music = test::game.host.shared->music;
    music.ring[0] = {.left = 16384, .right = -16384};
    music.framesWritten = 256;
    music.wanted.framesRead = 0;
    putAt<uint32_t>(soundClockPlace, 0x1548, 1);
    soundBuffers[0][0] = 0.25F;
    soundBuffers[1][0] = 0.25F;
    playMusicInto(reinterpret_cast<uintptr_t>(sound));
    CHECK(soundBuffers[0][0] == 0.5F);
    CHECK(soundBuffers[1][0] == -0.5F);
    CHECK_EQUAL(music.wanted.framesRead, 256U);
    Music::replaceStation(0);
}
