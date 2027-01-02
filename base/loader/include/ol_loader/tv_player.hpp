#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "core/tv_box.hpp"
#include "ol_loader/process.hpp"
#include "ol_loader/tv_engine.hpp"
#include "ol_loader/tv_playlist.hpp"

namespace ol::loader {

/*
 * The channels and movies of the tv folder, and playing a movie on the television.
 *
 * Playlists (.m3u/.m3u8) in the tv folder give channels; .mp4/.mkv/.mov/.m4v movies and
 * .wav/.flac/.mp3/.m4a/.ogg/.opus sound files in tv/movies give the movie list.
 * Both are listed in the TvBox for the menu, channels first with their groups. A movie plays
 * through TvEngine on its worker thread: frames are published into the double buffer, sound
 * into the MusicBox ring, which the movie owns while it plays — MusicPlayer stands aside, and
 * playing a song stops the movie (the core asks, this enforces). A channel streams over
 * HTTPS (HLS) through the same engine and decoder, buffering a few segments ahead.
 */
class TvPlayer {
  public:
    TvPlayer(const Process &process, uint64_t tvBox, uint64_t musicBox, std::string folder);
    ~TvPlayer();
    TvPlayer(const TvPlayer &) = delete;
    TvPlayer &operator=(const TvPlayer &) = delete;

    /* Call every serve step while playing, and at the poll cadence otherwise. */
    void poll();
    [[nodiscard]] bool isPlaying() const { return engine_.isActive(); }

    /* Stops playing and waits for the worker: at handover and when the game closes. */
    void stop();

  private:
    struct Listed {
        TvBox::Kind kind;
        std::string name;
        std::string group;
        std::string path; /* a movie's file; empty for a channel */
        std::string url;  /* a channel's address; empty for a movie */
    };

    void readList(uint32_t number);
    void takeCommand(uint32_t word, int32_t arg);
    void publishPlay(bool force);
    void publishPlayLocked(bool force); /* publishMutex_ held */
    bool publishFrame(const TvFrame &frame);
    template <typename T> [[nodiscard]] bool writeTv(size_t place, const T &value) const;
    template <typename T> [[nodiscard]] bool writeMusic(size_t place, const T &value) const;

    Process process_;
    uint64_t tvBox_;
    uint64_t musicBox_;
    std::string folder_;
    std::vector<Listed> entries_;
    TvEngine engine_;
    uint32_t listSeen_ = 0;
    bool hasList_ = false;
    uint32_t commandSeen_ = 0;
    int32_t entryNow_ = -1;
    uint32_t frameSeq_ = 0;
    std::atomic<uint32_t> frameAcked_{0}; /* the last frame the core said it copied, for Status */
    uint32_t frameBuffer_ = 0;
    int32_t framePtsMs_ = 0;
    uint32_t framesWritten_ = 0; /* into the MusicBox ring, while the movie owns it */
    TvBox::Play published_ = {};
    bool hasPublished_ = false;
    /* An answer the engine did not give: a channel, or an entry that is not there. */
    bool hasOverride_ = false;
    TvBox::PlayState overrideState_ = TvBox::PlayState::Idle;
    TvBox::PlayError overrideError_ = TvBox::PlayError::None;
    std::string overrideTitle_;
    std::mutex publishMutex_; /* the worker publishes frames; the serve loop publishes the rest */
};

} // namespace ol::loader
