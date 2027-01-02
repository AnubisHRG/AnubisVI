#include "core/music.hpp"

#include "core/atomic.hpp"
#include "core/host.hpp"
#include "core/language.hpp"
#include "core/own_pictures.hpp"
#include "core/tv.hpp"
#include "ol/memory.hpp"
#include "ol/text.hpp"
#include "ol/weapon_list.hpp"

namespace ol {

namespace {

constexpr uint32_t blockSize = 256; /* what a sound makes at a time */

static_assert(Music::mostStations == StationBox::most, "each station needs its place");

Atomic<uint16_t> replaced[Music::mostStations]; /* the numbers of the game's stations, 0 for none */
Atomic<bool> isPaused;

MusicBox &box() {
    return host()->shared->music;
}

template <typename T> T load(const T &place) {
    T value;
    __atomic_load(&place, &value, __ATOMIC_ACQUIRE);
    return value;
}

template <typename T> void store(T &place, T value) {
    __atomic_store_n(&place, value, __ATOMIC_RELEASE);
}

/* --- On the audio threads -------------------------------------------------------------------- */

/* The next part of the music. Several sounds of a station can play at once, so only the first one to ask gets it. */
class MusicReader {
  public:
    using Block = SoundFrame[blockSize];

    /* nullptr for all others, which are silent then. */
    const Block *next() {
        constexpr uintptr_t countAt = 0x1548;
        const Gate::Pass pass = gate_.enter();
        const uintptr_t clock = memory::readPointer(addresses::soundClock.get());
        const auto count = clock ? memory::read<uint32_t>(clock + countAt) : 0;
        if (!pass || count == lastCount_) {
            return nullptr;
        }
        lastCount_ = count;
        read();
        return &block_;
    }

    void reset() {
        gate_.reset();
        lastCount_ = 0;
    }

  private:
    void read() {
        MusicBox &music = box();
        const uint32_t place = music.wanted.framesRead;
        /* Negative for a moment when the loader drops the rest of a song. */
        const auto ready = static_cast<int32_t>(load(music.framesWritten) - place);
        const uint32_t size =
            isPaused.load() ? 0 : static_cast<uint32_t>(clamp<int32_t>(ready, 0, static_cast<int32_t>(blockSize)));
        for (uint32_t i = 0; i < blockSize; i++) {
            block_[i] = i < size ? music.ring[(place + i) % MusicBox::ringSize] : SoundFrame{};
        }
        store(music.wanted.framesRead, place + size);
    }

    Gate gate_;
    uint32_t lastCount_ = 0;
    Block block_ = {};
};

MusicReader reader;

/* The samples that a sound made for one channel, or nullptr when it has none. */
float *samplesOf(uint16_t buffer) {
    constexpr uint16_t none = 0xffff;
    constexpr uintptr_t buffersAt = 0x28;
    constexpr size_t bufferSize = blockSize * sizeof(float);
    const uintptr_t first = memory::readPointer(memory::follow(addresses::soundBuffers.get(), buffersAt));
    const uintptr_t place = first + (buffer * bufferSize);
    const bool isThere = buffer != none && first != 0 && memory::isReadable(place, bufferSize);
    return isThere ? reinterpret_cast<float *>(place) : nullptr;
}

float sampleOf(const SoundFrame &frame, int32_t channel, int32_t channels) {
    constexpr float loudest = 32768.0F;
    if (channels == 1) {
        return static_cast<float>(frame.left + frame.right) / (2 * loudest);
    }
    return static_cast<float>(channel % 2 == 0 ? frame.left : frame.right) / loudest;
}

bool isReplaced(uint16_t station) {
    bool isOne = false;
    for (const Atomic<uint16_t> &number : replaced) {
        isOne = isOne || number.load() == station;
    }
    return isOne && station != 0;
}


/* --- The television's own sound ---------------------------------------------------------------
 *
 * A television channel's sound is a movie sound in the game's pool of sounds (type 5). It
 * points at a table whose fill routine, at +0x10, makes its next 256 samples a channel.
 * The radio station route never touches it, which is why the channel stayed audible under a
 * movie. Here the table is copied once (0x100 bytes, the game's own never written), the
 * copy's fill slot is pointed at fillTvMovieAudio, and every movie sound whose ring is
 * one of the taken channels' is pointed at the copy with a compare-and-swap. Several
 * televisions can show the same clip, and one clip can have several movie entries, so
 * there can be several such sounds; the reader hands its next block to the first fill
 * that asks in a sound-clock tick and silence to the rest, so framesRead advances
 * exactly once a tick however many are hooked. The fill calls the
 * game's routine first, so its decoder keeps advancing, then overwrites every sample it
 * made with the movie's from the same reader a song uses: the channel is silenced, the
 * movie is heard at the television, and framesRead advances exactly as it does for a song,
 * so the loader's clock, pause and fallback are unchanged. Restoring points the sound back
 * at the game's table; a copy like ours that is not ours is left alone and only counted.
 */

alignas(16) uint8_t movieTableClone[0x100];
bool movieCloneReady = false;
bool movieTableOk = false;
int32_t movieTableStage = 0;
uint32_t movieFillSlot = 0;
uint32_t movieNextSlot = 0;
int32_t movieSources = 0;
int32_t movieHooked = 0;
int32_t movieForeign = 0;
constexpr int32_t mostMovieRings = 16;
Atomic<uintptr_t> movieRings[mostMovieRings]; /* the taken channels' rings, 0 for none */
Atomic<int32_t> movieRingCount;              /* how many of them there are, for the rows */

bool isMovieRing(uintptr_t ring) {
    bool isOne = false;
    for (const Atomic<uintptr_t> &place : movieRings) {
        isOne = isOne || (ring != 0 && place.load() == ring);
    }
    return isOne;
}
Atomic<bool> movieHookLive; /* clone hook actually installed on a source */
Atomic<uint32_t> movieFillCalls;
Atomic<uint32_t> movieFillSamples;
Atomic<uint32_t> movieGuardFails;
Atomic<uint32_t> movieUnderruns;

uintptr_t movieCloneSlot() {
    return reinterpret_cast<uintptr_t>(movieTableClone + 0x10);
}

int64_t fillTvMovieAudio(void *source) {
    using Fill = int64_t(void *);
    Fill *const original = addresses::tvMovieFill.function<Fill>();
    if (!original) {
        return 0;
    }
    const int64_t made = original(source);
    movieFillCalls.fetchAdd(1);
    if ((made & 0xff) == 0) {
        return made; /* the game made no samples; nothing to replace, nothing taken */
    }
    movieFillSamples.fetchAdd(1);
    const uintptr_t at = reinterpret_cast<uintptr_t>(source);
    if (movieRingCount.load() == 0) {
        return made; /* given back already; the game's own sound passes until restored */
    }
    if (!memory::isReadable(at, 80) || !isMovieRing(memory::readPointer(at + 72))) {
        movieGuardFails.fetchAdd(1);
        return made;
    }
    uint16_t buffers[4];
    int32_t channels = 0;
    for (int32_t channel = 0; channel < 4; channel++) {
        buffers[channel] = memory::read<uint16_t>(at + 8 + (static_cast<uintptr_t>(channel) * sizeof(uint16_t)));
        channels += buffers[channel] != 0xffff ? 1 : 0;
    }
    const MusicReader::Block *const music = reader.next();
    if (!music) {
        movieUnderruns.fetchAdd(1);
    }
    int32_t present = 0;
    for (int32_t channel = 0; channel < 4; channel++) {
        if (buffers[channel] == 0xffff) {
            continue;
        }
        float *const samples = samplesOf(buffers[channel]);
        if (!samples) {
            movieGuardFails.fetchAdd(1);
        }
        for (uint32_t i = 0; samples && i < blockSize; i++) {
            samples[i] = music ? sampleOf((*music)[i], present, channels) : 0.0F;
        }
        present++;
    }
    return made;
}

bool makeMovieClone() {
    if (movieCloneReady) {
        return true;
    }
    const uintptr_t table = addresses::tvMovieTable.get();
    /* The slots hold code addresses. memory::readPointer refuses those (it only keeps
     * pointers at readable data, and game code cannot be read), so it answered 0 for
     * both slots and the table never validated: tbl=BAD, hook never installed, the
     * original channel stayed audible. Read the slots raw and compare values. */
    const uintptr_t fillSeen =
        table != 0 && memory::isReadable(table, sizeof(movieTableClone))
            ? memory::read<uintptr_t>(table + 0x10)
            : 0;
    const uintptr_t nextSeen =
        table != 0 && memory::isReadable(table, sizeof(movieTableClone))
            ? memory::read<uintptr_t>(table + 0x18)
            : 0;
    movieFillSlot = static_cast<uint32_t>(fillSeen);
    movieNextSlot = static_cast<uint32_t>(nextSeen);
    movieTableStage = table == 0 || !memory::isReadable(table, sizeof(movieTableClone)) ? 1
                      : fillSeen != addresses::tvMovieFill.get()                        ? 2
                      : nextSeen != addresses::tvMovieNext.get()                        ? 3
                                                                                        : 0;
    movieTableOk = movieTableStage == 0;
    if (!movieTableOk) {
        return false; /* not the build these addresses are for; tried again next frame */
    }
    for (size_t i = 0; i < sizeof(movieTableClone); i++) {
        movieTableClone[i] = memory::read<uint8_t>(table + i);
    }
    *reinterpret_cast<uintptr_t *>(movieTableClone + 0x10) =
        reinterpret_cast<uintptr_t>(&fillTvMovieAudio);
    movieCloneReady = true;
    return true;
}

} // namespace

bool setTvMovieAudioRings(List<const uintptr_t> rings) {
    /* The distinct rings wanted, at most mostMovieRings of them. An empty list gives
     * every hooked sound back and frees the radio route at once, before the pool is
     * even looked at, so a pool that cannot be read this frame cannot keep the radio
     * silenced; the fills pass the game's own sound through meanwhile. */
    uintptr_t wanted[mostMovieRings] = {};
    int32_t wantedCount = 0;
    for (const uintptr_t ring : rings) {
        bool seen = ring == 0;
        for (int32_t at = 0; at < wantedCount; at++) {
            seen = seen || wanted[at] == ring;
        }
        if (!seen && wantedCount < mostMovieRings) {
            wanted[wantedCount++] = ring;
        }
    }
    for (int32_t at = 0; at < mostMovieRings; at++) {
        movieRings[at].store(at < wantedCount ? wanted[at] : uintptr_t{0});
    }
    movieRingCount.store(wantedCount);
    if (wantedCount == 0) {
        movieHookLive.store(false);
        movieHooked = 0;
    }
    if (!makeMovieClone()) {
        movieHooked = 0;
        movieHookLive.store(false);
        return false;
    }
    if (!addresses::tvAudioPool.isKnown() || !addresses::tvAudioCount.isKnown() ||
        !addresses::tvAudioStride.isKnown() || !addresses::tvAudioBitmap.isKnown() ||
        !addresses::tvAudioTypes.isKnown()) {
        return wantedCount > 0 && movieHooked > 0;
    }
    const uintptr_t pool = memory::readPointer(addresses::tvAudioPool.get());
    const uint32_t count = memory::read<uint32_t>(addresses::tvAudioCount.get());
    const uint32_t stride = memory::read<uint32_t>(addresses::tvAudioStride.get());
    const uintptr_t bitmap = addresses::tvAudioBitmap.get();
    const uintptr_t types = addresses::tvAudioTypes.get();
    if (pool == 0 || count > 2048 || stride < 288 || stride > 8192 ||
        !memory::isReadable(bitmap, ((count + 31) / 32) * sizeof(uint32_t)) ||
        !memory::isReadable(types, count)) {
        /* The pool is not readable this frame; hooked stays as it was, unless the rings
         * were given back above, which has already freed the radio route. */
        return wantedCount > 0 && movieHooked > 0;
    }
    const uintptr_t originalSlot = addresses::tvMovieTable.get() + 0x10;
    const uintptr_t cloneSlot = movieCloneSlot();
    int32_t sources = 0;
    int32_t hooked = 0;
    int32_t foreign = 0;
    for (uint32_t place = 0; place < count; place++) {
        const bool inUse = (memory::read<uint32_t>(bitmap + ((place >> 5) * sizeof(uint32_t))) >>
                            (place & 31U)) & 1U;
        if (!inUse || memory::read<uint8_t>(types + place) != 5) {
            continue;
        }
        const uintptr_t source = pool + (static_cast<uintptr_t>(place) * stride);
        if (!memory::isReadable(source, 80)) {
            continue;
        }
        sources++;
        uintptr_t vptr = memory::read<uintptr_t>(source); /* raw: our clone is not game data */
        const bool ours = vptr == cloneSlot;
        const bool family = vptr == originalSlot ||
                            (vptr != 0 && memory::isReadable(vptr, 16) &&
                             memory::read<uintptr_t>(vptr + 8) == addresses::tvMovieNext.get());
        if (family && !ours && vptr != originalSlot) {
            foreign++; /* another copy like ours; never fought over */
            continue;
        }
        const bool wantedRing = isMovieRing(memory::readPointer(source + 72));
        const uintptr_t desired = wantedRing && family ? cloneSlot : (ours ? originalSlot : vptr);
        if (desired != vptr) {
            __atomic_compare_exchange_n(reinterpret_cast<uintptr_t *>(source), &vptr, desired, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        }
        hooked += memory::read<uintptr_t>(source) == cloneSlot ? 1 : 0;
    }
    movieSources = sources;
    movieHooked = hooked;
    movieHookLive.store(hooked > 0);
    movieForeign = foreign;
    return hooked > 0;
}

Tv::AudioDiag tvMovieAudioDiag() {
    Tv::AudioDiag diag;
    diag.tableOk = movieTableOk;
    diag.tableStage = movieTableStage;
    diag.fillSlot = movieFillSlot;
    diag.nextSlot = movieNextSlot;
    diag.rings = movieRingCount.load();
    diag.sources = movieSources;
    diag.hooked = movieHooked;
    diag.foreign = movieForeign;
    diag.fillCalls = movieFillCalls.load();
    diag.fillSamples = movieFillSamples.load();
    diag.guardFails = movieGuardFails.load();
    diag.underruns = movieUnderruns.load();
    return diag;
}

namespace {

} // namespace

void playMusicInto(uintptr_t sound) {
    constexpr int32_t mostChannels = 4;
    constexpr uintptr_t buffersAt = 0x8;
    constexpr uintptr_t stationAt = 0x34;
    constexpr uintptr_t channelsAt = 0x78;

    if (movieHookLive.load()) {
        return; /* the television hook owns the ring; radio must not steal its blocks */
    }
    if (!isReplaced(memory::read<uint16_t>(sound + stationAt))) {
        return;
    }
    const auto channels = clamp<int32_t>(memory::read<uint16_t>(sound + channelsAt), 0, mostChannels);
    const MusicReader::Block *const music = reader.next();
    for (int32_t channel = 0; channel < channels; channel++) {
        const uintptr_t place = sound + buffersAt + (static_cast<uintptr_t>(channel) * sizeof(uint16_t));
        float *const samples = samplesOf(memory::read<uint16_t>(place));
        for (uint32_t i = 0; samples && i < blockSize; i++) {
            samples[i] = music ? sampleOf((*music)[i], channel, channels) : 0.0F;
        }
    }
}

void resetMusic() {
    setTvMovieAudioRings({});
    reader.reset();
    Music::replaceStations({});
    isPaused.store(false);
}

void stopMusic() {
    Music::stop();
    Music::replaceStations({});
}

/* --- For the menu ---------------------------------------------------------------------------- */

namespace {

constexpr uint32_t songBits = 16;
constexpr uint32_t songMask = (1U << songBits) - 1;

/* The same song again is another request. */
void ask(uint32_t song) {
    const uint32_t number = (box().wanted.song >> songBits) + 1;
    store(box().wanted.song, (number << songBits) | song);
}

bool isAnswered() {
    return load(box().answer.song) == box().wanted.song;
}

bool isSong(int32_t song) {
    return song >= 0 && song < Music::songCount();
}

bool canShow(const char *text) {
    return text[0] != '\0' && hasLettersFor(text);
}

bool isStation(int32_t station) {
    return station >= 0 && station < Music::stationCount();
}

} // namespace

void Music::readFolder() {
    store(box().wanted.stations, box().wanted.stations + 1);
    store(box().wanted.list, box().wanted.list + 1);
}

bool Music::isReadingFolder() {
    return load(box().list) != box().wanted.list;
}

int32_t Music::stationCount() {
    return clamp(static_cast<int32_t>(load(box().stations.count)), 0, mostStations);
}

const char *Music::stationName(int32_t station) {
    return isStation(station) ? box().stations.stations[station].name : "";
}

int32_t Music::songCountOf(int32_t station) {
    return isStation(station) ? static_cast<int32_t>(box().stations.stations[station].songCount) : 0;
}

uint64_t Music::stationPicture(int32_t station) {
    return isStation(station) ? ownPictureName(load(box().stations.stations[station].picture)) : 0;
}

void Music::lendPictures() {
    lendOwnPictures();
}

int32_t Music::station() {
    return static_cast<int32_t>(box().wanted.station);
}

void Music::chooseStation(int32_t station) {
    if (isStation(station) && station != Music::station()) {
        store(box().wanted.station, static_cast<uint32_t>(station));
        store(box().wanted.list, box().wanted.list + 1);
    }
}

int32_t Music::songCount() {
    return static_cast<int32_t>(load(box().songCount));
}

const char *Music::songName(int32_t song) {
    return isSong(song) ? box().names[song] : "";
}

const char *Music::songTitle(int32_t song) {
    return isSong(song) && canShow(box().tags[song].title) ? box().tags[song].title : songName(song);
}

const char *Music::songArtist(int32_t song) {
    return isSong(song) && canShow(box().tags[song].artist) ? box().tags[song].artist : "";
}

void Music::play(int32_t song) {
    if (isSong(song)) {
        stopTvPlay(); /* one ring, one owner: the song takes the movie's sound back */
        ask(static_cast<uint32_t>(song) + 1);
    }
}

void Music::stop() {
    if ((box().wanted.song & songMask) != 0) {
        ask(0);
    }
}

void Music::setPaused(bool paused) {
    isPaused.store(paused);
}

Music::State Music::state() {
    if ((box().wanted.song & songMask) == 0) {
        return State::Stopped;
    }
    if (!isAnswered()) {
        return State::Loading;
    }
    switch (load(box().answer.state)) {
    case MusicBox::SongState::Ended:
        return State::Ended;
    case MusicBox::SongState::Failed:
        return State::Failed;
    default:
        return State::Playing;
    }
}

int32_t Music::time() {
    if (state() != State::Playing && state() != State::Ended) {
        return 0;
    }
    const auto frames = static_cast<int32_t>(load(box().wanted.framesRead) - box().answer.songStart);
    return clamp<int32_t>(frames, 0, INT32_MAX) / static_cast<int32_t>(MusicBox::rate);
}

int32_t Music::length() {
    return isAnswered() ? static_cast<int32_t>(box().answer.songSeconds) : 0;
}

void Music::replaceStations(List<const uint16_t> numbers) {
    for (int32_t i = 0; i < mostStations; i++) {
        replaced[i].store(numbers.contains(i) ? numbers[i] : uint16_t{0});
    }
}

void Music::replaceStation(uint16_t number) {
    replaceStations({&number, 1});
}

} // namespace ol
