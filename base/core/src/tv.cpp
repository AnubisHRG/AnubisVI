#include "ol/tv.hpp"

#include "core/atomic.hpp"
#include "core/host.hpp"
#include "core/images.hpp"
#include "core/music.hpp"
#include "core/tv.hpp"
#include "core/tv_box.hpp"
#include "ol/gfx.hpp"
#include "ol/log.hpp"
#include "ol/music.hpp"
#include "ol/memory.hpp"

namespace ol {

namespace {

/* The public words and the box's words are the same numbers. */
static_assert(static_cast<uint32_t>(Tv::PlayState::Unsupported) ==
              static_cast<uint32_t>(TvBox::PlayState::Unsupported));
static_assert(static_cast<uint32_t>(Tv::EntryKind::Movie) == static_cast<uint32_t>(TvBox::Kind::Movie));

TvBox &box() {
    return host()->shared->tv;
}

/* The same picture again is another request: the number above the action bits always changes. */
void askFor(TvBox::Action action) {
    const uint32_t number = (box().wanted.picture >> TvBox::actionBits) + 1;
    __atomic_store_n(&box().wanted.picture, (number << TvBox::actionBits) | static_cast<uint32_t>(action),
                     __ATOMIC_RELEASE);
}

bool isAnswered() {
    const uint32_t wanted = box().wanted.picture;
    return wanted != 0 && __atomic_load_n(&box().answer.wanted, __ATOMIC_ACQUIRE) == wanted;
}

/* A command for the player: the argument first, the command word last, so the loader never
 * takes a command with the argument of the one before it. */
void command(TvBox::Command what, uint32_t index, int32_t arg) {
    const uint32_t sequence = (box().wanted.command >> (TvBox::commandBits + TvBox::indexBits)) + 1;
    __atomic_store_n(&box().wanted.arg, arg, __ATOMIC_RELAXED);
    __atomic_store_n(&box().wanted.command, TvBox::commandWord(sequence, index, what), __ATOMIC_RELEASE);
}

TvBox::PlayState playState() {
    return static_cast<TvBox::PlayState>(__atomic_load_n(&box().play.state, __ATOMIC_ACQUIRE));
}

/*
 * The picture of our own. The script thread asks for it (wantOwn), the render thread keeps a
 * hidden loader asking GFx for its URL (renderOwn), and the image hook makes it in the context
 * the game's image factory is proven in (createTvImage). The state is the hand-off between those
 * threads: the texture and the diagnostics below are written before Ready or Failed is stored,
 * and read only after that state is seen. Once Ready it never changes again this session, and
 * the picture is never freed. A failure is not latched for the session: turning Custom TV on
 * again asks again, up to mostOwnAttempts factory calls, so a transient failure cannot brick it.
 */
Atomic<Tv::OwnState> ownStateNow;
Tv::OwnTexture ownTextureNow;
Tv::OwnDiag ownDiagNow; /* kept after a failure, for the Status rows */

/* The image the factory made, kept from the moment it is made: extraction may have to wait. */
uintptr_t ownImageNow;
int32_t ownExtractRenders; /* renders spent looking for the picture inside it */
bool ownReask;             /* the hidden loader is to ask GFx again on the next render */

constexpr int32_t mostOwnAttempts = 3;      /* factory calls a session, however often it is asked */
constexpr int32_t mostExtractRenders = 600; /* renders of looking inside one image before giving up on it, as
                                               Leonida asks for a fresh one after about as long */

/* The hidden loader, on the render thread. It is never placed or shown; it only asks. */
gfx::Object ownRoot;
gfx::Image ownLoader;
bool ownLoaderMade;

/* Whether a pointer could be one of the game's objects at all. */
bool plausible(uintptr_t pointer) {
    return pointer >= 0x10000 && (pointer & 7U) == 0 && memory::isReadable(pointer, 1);
}

/*
 * From the GFx image to the picture a clip record points at, as Leonida walks it:
 * image + 16 is a wrapper, wrapper + 96 holds a pointer to the texture object. The checks are
 * Leonida's own and no more: 640 by 360, format 28 (29, the same picture with sRGB on top, is
 * also taken, and the view is then asked for in 29), one mip, a size that divides into whole
 * rows of at least a tight pitch, and pixels that can be read. Depth and tiling are recorded
 * in the diagnostics but never required — Leonida does not check them, and requiring tiling 0
 * here may have been refusing the very picture the factory makes (the game's own television
 * picture has tiling 255). The wrapper and texture vtables are the menu's offsets, so the menu
 * checks those before it uses this; everything that can be checked here is.
 *
 * Says where it stopped, and leaves what it saw in ownDiagNow either way.
 */
Tv::OwnStage extractOwnTexture(uintptr_t image, Tv::OwnTexture &out) {
    Tv::OwnDiag &diag = ownDiagNow;
    diag.wrapperOk = false;
    diag.holderOk = false;
    diag.textureOk = false;
    const uintptr_t wrapper = plausible(image) && memory::isReadable(image, 24) ? memory::readPointer(image + 16) : 0;
    if (!plausible(wrapper) || !memory::isReadable(wrapper, 104)) {
        return Tv::OwnStage::ChainWrapper;
    }
    diag.wrapperOk = true;
    const uintptr_t holder = memory::readPointer(wrapper + 96);
    if (!plausible(holder) || !memory::isReadable(holder, 8)) {
        return Tv::OwnStage::ChainHolder;
    }
    diag.holderOk = true;
    const uintptr_t texture = memory::readPointer(holder);
    if (!plausible(texture) || !memory::isReadable(texture, 128)) {
        return Tv::OwnStage::ChainTexture;
    }
    diag.textureOk = true;
    diag.width = memory::read<uint16_t>(texture + 56);
    diag.height = memory::read<uint16_t>(texture + 58);
    diag.depth = memory::read<uint16_t>(texture + 60);
    diag.format = memory::read<uint8_t>(texture + 63);
    diag.tiling = memory::read<uint16_t>(texture + 64);
    diag.mips = memory::read<uint8_t>(texture + 66);
    diag.size = memory::read<uint32_t>(texture + 84);
    const uintptr_t pixels = memory::readPointer(texture + 24);
    if (diag.width != Tv::width || diag.height != Tv::height) {
        return Tv::OwnStage::Dims;
    }
    if (diag.format != 28 && diag.format != 29) {
        return Tv::OwnStage::Format;
    }
    if (diag.mips != 1) {
        return Tv::OwnStage::Mips;
    }
    const uint32_t pitch = diag.size / Tv::height;
    if (diag.size < static_cast<uint32_t>(Tv::width * Tv::height * Tv::pixelSize) || pitch * Tv::height != diag.size ||
        pitch < static_cast<uint32_t>(Tv::width * Tv::pixelSize) || pitch % 4 != 0) {
        return Tv::OwnStage::SizePitch;
    }
    if (!plausible(pixels) || !memory::isReadable(pixels, static_cast<size_t>(pitch) * Tv::height)) {
        return Tv::OwnStage::Pixels;
    }
    out = {.image = image,
           .wrapper = wrapper,
           .texture = texture,
           .pixels = pixels,
           .pitch = pitch,
           .size = diag.size,
           .format = diag.format};
    return Tv::OwnStage::None;
}

/* Looks for the picture inside the image that was made. Ready, or still Extracting with the stage. */
void tryExtract() {
    Tv::OwnTexture made;
    const Tv::OwnStage stage = extractOwnTexture(ownImageNow, made);
    ownDiagNow.stage = stage;
    if (stage != Tv::OwnStage::None) {
        return;
    }
    ownTextureNow = made;
    ownStateNow.store(Tv::OwnState::Ready);
    log("[ol] tv: picture of our own ready");
}

/*
 * One attempt did not make a picture. While factory attempts are left, a fresh one is asked for
 * through the hidden loader, as Leonida asks again after about 600 frames; the stage of the
 * attempt that failed stays in the diagnostics until the next one answers. The image that was
 * made is left in the game, unfreed, as a Ready one would be.
 */
void failAttempt() {
    ownImageNow = 0;
    ownExtractRenders = 0;
    if (ownDiagNow.attempts < mostOwnAttempts) {
        ownReask = true;
        ownStateNow.store(Tv::OwnState::Wanted);
        log("[ol] tv: the picture of our own was not as expected; asking again");
    } else {
        ownStateNow.store(Tv::OwnState::Failed);
        log("[ol] tv: the picture of our own was not as expected; no attempts left this session");
    }
}

} // namespace

void Tv::ask() {
    askFor(TvBox::Action::Reload);
}

void Tv::next() {
    askFor(TvBox::Action::Next);
}

Tv::State Tv::state() {
    if (box().wanted.picture == 0) {
        return State::Idle;
    }
    return isAnswered() ? State::Ready : State::Loading;
}

const char *Tv::pictureName() {
    return isAnswered() ? box().answer.name : "";
}

int32_t Tv::pictureCount() {
    return isAnswered() ? static_cast<int32_t>(box().answer.count) : 0;
}

int32_t Tv::pictureIndex() {
    return isAnswered() ? static_cast<int32_t>(box().answer.index) : 0;
}

uint32_t Tv::pictureSerial() {
    return isAnswered() ? box().answer.wanted : 0;
}

const uint8_t *Tv::pixels() {
    /* The newest movie frame while one is published, else the still picture in buffer 0. */
    const TvBox::PlayState state = playState();
    const bool streaming = state == TvBox::PlayState::Opening || state == TvBox::PlayState::Buffering ||
                           state == TvBox::PlayState::Playing || state == TvBox::PlayState::Paused;
    const uint32_t buffer = streaming ? box().play.frameBuffer % TvBox::frameBuffers : 0;
    return box().pixels[buffer];
}

void Tv::reloadList() {
    __atomic_store_n(&box().wanted.list, box().wanted.list + 1, __ATOMIC_RELEASE);
}

bool Tv::isReadingList() {
    return __atomic_load_n(&box().listDone, __ATOMIC_ACQUIRE) != box().wanted.list;
}

int32_t Tv::entryCount() {
    const uint32_t count = __atomic_load_n(&box().listCount, __ATOMIC_ACQUIRE);
    return static_cast<int32_t>(count <= TvBox::mostEntries ? count : TvBox::mostEntries);
}

const char *Tv::entryName(int32_t entry) {
    return entry >= 0 && entry < entryCount() ? box().entries[entry].name : "";
}

const char *Tv::entryGroup(int32_t entry) {
    return entry >= 0 && entry < entryCount() ? box().entries[entry].group : "";
}

Tv::EntryKind Tv::entryKind(int32_t entry) {
    const bool movie = entry >= 0 && entry < entryCount() &&
                       box().entries[entry].kind == static_cast<uint32_t>(TvBox::Kind::Movie);
    return movie ? EntryKind::Movie : EntryKind::Channel;
}

void Tv::playEntry(int32_t entry) {
    if (entry < 0 || entry >= entryCount()) {
        return;
    }
    /* One ring, one owner: the movie's sound takes the song's place. */
    Music::stop();
    Music::setPaused(false);
    command(TvBox::Command::Play, static_cast<uint32_t>(entry), 0);
}

void Tv::pausePlay(bool paused) {
    /* The pause the sound reader knows: framesRead stops, so the movie's clock stops with it. */
    Music::setPaused(paused);
    command(TvBox::Command::Pause, 0, paused ? 1 : 0);
}

void Tv::stopPlay() {
    setMovieAudioRings({});
    if (isPlaying()) {
        Music::setPaused(false);
        command(TvBox::Command::Stop, 0, 0);
    }
}

void Tv::seekBy(int32_t seconds) {
    command(TvBox::Command::SeekBy, 0, seconds);
}

void Tv::setRepeat(bool repeat) {
    command(TvBox::Command::SetRepeat, 0, repeat ? 1 : 0);
}

Tv::PlayInfo Tv::playInfo() {
    PlayInfo info;
    info.state = static_cast<PlayState>(playState());
    info.error = static_cast<int32_t>(box().play.error);
    info.entry = box().play.entry < TvBox::mostEntries ? static_cast<int32_t>(box().play.entry) : -1;
    info.title = box().play.title;
    info.width = static_cast<int32_t>(box().play.width);
    info.height = static_cast<int32_t>(box().play.height);
    info.positionMs = box().play.positionMs;
    info.durationMs = box().play.durationMs;
    info.repeat = box().play.repeat != 0;
    info.framesDecoded = box().play.framesDecoded;
    info.framesPresented = box().play.framesPresented;
    info.framesAcked = box().play.framesAcked;
    info.audioQueued = box().play.audioQueued;
    info.audioRead = box().play.audioRead;
    info.clockMs = box().play.clockMs;
    info.audioFallback = box().play.audioFallback != 0;
    info.segmentsFetched = box().play.segmentsFetched;
    info.kilobytesFetched = box().play.kilobytesFetched;
    info.bufferMs = box().play.bufferMs;
    info.netStage = box().play.streamDiag & 0xff;
    info.netAttempt = (box().play.streamDiag >> 8) & 0xff;
    info.netRedirect = (box().play.streamDiag >> 16) & 0xff;
    info.netStageSeconds = box().play.streamDiag >> 24;
    info.netError = box().play.streamError;
    info.netBytes = box().play.streamBytes;
    info.fetchCount = box().play.fetchCount;
    info.retiring = box().play.retiring;
    info.live = info.entry >= 0 && entryKind(info.entry) == EntryKind::Channel;
    return info;
}

bool Tv::setMovieAudioRings(List<const uintptr_t> rings) {
    return setTvMovieAudioRings(rings);
}

Tv::AudioDiag Tv::movieAudioDiag() {
    return tvMovieAudioDiag();
}

bool Tv::isPlaying() {
    const TvBox::PlayState state = playState();
    return state == TvBox::PlayState::Opening || state == TvBox::PlayState::Buffering ||
           state == TvBox::PlayState::Playing || state == TvBox::PlayState::Paused;
}

uint32_t Tv::frameSerial() {
    return __atomic_load_n(&box().play.frameSeq, __ATOMIC_ACQUIRE);
}

void Tv::ackFrame(uint32_t serial) {
    if (serial != 0) {
        __atomic_store_n(&box().wanted.frameAck, serial, __ATOMIC_RELEASE);
    }
}

void stopTvPlay() {
    Tv::stopPlay();
}

void Tv::wantOwn() {
    ownStateNow.replace(OwnState::Idle, OwnState::Wanted);
}

bool Tv::retryOwn() {
    const OwnState state = ownStateNow.load();
    if (state == OwnState::Ready || state == OwnState::Extracting) {
        return true; /* already made, or still being looked for inside the image that was made */
    }
    if (ownDiagNow.attempts >= mostOwnAttempts) {
        return false;
    }
    if (state == OwnState::Wanted) {
        ownReask = true; /* still waiting: ask the hidden loader again, in case the first ask was lost */
        return true;
    }
    ownExtractRenders = 0;
    ownReask = state == OwnState::Failed; /* the loader asked once already; it must ask again */
    ownStateNow.store(OwnState::Wanted);
    return true;
}

Tv::OwnState Tv::ownState() {
    return ownStateNow.load();
}

Tv::OwnTexture Tv::ownTexture() {
    return ownTextureNow;
}

Tv::OwnDiag Tv::ownDiag() {
    return ownDiagNow;
}

void Tv::renderOwn() {
    OwnState state = ownStateNow.load();
    if (state == OwnState::Extracting) {
        /* The factory made an image; the picture inside it may still be being filled in, so it
         * is looked for again every render, as Leonida re-checks its own every frame and never
         * latches the answer. Only after a long while is this image given up on. */
        tryExtract();
        state = ownStateNow.load();
        if (state == OwnState::Extracting && ++ownExtractRenders > mostExtractRenders) {
            failAttempt();
            state = ownStateNow.load();
        }
    }
    if (state == OwnState::Idle || state == OwnState::Failed || (state == OwnState::Ready && !ownLoaderMade)) {
        return;
    }
    if (!ownLoaderMade) {
        if (!ownRoot.openRoot() || !ownLoader.create(ownRoot)) {
            ownLoader.forget();
            ownRoot.forget();
            return; /* the HUD may still be building; tried again next render */
        }
        ownLoader.show(urls::tv, 1);
        ownLoaderMade = true;
        ownReask = false;
        log("[ol] tv: asking for a picture of our own");
    } else if (ownReask && state == OwnState::Wanted) {
        ownLoader.show(urls::tv, 1); /* a fresh attempt: ask GFx for the picture again */
        ownReask = false;
        log("[ol] tv: asking for a picture of our own again");
    }
    ownLoader.poll();
}

void Tv::forgetOwnHud() {
    ownLoader.forget();
    ownRoot.forget();
    ownLoaderMade = false;
}

void Tv::leaveOwnHud() {
    if (ownLoaderMade) {
        ownLoader.release();
        ownRoot.release();
        ownLoaderMade = false;
    }
}

void resetTv() {
    Tv::setMovieAudioRings({});
    ownStateNow.store(Tv::OwnState::Idle);
    ownTextureNow = {};
    ownDiagNow = {};
    ownImageNow = 0;
    ownExtractRenders = 0;
    ownReask = false;
    Tv::forgetOwnHud();
}

void *createTvImage() {
    const Tv::OwnState state = ownStateNow.load();
    if (state == Tv::OwnState::Ready) {
        return reinterpret_cast<void *>(ownTextureNow.image); /* asked again; the same picture */
    }
    if (state == Tv::OwnState::Extracting) {
        return reinterpret_cast<void *>(ownImageNow); /* the same image; still looking inside it */
    }
    if (state != Tv::OwnState::Wanted) {
        return nullptr;
    }
    if (ownDiagNow.attempts >= mostOwnAttempts) {
        ownStateNow.store(Tv::OwnState::Failed);
        return nullptr;
    }
    ownDiagNow = {.attempts = ownDiagNow.attempts + 1}; /* a fresh snapshot for this attempt */
    void *image = newBlankImage(Tv::width, Tv::height, &ownDiagNow);
    if (!image) {
        failAttempt(); /* the stage is in the diagnostics: factory, or its descriptor */
        return nullptr;
    }
    ownImageNow = reinterpret_cast<uintptr_t>(image);
    ownExtractRenders = 0;
    /* Leonida raises the image's count of uses when it keeps one, so GFx letting go of the loader
     * does not free the picture under the television. It is then kept, and never freed. Raised
     * now, before extraction, because the looking may go on for renders after GFx lets go. */
    __atomic_fetch_add(reinterpret_cast<uint32_t *>(ownImageNow + 8), 1U, __ATOMIC_ACQ_REL);
    ownStateNow.store(Tv::OwnState::Extracting);
    tryExtract(); /* usually it is all there already */
    return image;
}

} // namespace ol
