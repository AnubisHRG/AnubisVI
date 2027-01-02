#include "ol_loader/tv_engine.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <utility>

#include <pthread.h>
#include <unistd.h>

#include "ol_loader/log.hpp"

namespace ol::loader {

namespace {

constexpr size_t mostQueuedFrames = 18; /* holds the decode-ahead window at 30 fps */
constexpr size_t mostQueuedAudio = MusicBox::rate; /* a second of sound, decoded ahead */
constexpr int32_t frameEarlyMs = 50;               /* publish a picture this far before its sound */
constexpr int32_t frameLateMs = 250;               /* later than this, a picture is dropped */
constexpr int64_t audioStallMs = 750; /* framesRead still this long: the wall clock paces instead */
constexpr int32_t decodeAheadMs = 500; /* decoding stops this far ahead of the clock. At 2500
                                        * with a 6-frame queue the engine decoded 2.5 s ahead,
                                        * dropped all but 6 pictures, published those, then
                                        * froze ~2 s while the clock caught up to the next
                                        * decoded picture: 86 presented of 366 decoded at
                                        * 11 s, visibly choppy. */

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

struct TvEngine::Session {
    pthread_t handle{};
    bool started = false;
    std::atomic<bool> done{false};
    std::shared_ptr<TvNetControl> control = std::make_shared<TvNetControl>();
    TvEngine *engine = nullptr;
    std::string path;
    std::string title;
    bool live = false;
    uint64_t generation = 0;
};

TvEngine::TvEngine(Sink sink, DecoderFactory makeDecoder)
    : sink_(std::move(sink)), makeDecoder_(std::move(makeDecoder)) {}

TvEngine::~TvEngine() {
    stop();
    /* Workers are detached (tick never joins); wait for them to report done so none
     * outlives the engine it points back at. Every stage they can sit in is bounded
     * or interruptible, and stop() already interrupted them. */
    for (auto &session : retiring_) {
        while (session->started && !session->done.load()) {
            usleep(1000);
        }
    }
    retiring_.clear();
}

void TvEngine::setState(TvBox::PlayState state, TvBox::PlayError error) {
    error_.store(error);
    state_.store(state);
}

bool TvEngine::isActive() const {
    const TvBox::PlayState state = state_.load();
    return state == TvBox::PlayState::Opening || state == TvBox::PlayState::Buffering ||
           state == TvBox::PlayState::Playing || state == TvBox::PlayState::Paused;
}

bool TvEngine::start(std::string path, std::string title, bool live) {
    stop();
    {
        std::lock_guard lock(titleMutex_);
        title_ = title;
    }
    openingSinceMs_.store(nowMs());
    positionMs_.store(0);
    durationMs_.store(0);
    width_.store(0);
    height_.store(0);
    paused_.store(false);
    framesDecoded_.store(0);
    framesPresented_.store(0);
    audioQueued_.store(0);
    audioRead_.store(0);
    clockMs_.store(0);
    audioFallback_.store(false);
    live_.store(live);
    segmentsFetched_.store(0);
    kilobytesFetched_.store(0);
    bufferMs_.store(0);
    buffering_.store(false);
    seekToMs_.store(-1);
    setState(TvBox::PlayState::Opening);

    auto session = std::make_shared<Session>();
    session->engine = this;
    session->path = std::move(path);
    session->title = title;
    session->live = live;
    session->generation = generation_.fetch_add(1) + 1;
    current_ = session;
    lastControl_ = session->control;
    /* The entry holds its own reference: a parked session outlives stop/start safely. */
    struct Held { std::shared_ptr<Session> session; };
    auto *held = new Held{session};
    const auto entry = [](void *given) -> void * {
        auto *held = static_cast<Held *>(given);
        std::shared_ptr<Session> session = held->session;
        delete held;
        session->engine->run(session, session->path, session->title, session->live);
        session->done.store(true);
        return nullptr;
    };
    if (pthread_create(&session->handle, nullptr, entry, held) != 0) {
        delete held;
        current_.reset();
        setState(TvBox::PlayState::Unsupported, TvBox::PlayError::NoThread);
        log("tv: the worker thread could not be started");
        return false;
    }
    session->started = true;
    pthread_detach(session->handle); /* tick reaps by done flag; joining there could block serve */
    return true;
}

void TvEngine::pause(bool paused) {
    if (isActive()) {
        paused_.store(paused);
    }
}

void TvEngine::seekBy(int32_t seconds) {
    if (!isActive() || live_.load()) {
        return; /* a live channel has nowhere to seek to */
    }
    int32_t target = positionMs_.load() + seconds * 1000;
    target = std::max(target, 0);
    if (durationMs_.load() > 0) {
        target = std::min(target, durationMs_.load());
    }
    seekToMs_.store(target);
}

void TvEngine::setRepeat(bool repeat) {
    repeat_.store(repeat);
}

void TvEngine::retireCurrent() {
    generation_.fetch_add(1); /* the retiring worker is stale from this instant */
    if (current_) {
        current_->control->interrupt();
        retiring_.push_back(current_);
        current_.reset();
    }
    /* Cap the parked pile: done ones go; a still-stuck one beyond the cap is forgotten
     * (detached, generation-stale, its control interrupted) rather than accumulating
     * decoders and segment buffers behind every switch. */
    while (retiring_.size() > 2) {
        auto done = std::find_if(retiring_.begin(), retiring_.end(),
                                 [](const std::shared_ptr<Session> &s) { return s->done.load(); });
        retiring_.erase(done != retiring_.end() ? done : retiring_.begin());
    }
}

void TvEngine::stop() {
    /* Interrupt and park, never join: joining here wedged the whole serve loop behind a
     * stuck channel, so stop, switch and the next movie all died with it. tick() joins
     * the worker once it reports done; every network stage is bounded or interruptible,
     * so that is seconds at worst, and the new session starts immediately either way. */
    paused_.store(false);
    retireCurrent();
    if (isActive()) {
        setState(TvBox::PlayState::Idle);
    }
}

void TvEngine::tick() {
    /* Reap by done flag only: workers are detached, so tick can never block the serve
     * loop in a join, however a worker's exit path behaves. */
    std::erase_if(retiring_, [](const std::shared_ptr<Session> &s) { return s->done.load(); });
    /* Opening watchdog, two bounds: no stage may sit for 20 s, and Opening as a whole
     * may not pass 60 s however the stages cycle (master+media+segment+probe retries
     * each resetting the stage clock was minutes of Opening). The fetch bounds should
     * fire first; this guarantees Opening ends in Playing or an honest error. */
    if (current_ && state_.load() == TvBox::PlayState::Opening &&
        (current_->control->stageAgeMs() > 20000 || nowMs() - openingSinceMs_.load() > 60000)) {
        log("tv: opening ", title(), " stuck at stage ", current_->control->stage.load(), " for ",
            static_cast<int32_t>(current_->control->stageAgeMs() / 1000), " s; giving up");
        retireCurrent();
        setState(TvBox::PlayState::Error, TvBox::PlayError::Timeout);
    }
}

uint32_t TvEngine::segmentsFetched() const {
    return std::max(segmentsFetched_.load(), lastControl_ ? lastControl_->segmentsFetched.load() : 0);
}
uint32_t TvEngine::kilobytesFetched() const {
    return std::max(kilobytesFetched_.load(), lastControl_ ? lastControl_->kilobytesFetched.load() : 0);
}
uint32_t TvEngine::netStage() const { return lastControl_ ? lastControl_->stage.load() : 0; }
uint32_t TvEngine::netStageSeconds() const {
    return lastControl_ ? static_cast<uint32_t>(lastControl_->stageAgeMs() / 1000) : 0;
}
uint32_t TvEngine::netAttempt() const { return lastControl_ ? lastControl_->attempt.load() : 0; }
uint32_t TvEngine::netRedirect() const { return lastControl_ ? lastControl_->redirect.load() : 0; }
int32_t TvEngine::netError() const { return lastControl_ ? lastControl_->lastError.load() : 0; }
uint32_t TvEngine::netBytes() const { return lastControl_ ? lastControl_->fetchBytes.load() : 0; }
uint32_t TvEngine::fetchCount() const { return lastControl_ ? lastControl_->fetchCount.load() : 0; }

void TvEngine::run(std::shared_ptr<Session> session, std::string path, std::string title, bool live) {
    /* Generation, not the current_ pointer: reading that shared_ptr here raced start/stop
     * assigning it on the serve thread. A stale worker sees a newer generation and stops
     * publishing state, frames and sound. */
    const auto current = [this, &session] { return generation_.load() == session->generation; };
    const auto sayState = [this, &current](TvBox::PlayState state,
                                           TvBox::PlayError error = TvBox::PlayError::None) {
        if (current()) {
            setState(state, error);
        }
    };
    std::unique_ptr<TvDecoder> decoder = makeDecoder_();
    if (decoder) {
        decoder->setNetControl(session->control.get());
        decoder->setBuffering([this, &current](bool buffering) {
            if (current()) {
                buffering_.store(buffering);
            }
        });
    }
    TvMediaInfo info;
    info.live = live;
    TvBox::PlayError error = TvBox::PlayError::None;
    if (!decoder || !decoder->open(path, info, error)) {
        const bool unsupported = error == TvBox::PlayError::NoEngine || error == TvBox::PlayError::UnsupportedStream ||
                                 error == TvBox::PlayError::HlsFailed;
        sayState(unsupported ? TvBox::PlayState::Unsupported : TvBox::PlayState::Error,
                 error == TvBox::PlayError::None ? TvBox::PlayError::OpenFailed : error);
        log("tv: ", title, " cannot be played (e=", static_cast<int32_t>(error_.load()), ")");
        return;
    }
    if (!current()) {
        return; /* switched away while opening: nothing of ours may land on the new session */
    }
    width_.store(info.width);
    height_.store(info.height);
    durationMs_.store(info.durationMs);
    if (info.hasVideo) {
        log("tv: playing ", title, " ", info.width, "x", info.height,
            info.hasAudio ? " with sound" : " without sound");
    } else {
        log("tv: playing ", title, " sound only");
    }
    sayState(TvBox::PlayState::Playing);
    sink_.resetRing();

    std::deque<TvFrame> frames;
    std::deque<TvAudio> sounds;
    size_t queuedAudio = 0;
    size_t soundOffset = 0; /* frames of sounds.front() already in the ring */
    bool ended = false;
    int32_t floorMs = 0; /* nothing before this is shown or heard, after a seek */

    /* The sound clock: the place in the movie of the sound the game has taken. */
    bool hasBase = false;
    int32_t basePtsMs = 0;
    uint32_t baseFrame = 0;
    /* Without sound, the wall clock from the last seek, less the time spent paused. */
    int64_t clockStartMs = nowMs();
    int32_t clockBaseMs = 0;
    int64_t pausedSinceMs = 0;
    int64_t pausedTotalMs = 0;
    /* The game not taking sound: framesRead last moved then, and the wall clock that paces
     * the pictures instead while it stays still. */
    uint32_t lastFramesRead = sink_.framesRead();
    const uint32_t firstFramesRead = lastFramesRead;
    int64_t audioMovedMs = nowMs();
    bool audioFallback = false;
    int64_t fallbackStartMs = 0;
    int32_t fallbackBaseMs = 0;
    int32_t decodedThroughMs = 0; /* the furthest place decoding has reached */

    const auto wallClockMs = [&]() -> int32_t {
        const int64_t pausedFor = pausedTotalMs + (pausedSinceMs != 0 ? nowMs() - pausedSinceMs : 0);
        return clockBaseMs + static_cast<int32_t>(nowMs() - clockStartMs - pausedFor);
    };
    const auto audioClockMs = [&]() -> int32_t {
        if (!hasBase) {
            return floorMs;
        }
        const auto taken = static_cast<int32_t>(sink_.framesRead() - baseFrame);
        return basePtsMs + static_cast<int32_t>(static_cast<int64_t>(taken) * 1000 / MusicBox::rate);
    };
    const auto fallbackClockMs = [&]() -> int32_t {
        return fallbackBaseMs + static_cast<int32_t>(nowMs() - fallbackStartMs);
    };
    const auto clockMs = [&]() -> int32_t {
        if (!info.hasAudio) {
            return wallClockMs();
        }
        return audioFallback ? std::max(audioClockMs(), fallbackClockMs()) : audioClockMs();
    };

    const auto clearQueues = [&]() {
        frames.clear();
        sounds.clear();
        queuedAudio = 0;
        soundOffset = 0;
    };

    const auto goTo = [&](int32_t targetMs) {
        if (!decoder->seek(targetMs)) {
            return false;
        }
        clearQueues();
        ended = false;
        floorMs = targetMs;
        hasBase = false;
        audioFallback = false;
        audioFallback_.store(false);
        lastFramesRead = sink_.framesRead();
        audioMovedMs = nowMs();
        decodedThroughMs = targetMs;
        clockBaseMs = targetMs;
        clockStartMs = nowMs();
        pausedTotalMs = 0;
        pausedSinceMs = paused_.load() ? nowMs() : 0;
        sink_.resetRing();
        positionMs_.store(targetMs);
        return true;
    };

    while (!session->control->stopped() && current()) {
        if (const int32_t target = current() ? seekToMs_.exchange(-1) : -1; target >= 0) {
            if (!goTo(target)) {
                sayState(TvBox::PlayState::Error, TvBox::PlayError::DecodeFailed);
                return;
            }
        }

        const bool paused = paused_.load();
        if (paused && pausedSinceMs == 0) {
            pausedSinceMs = nowMs();
            if (audioFallback) {
                fallbackBaseMs = fallbackClockMs(); /* frozen where it is, as the sound is */
            }
        } else if (!paused && pausedSinceMs != 0) {
            pausedTotalMs += nowMs() - pausedSinceMs;
            pausedSinceMs = 0;
            audioMovedMs = nowMs(); /* pausing is not a stall */
            if (audioFallback) {
                fallbackStartMs = nowMs();
            }
        }
        sayState(paused ? TvBox::PlayState::Paused
                        : buffering_.load() ? TvBox::PlayState::Buffering
                                            : TvBox::PlayState::Playing);
        segmentsFetched_.store(decoder->segmentsFetched());
        kilobytesFetched_.store(decoder->kilobytesFetched());
        bufferMs_.store(decoder->bufferMs());

        /* Is the game taking sound? If it stops (or never starts: the hidden station is not
         * being heard on foot), framesRead freezes and a clock that waits for it freezes the
         * movie on its first picture. The wall clock paces instead until sound moves again;
         * then stale sound is dropped and the ring reset, so sound rejoins at the picture. */
        if (info.hasAudio && !paused) {
            const uint32_t read = sink_.framesRead();
            audioRead_.store(read >= firstFramesRead ? read - firstFramesRead : 0);
            if (read != lastFramesRead) {
                lastFramesRead = read;
                audioMovedMs = nowMs();
                if (audioFallback && audioClockMs() < fallbackClockMs() - 500) {
                    sink_.resetRing();
                    hasBase = false;
                    while (!sounds.empty() &&
                           sounds.front().ptsMs +
                                   static_cast<int32_t>(sounds.front().frames.size() * 1000 / MusicBox::rate) <
                               fallbackClockMs() - 200) {
                        queuedAudio -= sounds.front().frames.size() - soundOffset;
                        sounds.pop_front();
                        soundOffset = 0;
                    }
                    audioFallback = false;
                    audioFallback_.store(false);
                    log("tv: the game is taking sound again; sound rejoins the picture");
                } else if (audioFallback && audioClockMs() >= fallbackClockMs() - 100) {
                    audioFallback = false;
                    audioFallback_.store(false);
                }
            } else if (!audioFallback && nowMs() - audioMovedMs > audioStallMs) {
                audioFallback = true;
                audioFallback_.store(true);
                fallbackBaseMs = std::max({audioClockMs(), floorMs, positionMs_.load()});
                fallbackStartMs = nowMs();
                log("tv: the game is not taking sound; the wall clock paces the picture");
            }
        }

        /* Decode ahead, within bounds. Bounded by how far ahead of the clock decoding has
         * got, not by either queue alone: a full picture queue must not starve the sound
         * (that was a stall: pictures filled, sound never decoded, clock never moved), and
         * sound nobody takes must not starve the pictures. What does not fit is dropped. */
        bool progressed = false;
        /* frames.empty() as a decode reason is for pictures only: a sound-only file has
         * no frames ever, so that clause decoded it whole and dropped every sound past
         * the one-second queue. Its bound is decodedThroughMs and the sound queue. */
        while (!ended && !session->control->stopped() && current() && seekToMs_.load() < 0 &&
               (decodedThroughMs < clockMs() + decodeAheadMs ||
                (info.hasAudio && !hasBase && sounds.empty()) || (info.hasVideo && frames.empty())) &&
               ((info.hasVideo && frames.size() < mostQueuedFrames) || queuedAudio < mostQueuedAudio ||
                (info.hasAudio && !hasBase && sounds.empty()))) {
            TvFrame frame;
            TvAudio sound;
            switch (decoder->next(frame, sound)) {
            case TvDecoder::Next::Frame:
                framesDecoded_.fetch_add(1);
                decodedThroughMs = std::max(decodedThroughMs, frame.ptsMs);
                if (frame.ptsMs >= floorMs && frames.size() < mostQueuedFrames) {
                    frames.push_back(std::move(frame));
                }
                progressed = true;
                break;
            case TvDecoder::Next::Audio: {
                const int32_t soundMs = static_cast<int32_t>(sound.frames.size() * 1000 / MusicBox::rate);
                decodedThroughMs = std::max(decodedThroughMs, sound.ptsMs + soundMs);
                if (sound.ptsMs + soundMs > floorMs && queuedAudio < mostQueuedAudio &&
                    !(audioFallback && sound.ptsMs + soundMs < clockMs() - 200)) {
                    if (sound.ptsMs < floorMs) { /* the part before the seek is not heard */
                        const size_t skip =
                            std::min(sound.frames.size(),
                                     static_cast<size_t>((floorMs - sound.ptsMs) * MusicBox::rate / 1000));
                        sound.frames.erase(sound.frames.begin(),
                                           sound.frames.begin() + static_cast<std::ptrdiff_t>(skip));
                        sound.ptsMs = floorMs;
                    }
                    queuedAudio += sound.frames.size();
                    sounds.push_back(std::move(sound));
                }
                progressed = true;
                break;
            }
            case TvDecoder::Next::Ended:
                ended = true;
                progressed = true;
                break;
            case TvDecoder::Next::Failed:
                sayState(TvBox::PlayState::Error, decoder->lastError());
                log("tv: decoding ", title, " stopped (e=", static_cast<int32_t>(decoder->lastError()), ")");
                return;
            }
            if (paused && !frames.empty()) {
                break; /* one picture to show while paused is enough */
            }
        }

        if (!paused) {
            if (audioFallback) { /* sound from before the picture's place is not heard late */
                while (!sounds.empty() &&
                       sounds.front().ptsMs +
                               static_cast<int32_t>(sounds.front().frames.size() * 1000 / MusicBox::rate) <
                           clockMs() - 200) {
                    queuedAudio -= sounds.front().frames.size() - soundOffset;
                    sounds.pop_front();
                    soundOffset = 0;
                }
            }
            /* Sound into the ring, as far as it fits. The first piece sets the clock. */
            while (!sounds.empty() && sink_.ringRoom() > 0) {
                TvAudio &sound = sounds.front();
                const size_t left = sound.frames.size() - soundOffset;
                const size_t room = sink_.ringRoom();
                const size_t take = std::min(left, room);
                if (!hasBase) {
                    basePtsMs = sound.ptsMs + static_cast<int32_t>(soundOffset * 1000 / MusicBox::rate);
                    baseFrame = sink_.framesRead() + (MusicBox::ringSize - sink_.ringRoom());
                    hasBase = true;
                }
                if (!current() || !sink_.writeRing(sound.frames.data() + soundOffset, take)) {
                    break;
                }
                soundOffset += take;
                queuedAudio -= take;
                audioQueued_.fetch_add(static_cast<uint32_t>(take));
                progressed = true;
                if (soundOffset < sound.frames.size()) {
                    break;
                }
                sounds.pop_front();
                soundOffset = 0;
            }
        }

        /* The newest picture whose time has come; older ones are dropped, not shown late. */
        const int32_t clock = clockMs();
        clockMs_.store(clock);
        positionMs_.store(std::clamp(clock, 0, durationMs_.load() > 0 ? durationMs_.load() : clock));
        if (!frames.empty() && (paused || frames.front().ptsMs <= clock + frameEarlyMs)) {
            size_t due = 0;
            while (due + 1 < frames.size() && frames[due + 1].ptsMs <= clock + frameEarlyMs) {
                due++;
            }
            if (paused || frames[due].ptsMs >= clock - frameLateMs || due + 1 == frames.size()) {
                if (current() && sink_.publishFrame(frames[due])) {
                    framesPresented_.fetch_add(1);
                }
                progressed = true;
            }
            frames.erase(frames.begin(), frames.begin() + static_cast<std::ptrdiff_t>(due + 1));
        }

        if (ended && frames.empty() && sounds.empty()) {
            const bool ringDrained = !info.hasAudio || sink_.ringRoom() >= MusicBox::ringSize ||
                                     (audioFallback && durationMs_.load() > 0 && clock >= durationMs_.load());
            if (ringDrained && !paused) {
                if (repeat_.load() && !live) {
                    if (!goTo(0)) {
                        sayState(TvBox::PlayState::Error, TvBox::PlayError::DecodeFailed);
                        return;
                    }
                    continue;
                }
                positionMs_.store(durationMs_.load());
                sayState(TvBox::PlayState::Ended);
                log("tv: ", title, " ended");
                return;
            }
        }

        if (!progressed) {
            usleep(3000);
        }
    }
    sayState(TvBox::PlayState::Idle);
}

} // namespace ol::loader
