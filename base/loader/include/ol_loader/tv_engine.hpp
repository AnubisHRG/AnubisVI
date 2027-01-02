#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/music_box.hpp"
#include "ol_loader/tv_http.hpp"
#include "core/tv_box.hpp"

namespace ol::loader {

/* One decoded picture, ready for the television: 640 by 360, blue, green, red, opacity. */
struct TvFrame {
    int32_t ptsMs = 0;
    std::vector<uint8_t> pixels;
};

/* One piece of decoded sound: stereo at 48 kHz, as the ring takes it. */
struct TvAudio {
    int32_t ptsMs = 0;
    std::vector<SoundFrame> frames;
};

struct TvMediaInfo {
    int32_t width = 0;
    int32_t height = 0;
    int32_t durationMs = 0;
    bool hasVideo = true;  /* false for a sound-only file (WAV/FLAC/MP3/M4A): the still
                            * picture stays on the TV and the sound clock paces it */
    bool hasAudio = false;
    bool live = false; /* a channel: no duration, no seeking, no repeat */
};

/*
 * A movie opened for decoding. The FFmpeg decoder is one of these; the tests use a fake, so the
 * playing, pausing, seeking and repeating can be tried without a movie or a console. `next`
 * gives whichever of a picture or a piece of sound comes first, in the order they belong.
 */
class TvDecoder {
  public:
    enum class Next : uint8_t { Frame, Audio, Ended, Failed };

    virtual ~TvDecoder() = default;

    /* Opens the file. On failure `error` says why, in the words the Status rows show. */
    virtual bool open(const std::string &path, TvMediaInfo &info, TvBox::PlayError &error) = 0;
    virtual Next next(TvFrame &frame, TvAudio &audio) = 0;
    virtual bool seek(int32_t positionMs) = 0;
    /* A channel's fetch can block; the engine lends its stopping flag so stop, switching
     * channel and handover interrupt it instead of waiting out a network timeout. */
    virtual void setNetControl(TvNetControl *) {}
    /* A channel says when it is fetching with nothing to show (Buffering) and when it has
     * picture again, so the rows do not claim Playing through a stall. */
    virtual void setBuffering(std::function<void(bool)>) {}
    /* A channel's fetch, for the Status rows. Zero for a movie. */
    [[nodiscard]] virtual uint32_t segmentsFetched() const { return 0; }
    [[nodiscard]] virtual uint32_t kilobytesFetched() const { return 0; }
    [[nodiscard]] virtual int32_t bufferMs() const { return 0; }
    /* Why next() said Failed, when it knows better than DecodeFailed: a channel that went
     * offline says Offline, so the rows do not blame the decoder for the network. */
    [[nodiscard]] virtual TvBox::PlayError lastError() const { return TvBox::PlayError::DecodeFailed; }
};

/* The decoder this build has: FFmpeg when it was built in, else one that answers NoEngine. */
std::unique_ptr<TvDecoder> makeTvDecoder();
bool hasTvEngine();

/*
 * Plays one movie on the loader's one worker thread, so decoding never stalls the serve loop,
 * the music or the API. The thread is started with pthread_create and its failure is an answer
 * (Unsupported, e=2), not a crash: this is the loader's first thread, and it must be able to
 * say no. Everything that can block — opening, decoding, scaling — happens on that thread;
 * the serve loop only forwards commands and publishes what the thread leaves behind.
 *
 * Sound is the clock. Decoded sound is written into the MusicBox ring a little ahead, and a
 * picture is published when the sound the game has actually taken (framesRead) reaches it;
 * a picture that is late is dropped, one that is early waits. Pausing freezes framesRead in
 * the core, so the position freezes exactly. A movie with no sound is paced by the clock.
 *
 * The game only takes sound while the hidden station is actually being heard; on foot, before
 * a radio has played, it may never take any, and a clock that only waits for it freezes the
 * movie on its first picture. So if framesRead has not moved for a while while playing, the
 * wall clock takes over pacing (audioFallback in the diagnostics) and stale sound is dropped
 * instead of blocking decoding; if the game starts taking sound again, the ring is reset and
 * sound rejoins at the picture's place. Decoding is bounded by how far ahead of the clock it
 * has got, never by one queue alone, so a full picture queue cannot starve the sound.
 */
class TvEngine {
  public:
    struct Sink {
        /* Publishes a frame; false when it could not be shown (the copy before it is still
         * being made), and the frame is dropped rather than shown late. */
        std::function<bool(const TvFrame &)> publishFrame;
        /* How much room the ring has, and writing into it. The engine owns the ring while it
         * plays; `resetRing` drops what is buffered, as at a seek. */
        std::function<uint32_t()> ringRoom;
        std::function<bool(const SoundFrame *, size_t)> writeRing;
        std::function<void()> resetRing;
        std::function<uint32_t()> framesRead;
    };

    using DecoderFactory = std::function<std::unique_ptr<TvDecoder>()>;

    explicit TvEngine(Sink sink, DecoderFactory makeDecoder = makeTvDecoder);
    ~TvEngine();
    TvEngine(const TvEngine &) = delete;
    TvEngine &operator=(const TvEngine &) = delete;

    /* Starts a movie file, or a channel address when `live`, stopping any that is playing.
     * False, with the state saying why, when the worker thread could not be started. */
    bool start(std::string path, std::string title, bool live = false);
    void pause(bool paused);
    void seekBy(int32_t seconds);
    void setRepeat(bool repeat);
    void stop(); /* interrupts the worker and returns at once; never joins it here */
    void tick(); /* serve loop: reap finished workers, watchdog a stuck Opening */

    [[nodiscard]] bool isActive() const; /* opening, playing or paused */
    [[nodiscard]] TvBox::PlayState state() const { return state_.load(); }
    [[nodiscard]] TvBox::PlayError error() const { return error_.load(); }
    [[nodiscard]] int32_t positionMs() const { return positionMs_.load(); }
    [[nodiscard]] int32_t durationMs() const { return durationMs_.load(); }
    [[nodiscard]] int32_t width() const { return width_.load(); }
    [[nodiscard]] int32_t height() const { return height_.load(); }
    [[nodiscard]] bool repeat() const { return repeat_.load(); }
    /* Where playing has got to, for the Status rows. */
    [[nodiscard]] uint32_t framesDecoded() const { return framesDecoded_.load(); }
    [[nodiscard]] uint32_t framesPresented() const { return framesPresented_.load(); }
    [[nodiscard]] uint32_t audioQueued() const { return audioQueued_.load(); }
    [[nodiscard]] uint32_t audioRead() const { return audioRead_.load(); }
    [[nodiscard]] int32_t clockMs() const { return clockMs_.load(); }
    [[nodiscard]] bool audioFallback() const { return audioFallback_.load(); }
    [[nodiscard]] bool live() const { return live_.load(); }
    [[nodiscard]] uint32_t segmentsFetched() const;
    [[nodiscard]] uint32_t kilobytesFetched() const;
    [[nodiscard]] int32_t bufferMs() const { return bufferMs_.load(); }
    /* A snapshot: the worker publishes at frame rate while start() replaces the title,
     * and reading the string itself raced that assignment (freed buffer, long scan,
     * frozen diag). Copying under the lock is the whole fix. */
    [[nodiscard]] std::string title() const {
        std::lock_guard lock(titleMutex_);
        return title_;
    }
    [[nodiscard]] uint32_t fetchCount() const;
    [[nodiscard]] uint32_t retiringCount() const { return static_cast<uint32_t>(retiring_.size()); }
    /* The fetch stage for the Status rows, live during Opening. */
    [[nodiscard]] uint32_t netStage() const;
    [[nodiscard]] uint32_t netStageSeconds() const;
    [[nodiscard]] uint32_t netAttempt() const;
    [[nodiscard]] uint32_t netRedirect() const;
    [[nodiscard]] int32_t netError() const;
    [[nodiscard]] uint32_t netBytes() const;

  private:
    struct Session;
    void run(std::shared_ptr<Session> session, std::string path, std::string title, bool live);
    void setState(TvBox::PlayState state, TvBox::PlayError error = TvBox::PlayError::None);
    void retireCurrent(); /* interrupt + park the worker; tick() joins it when done */

    Sink sink_;
    DecoderFactory makeDecoder_;
    mutable std::mutex titleMutex_;
    std::string title_;
    std::atomic<uint64_t> generation_{0}; /* bumped every start/stop; stale workers check it */
    std::atomic<int64_t> openingSinceMs_{0};

    std::atomic<TvBox::PlayState> state_{TvBox::PlayState::Idle};
    std::atomic<TvBox::PlayError> error_{TvBox::PlayError::None};
    std::atomic<int32_t> positionMs_{0};
    std::atomic<int32_t> durationMs_{0};
    std::atomic<int32_t> width_{0};
    std::atomic<int32_t> height_{0};
    std::atomic<bool> repeat_{false};
    std::atomic<bool> paused_{false};
    std::atomic<uint32_t> framesDecoded_{0};
    std::atomic<uint32_t> framesPresented_{0};
    std::atomic<uint32_t> audioQueued_{0};
    std::atomic<uint32_t> audioRead_{0};
    std::atomic<int32_t> clockMs_{0};
    std::atomic<bool> audioFallback_{false};
    std::atomic<bool> live_{false};
    std::atomic<uint32_t> segmentsFetched_{0};
    std::atomic<uint32_t> kilobytesFetched_{0};
    std::atomic<int32_t> bufferMs_{0};
    std::atomic<bool> buffering_{false};
    std::atomic<int32_t> seekToMs_{-1}; /* a place to go to, or -1 */

    /* One worker per start, each with its own net control. Stop interrupts and parks the
     * session instead of joining it: a worker stuck in DNS/TLS/a drip used to wedge the
     * serve loop in pthread_join, taking stop, switch and the next movie with it. */
    std::shared_ptr<Session> current_;
    std::vector<std::shared_ptr<Session>> retiring_;
    std::shared_ptr<TvNetControl> lastControl_; /* diag survives the session */
};

} // namespace ol::loader
