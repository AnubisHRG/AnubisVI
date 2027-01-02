#include "check.hpp"
#include "wave_file.hpp"

#include "core/music_box.hpp"
#include "ol_loader/tv_engine.hpp"
#include "ol_loader/tv_player.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace ol;
using namespace ol::loader;

namespace {

bool waitFor(const std::function<bool()> &ready) {
    for (int32_t at = 0; at < 500; at++) {
        if (ready()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return ready();
}

/* A movie that is not a movie: a picture and a piece of sound every 100 ms of its own time. */
struct FakeDecoder final : TvDecoder {
    int32_t durationMs = 2000;
    int32_t atMs = 0;
    bool sound = true;
    bool picture = true; /* false: a WAV/FLAC-style sound-only file */
    bool fails = false;
    int32_t videoFirst = 0; /* pictures before the first sound, as a chunked MP4 may give */
    int32_t nextCalls = 0;

    bool open(const std::string &, TvMediaInfo &info, TvBox::PlayError &error) override {
        if (fails) {
            error = TvBox::PlayError::OpenFailed;
            return false;
        }
        info = {.width = picture ? 1280 : 0,
                .height = picture ? 720 : 0,
                .durationMs = durationMs,
                .hasVideo = picture,
                .hasAudio = sound};
        return true;
    }

    Next next(TvFrame &frame, TvAudio &audio) override {
        nextCalls++;
        if (atMs >= durationMs) {
            return Next::Ended;
        }
        if (!picture) {
            audio.ptsMs = atMs;
            audio.frames.assign(4800, SoundFrame{100, -100});
            atMs += 100;
            return Next::Audio;
        }
        if (videoFirst > 0) {
            videoFirst--;
            frame.ptsMs = atMs;
            frame.pixels.assign(size_t{TvBox::width} * TvBox::height * TvBox::pixelSize, 7);
            atMs += 100;
            return Next::Frame;
        }
        if (sound && (atMs / 100) % 2 == 1) {
            audio.ptsMs = atMs;
            audio.frames.assign(4800, SoundFrame{100, -100});
            atMs += 100;
            return Next::Audio;
        }
        frame.ptsMs = atMs;
        frame.pixels.assign(size_t{TvBox::width} * TvBox::height * TvBox::pixelSize, 7);
        atMs += 100;
        return Next::Frame;
    }

    bool seek(int32_t positionMs) override {
        atMs = positionMs;
        return true;
    }
};

struct Harness {
    std::mutex lock;
    std::vector<int32_t> shown;
    std::atomic<uint32_t> framesRead{0};
    std::atomic<uint32_t> framesWritten{0};
    bool refuseFrames = false;

    TvEngine::Sink sink() {
        return {
            .publishFrame =
                [this](const TvFrame &frame) {
                    std::lock_guard held(lock);
                    if (refuseFrames) {
                        return false;
                    }
                    shown.push_back(frame.ptsMs);
                    return true;
                },
            .ringRoom =
                [this]() {
                    const auto used = static_cast<int32_t>(framesWritten.load() - framesRead.load());
                    return static_cast<uint32_t>(std::clamp<int32_t>(
                        static_cast<int32_t>(MusicBox::ringSize) - used, 0, static_cast<int32_t>(MusicBox::ringSize)));
                },
            .writeRing =
                [this](const SoundFrame *, size_t count) {
                    framesWritten.fetch_add(static_cast<uint32_t>(count));
                    return true;
                },
            .resetRing = [this]() { framesWritten.store(framesRead.load()); },
            .framesRead = [this]() { return framesRead.load(); },
        };
    }

    /* The game taking sound, which is what moves the movie. */
    void takeSound(int32_t ms) {
        framesRead.fetch_add(static_cast<uint32_t>(ms * MusicBox::rate / 1000));
    }

    size_t shownCount() {
        std::lock_guard held(lock);
        return shown.size();
    }
};

TvEngine::DecoderFactory fakeFactory(int32_t durationMs = 2000) {
    return [durationMs]() {
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->durationMs = durationMs;
        return decoder;
    };
}

} // namespace

TEST(moviePlaysToTheEndOnTheSoundClock) {
    Harness harness;
    TvEngine engine(harness.sink(), fakeFactory());
    CHECK(engine.start("movie.mp4", "Movie"));
    CHECK(waitFor([&] { return harness.shownCount() >= 1; }));
    CHECK_EQUAL(engine.width(), 1280);
    /* Without the game taking sound, the position does not run away. */
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(engine.positionMs() < 300);
    for (int32_t at = 0; at < 40 && engine.state() != TvBox::PlayState::Ended; at++) {
        harness.takeSound(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Ended; }));
    CHECK_EQUAL(engine.positionMs(), 2000);
    CHECK(harness.shownCount() >= 5);
}

TEST(soundOnlyFilePlaysOnTheSoundClock) {
    /* WAV/FLAC: no pictures ever. The decode gate must not decode the file whole and
     * drop its sound, the still picture stays, and pause/seek work on the sound clock. */
    Harness harness;
    TvEngine engine(harness.sink(), [] {
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->durationMs = 60000;
        decoder->picture = false;
        return decoder;
    });
    CHECK(engine.start("song.flac", "Song"));
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Playing && engine.audioQueued() > 0; }));
    CHECK_EQUAL(engine.width(), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(engine.state() == TvBox::PlayState::Playing); /* not decoded whole to Ended */
    CHECK(engine.positionMs() < 300);
    CHECK_EQUAL(harness.shownCount(), size_t{0});
    for (int32_t at = 0; at < 40 && engine.positionMs() < 1000; at++) {
        harness.takeSound(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine.positionMs() >= 1000);
    engine.pause(true);
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Paused; }));
    const int32_t frozen = engine.positionMs();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_EQUAL(engine.positionMs(), frozen);
    engine.seekBy(10);
    CHECK(waitFor([&] { return engine.positionMs() >= frozen + 9000; }));
    engine.stop();
    CHECK_EQUAL(engine.state(), TvBox::PlayState::Idle);
}

TEST(soundNeverTakenFallsBackToTheWallClock) {
    /* On foot the hidden station may never be heard: framesRead never moves. The movie must
     * not freeze on its first picture; the wall clock paces it instead. */
    Harness harness;
    TvEngine engine(harness.sink(), fakeFactory(60000));
    CHECK(engine.start("movie.mp4", "Movie"));
    CHECK(waitFor([&] { return harness.shownCount() >= 1; }));
    CHECK(waitFor([&] { return engine.audioFallback(); }));
    CHECK(waitFor([&] { return engine.positionMs() >= 1000; }));
    CHECK(harness.shownCount() >= 5);
    CHECK(engine.framesDecoded() >= harness.shownCount());
    CHECK(engine.framesPresented() >= 5);
    CHECK(engine.audioQueued() > 0);
    CHECK_EQUAL(engine.audioRead(), 0U);
    CHECK(engine.clockMs() >= 1000);
    engine.stop();
}

TEST(videoFirstBurstStillFindsTheSound) {
    /* Many pictures before the first sound must not fill the picture queue and stop decoding
     * before the sound is ever reached. */
    Harness harness;
    TvEngine engine(harness.sink(), [] {
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->durationMs = 60000;
        decoder->videoFirst = 30;
        return decoder;
    });
    CHECK(engine.start("movie.mp4", "Movie"));
    for (int32_t at = 0; at < 300 && engine.audioQueued() == 0; at++) {
        harness.takeSound(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine.audioQueued() > 0);
    CHECK(engine.positionMs() > 0);
    engine.stop();
}

TEST(framesRefusedDoNotStallTheSound) {
    /* The core still copying (ack behind) drops pictures; it must not stop the sound or the
     * clock. */
    Harness harness;
    harness.refuseFrames = true;
    TvEngine engine(harness.sink(), fakeFactory(60000));
    CHECK(engine.start("movie.mp4", "Movie"));
    for (int32_t at = 0; at < 100 && engine.positionMs() < 1000; at++) {
        harness.takeSound(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine.positionMs() >= 1000);
    CHECK(engine.audioQueued() > 0);
    CHECK_EQUAL(engine.framesPresented(), 0U);
    engine.stop();
}

TEST(pauseFreezesAndSeekMoves) {
    Harness harness;
    TvEngine engine(harness.sink(), fakeFactory(60000));
    CHECK(engine.start("movie.mp4", "Movie"));
    CHECK(waitFor([&] { return harness.shownCount() >= 1; }));
    harness.takeSound(500);
    CHECK(waitFor([&] { return engine.positionMs() >= 400; }));

    engine.pause(true);
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Paused; }));
    const int32_t frozen = engine.positionMs();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_EQUAL(engine.positionMs(), frozen);

    engine.seekBy(10);
    CHECK(waitFor([&] { return engine.positionMs() >= frozen + 9000; }));
    engine.seekBy(-20);
    CHECK(waitFor([&] { return engine.positionMs() < 1000; }));

    engine.pause(false);
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Playing; }));
    engine.stop();
    CHECK_EQUAL(engine.state(), TvBox::PlayState::Idle);
}

TEST(repeatStartsAgainAndStopCleansUp) {
    Harness harness;
    TvEngine engine(harness.sink(), fakeFactory(400));
    engine.setRepeat(true);
    CHECK(engine.start("movie.mp4", "Movie"));
    for (int32_t at = 0; at < 60; at++) {
        harness.takeSound(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    /* It ended and began again at least once: more pictures than one showing has. */
    CHECK(harness.shownCount() > 2);
    CHECK(engine.state() == TvBox::PlayState::Playing);
    engine.stop();
    CHECK_EQUAL(engine.state(), TvBox::PlayState::Idle);
}

TEST(aMovieThatCannotOpenSaysSo) {
    Harness harness;
    TvEngine engine(harness.sink(), [] {
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->fails = true;
        return decoder;
    });
    CHECK(engine.start("movie.mp4", "Movie"));
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Error; }));
    CHECK_EQUAL(engine.error(), TvBox::PlayError::OpenFailed);
}

/* The list and the commands, through the boxes as the core sees them. */
struct Player {
    SongFolder folder;
    std::unique_ptr<TvBox> tv = std::make_unique<TvBox>();
    std::unique_ptr<MusicBox> music = std::make_unique<MusicBox>();
    TvPlayer player{Process(1), reinterpret_cast<uint64_t>(tv.get()), reinterpret_cast<uint64_t>(music.get()),
                    folder.path()};
    uint32_t sequence = 0;

    void command(TvBox::Command what, uint32_t index = 0, int32_t arg = 0) {
        tv->wanted.arg = arg;
        tv->wanted.command = TvBox::commandWord(++sequence, index, what);
        player.poll();
    }
};

TEST(listsChannelsAndMovies) {
    Player player;
    player.folder.write("mine.m3u",
                        "#EXTM3U\n#EXTINF:-1 group-title=\"News\",Weazel\nhttps://example.invalid/w.m3u8\n");
    std::filesystem::create_directory(player.folder.path("movies"));
    player.folder.write("movies/Film One.mp4", "not really a movie");
    player.folder.write("movies/Film Two.mkv", "also not");
    player.folder.write("movies/Song.wav", "also not");
    player.folder.write("movies/Tune.flac", "also not");
    player.folder.write("movies/Track.mp3", "also not");
    player.folder.write("movies/Voice.m4a", "also not");
    player.folder.write("movies/notes.txt", "not a movie");
    player.player.poll();
    CHECK_EQUAL(player.tv->listCount, 7U);
    CHECK_EQUAL(std::string(player.tv->entries[0].name), "Weazel");
    CHECK_EQUAL(std::string(player.tv->entries[0].group), "News");
    CHECK_EQUAL(player.tv->entries[0].kind, static_cast<uint32_t>(TvBox::Kind::Channel));
    CHECK_EQUAL(std::string(player.tv->entries[1].name), "Film One");
    CHECK_EQUAL(player.tv->entries[1].kind, static_cast<uint32_t>(TvBox::Kind::Movie));
    CHECK_EQUAL(std::string(player.tv->entries[6].name), "Voice");

    /* Reloading after a change lists it. */
    player.folder.write("movies/Second.mp4", "also not");
    player.tv->wanted.list++;
    player.player.poll();
    CHECK_EQUAL(player.tv->listCount, 8U);
    CHECK_EQUAL(player.tv->listDone, player.tv->wanted.list);
}

TEST(aChannelWithoutTheDecoderAnswersUnsupported) {
    if (hasTvEngine()) {
        return; /* built with FFmpeg: the channel would be fetched instead */
    }
    Player player;
    player.folder.write("mine.m3u", "#EXTINF:-1,Weazel\nhttps://example.invalid/w.m3u8\n");
    player.player.poll();
    player.command(TvBox::Command::Play, 0);
    CHECK(waitFor([&] {
        player.player.poll();
        return player.tv->play.state == static_cast<uint32_t>(TvBox::PlayState::Unsupported);
    }));
    CHECK_EQUAL(player.tv->play.error, static_cast<uint32_t>(TvBox::PlayError::NoEngine));
    CHECK_EQUAL(std::string(player.tv->play.title), "Weazel");
}

TEST(aMovieWithoutTheDecoderAnswersUnsupported) {
    if (hasTvEngine()) {
        return; /* built with FFmpeg: a fake movie would open-fail instead, which is also honest */
    }
    Player player;
    std::filesystem::create_directory(player.folder.path("movies"));
    player.folder.write("movies/Film.mp4", "not really a movie");
    player.player.poll();
    player.command(TvBox::Command::Play, 0);
    CHECK(waitFor([&] {
        player.player.poll();
        return player.tv->play.state == static_cast<uint32_t>(TvBox::PlayState::Unsupported);
    }));
    CHECK_EQUAL(player.tv->play.error, static_cast<uint32_t>(TvBox::PlayError::NoEngine));
}

TEST(anEntryThatIsNotThereIsAnError) {
    Player player;
    player.player.poll();
    player.command(TvBox::Command::Play, 7);
    CHECK_EQUAL(player.tv->play.state, static_cast<uint32_t>(TvBox::PlayState::Error));
    CHECK_EQUAL(player.tv->play.error, static_cast<uint32_t>(TvBox::PlayError::NoSuchEntry));
}

namespace {
/* A channel whose open never answers until interrupted: Rotana Classic on the console. */
struct BlockingDecoder final : TvDecoder {
    TvNetControl *control = nullptr;
    void setNetControl(TvNetControl *given) override { control = given; }
    bool open(const std::string &, TvMediaInfo &, TvBox::PlayError &error) override {
        if (control != nullptr) {
            control->setStage(TvBox::NetStage::Dns);
        }
        for (int at = 0; at < 5000 && (control == nullptr || !control->stopped()); at++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        error = TvBox::PlayError::Offline;
        return false;
    }
    Next next(TvFrame &, TvAudio &) override { return Next::Failed; }
    bool seek(int32_t) override { return false; }
};
} // namespace

TEST(stopDuringOpeningDoesNotWedgeTheNextMovie) {
    Harness harness;
    std::atomic<int> made{0};
    TvEngine engine(harness.sink(), [&made]() -> std::unique_ptr<TvDecoder> {
        if (made.fetch_add(1) == 0) {
            return std::make_unique<BlockingDecoder>();
        }
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->durationMs = 2000;
        return decoder;
    });
    CHECK(engine.start("https://example.invalid/playlist.m3u8", "Stuck channel", true));
    CHECK(waitFor([&] { return engine.netStage() == static_cast<uint32_t>(TvBox::NetStage::Dns); }));
    const auto began = std::chrono::steady_clock::now();
    CHECK(engine.start("movie.mp4", "Movie")); /* switch: must not join the stuck worker */
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    CHECK(took.count() < 1000);
    CHECK(waitFor([&] { return harness.shownCount() >= 1; }));
    engine.tick();
    engine.stop();
    CHECK(engine.state() == TvBox::PlayState::Idle || engine.state() == TvBox::PlayState::Ended);
}

TEST(switchFromPlayingThroughStuckChannelToMovieDoesNotWedge) {
    /* Frank tv11: MovieSphere Playing -> iFilm Opening stuck -> MP4 would not start.
     * The retiring playing worker published while start() replaced the title, and tick
     * joined workers on the serve thread. Neither may block or corrupt the next start. */
    Harness harness;
    std::atomic<int> made{0};
    TvEngine engine(harness.sink(), [&made]() -> std::unique_ptr<TvDecoder> {
        const int which = made.fetch_add(1);
        if (which == 1) {
            return std::make_unique<BlockingDecoder>();
        }
        auto decoder = std::make_unique<FakeDecoder>();
        decoder->durationMs = which == 0 ? 60000 : 2000;
        return decoder;
    });
    CHECK(engine.start("https://example.invalid/a.m3u8", "Playing channel", true));
    CHECK(waitFor([&] { return engine.state() == TvBox::PlayState::Playing && harness.shownCount() >= 1; }));
    harness.takeSound(500);
    CHECK(engine.start("https://example.invalid/b.m3u8", "Stuck channel", true));
    CHECK(engine.title() == "Stuck channel");
    for (int at = 0; at < 20; at++) { /* serve loop keeps ticking while it is stuck */
        const auto began = std::chrono::steady_clock::now();
        engine.tick();
        const auto took =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
        CHECK(took.count() < 100);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const size_t before = harness.shownCount();
    const auto began = std::chrono::steady_clock::now();
    CHECK(engine.start("movie.mp4", "Movie"));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    CHECK(took.count() < 1000);
    CHECK(engine.title() == "Movie");
    harness.takeSound(500);
    CHECK(waitFor([&] { return harness.shownCount() > before; }));
    engine.tick();
    engine.stop();
}

TEST(sameStemMoviesKeepTheirEndings) {
    Player player;
    std::filesystem::create_directory(player.folder.path("movies"));
    player.folder.write("movies/anubis-test.mkv", "also not");
    player.folder.write("movies/anubis-test.wav", "also not");
    player.folder.write("movies/anubis-test.flac", "also not");
    player.folder.write("movies/Film.mp4", "also not");
    player.player.poll();
    CHECK_EQUAL(player.tv->listCount, 4U);
    CHECK_EQUAL(std::string(player.tv->entries[0].name), "anubis-test.flac");
    CHECK_EQUAL(std::string(player.tv->entries[1].name), "anubis-test.mkv");
    CHECK_EQUAL(std::string(player.tv->entries[2].name), "anubis-test.wav");
    CHECK_EQUAL(std::string(player.tv->entries[3].name), "Film");
}

TEST(listsAlbumFoldersUnderMovies) {
    Player player;
    std::filesystem::create_directories(player.folder.path("movies/Album/Disc"));
    std::filesystem::create_directories(player.folder.path("movies/Album/Disc/TooDeep"));
    player.folder.write("movies/Loose.m4a", "also not");
    player.folder.write("movies/Album/One.mp4", "also not");
    player.folder.write("movies/Album/Disc/Two.m4a", "also not");
    player.folder.write("movies/Album/Disc/TooDeep/Three.mp4", "also not");
    player.player.poll();
    CHECK_EQUAL(player.tv->listCount, 3U);
    CHECK_EQUAL(std::string(player.tv->entries[0].name), "Loose");
    CHECK_EQUAL(std::string(player.tv->entries[0].group), "");
    CHECK_EQUAL(std::string(player.tv->entries[1].name), "One");
    CHECK_EQUAL(std::string(player.tv->entries[1].group), "Album");
    CHECK_EQUAL(std::string(player.tv->entries[2].name), "Two");
    CHECK_EQUAL(std::string(player.tv->entries[2].group), "Album/Disc");
}
