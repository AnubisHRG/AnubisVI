#include "check.hpp"
#include "wave_file.hpp"

#include "core/tv_box.hpp"
#include "ol_loader/music_player.hpp"

#include <memory>

using namespace ol;
using namespace ol::loader;

namespace {

/* What the core does. */
struct Listener {
    std::unique_ptr<MusicBox> box = std::make_unique<MusicBox>();
    uint32_t requests = 0;

    [[nodiscard]] uint64_t address() const { return reinterpret_cast<uint64_t>(box.get()); }

    void ask(uint32_t song) { box->wanted.song = (++requests << 16U) | song; }

    std::vector<int16_t> hear() {
        std::vector<int16_t> heard;
        for (; box->wanted.framesRead != box->framesWritten; box->wanted.framesRead++) {
            heard.push_back(box->ring[box->wanted.framesRead % MusicBox::ringSize].left);
        }
        return heard;
    }
};

std::vector<int16_t> steady(int16_t sample, size_t frames) {
    return std::vector<int16_t>(frames * 2, sample);
}

} // namespace

TEST(namesTheSongsForTheCore) {
    const SongFolder folder;
    const std::string longName(62, 'x');
    folder.write("One.wav", "");
    folder.write(longName + "\xc3\xa9t\xc3\xa9.wav", "");
    const Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    player.poll();
    CHECK_EQUAL(listener.box->songCount, 2U);
    CHECK_EQUAL(listener.box->names[0], "One");
    CHECK_EQUAL(listener.box->names[1], longName);

    folder.write("Another.wav", "");
    player.poll();
    CHECK_EQUAL(listener.box->songCount, 2U);
    listener.box->wanted.list++;
    player.poll();
    CHECK_EQUAL(listener.box->songCount, 3U);
    CHECK_EQUAL(listener.box->list, listener.box->wanted.list);
}

TEST(tellsTheCoreWhatTheFilesSayAboutThemselves) {
    const auto frame = [](const std::string &name, const std::string &text) {
        const std::string content = '\3' + text;
        return name + std::string(3, '\0') + static_cast<char>(content.size()) + std::string(2, '\0') + content;
    };
    const std::string frames = frame("TIT2", std::string(62, 'x') + "\u00e9") + frame("TPE1", "The Band");
    const SongFolder folder;
    folder.write("a.mp3", "ID3\x04" + std::string(5, '\0') + static_cast<char>(frames.size()) + frames);
    folder.write("b.mp3", "");
    const Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    player.poll();
    CHECK_EQUAL(listener.box->names[0], "a");
    CHECK_EQUAL(listener.box->tags[0].title, std::string(62, 'x'));
    CHECK_EQUAL(listener.box->tags[0].artist, "The Band");
    CHECK_EQUAL(listener.box->tags[1].title, "");
    CHECK_EQUAL(listener.box->tags[1].artist, "");
}

TEST(playsASongToItsEnd) {
    const SongFolder folder;
    const size_t length = (MusicBox::ringSize * 5) / 2;
    folder.write("a.wav", {}, steady(1000, length));
    Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    listener.ask(1);
    player.poll();
    CHECK(player.isPlaying());
    CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);
    CHECK_EQUAL(listener.box->framesWritten, uint32_t{MusicBox::ringSize});

    std::vector<int16_t> heard;
    while (player.isPlaying()) {
        for (const int16_t sample : listener.hear()) {
            heard.push_back(sample);
        }
        player.poll();
    }
    for (const int16_t sample : listener.hear()) {
        heard.push_back(sample);
    }
    CHECK_EQUAL(heard.size(), length);
    CHECK_EQUAL(heard.front(), 1000);
    CHECK_EQUAL(heard.back(), 1000);
    CHECK(listener.box->answer.state == MusicBox::SongState::Ended);
}

TEST(startsTheNextSongWithoutAGap) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, 100));
    folder.write("b.wav", {}, steady(2000, 100));
    Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    listener.ask(1);
    player.poll();
    listener.ask(2);
    player.poll();
    CHECK_EQUAL(listener.box->answer.songStart, 100U);
    const std::vector<int16_t> heard = listener.hear();
    CHECK_EQUAL(heard.size(), 200U);
    CHECK_EQUAL(heard[99], 1000);
    CHECK_EQUAL(heard[100], 2000);
}

TEST(dropsTheRestOfASongThatIsSkipped) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, size_t{MusicBox::ringSize} * 2));
    folder.write("b.wav", {}, steady(2000, 100));
    Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    listener.ask(1);
    player.poll();
    listener.box->wanted.framesRead = 500;
    listener.ask(2);
    player.poll();
    CHECK_EQUAL(listener.box->answer.songStart, 500U);
    const std::vector<int16_t> heard = listener.hear();
    CHECK_EQUAL(heard.size(), 100U);
    CHECK_EQUAL(heard[0], 2000);
}

TEST(stopsAndSaysWhatDoesNotWork) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, size_t{MusicBox::ringSize} * 2));
    folder.write("bad.wav", "nothing");
    Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    listener.ask(1);
    player.poll();
    listener.ask(0);
    player.poll();
    CHECK(!player.isPlaying());
    CHECK(listener.hear().empty());

    for (const uint32_t song : {2U, 3U}) {
        listener.ask(song);
        player.poll();
        CHECK(listener.box->answer.state == MusicBox::SongState::Failed);
        CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);
    }
}

TEST(sameStemSongsKeepTheirEndings) {
    const SongFolder folder;
    folder.write("anubis-test.wav", {}, steady(1000, 100));
    folder.write("anubis-test.flac", "nothing");
    folder.write("Other.mp3", "nothing");
    const Listener listener;
    MusicPlayer player(Process(1), listener.address(), folder.path());
    player.poll();
    CHECK_EQUAL(listener.box->songCount, 3U);
    CHECK_EQUAL(listener.box->names[0], "anubis-test.flac");
    CHECK_EQUAL(listener.box->names[1], "anubis-test.wav");
    CHECK_EQUAL(listener.box->names[2], "Other");
}

TEST(aStaleTelevisionClaimDoesNotSilenceSongsForever) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, size_t{MusicBox::ringSize} * 2));
    Listener listener;
    auto tv = std::make_unique<TvBox>();
    tv->play.state = static_cast<uint32_t>(TvBox::PlayState::Playing);
    MusicPlayer player(Process(1), listener.address(), folder.path(),
                       reinterpret_cast<uint64_t>(tv.get()));
    listener.ask(1);
    player.poll();
    CHECK(listener.box->answer.song != listener.box->wanted.song); /* the movie owns the ring */
    for (int i = 0; i < 500 && !player.isPlaying(); i++) {
        player.poll();
    }
    CHECK(player.isPlaying());
    CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);
    CHECK(listener.box->answer.state == MusicBox::SongState::Playing);
}

TEST(scansStationsAndSongsWhileTheTelevisionOwnsTheRing) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, size_t{MusicBox::ringSize} * 2));
    Listener listener;
    auto tv = std::make_unique<TvBox>();
    tv->play.state = static_cast<uint32_t>(TvBox::PlayState::Playing);
    MusicPlayer player(Process(1), listener.address(), folder.path(),
                       reinterpret_cast<uint64_t>(tv.get()));
    listener.ask(1);
    player.poll(); /* one poll inside the gate: the lists are read, the song waits */
    CHECK_EQUAL(listener.box->stations.count, 1U);
    CHECK_EQUAL(listener.box->songCount, 1U);
    CHECK_EQUAL(listener.box->names[0], "a");
    CHECK_EQUAL(listener.box->list, listener.box->wanted.list);
    CHECK(listener.box->answer.song != listener.box->wanted.song);
    CHECK(!player.isPlaying());
    CHECK_EQUAL(listener.box->framesWritten, 0U);

    tv->play.state = static_cast<uint32_t>(TvBox::PlayState::Idle);
    player.poll(); /* the television gave the ring back; the song starts at once */
    CHECK(player.isPlaying());
    CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);
    CHECK(listener.box->answer.state == MusicBox::SongState::Playing);
}

TEST(radioToTelevisionAndBackToRadio) {
    const SongFolder folder;
    folder.write("a.wav", {}, steady(1000, size_t{MusicBox::ringSize} * 4));
    Listener listener;
    auto tv = std::make_unique<TvBox>();
    MusicPlayer player(Process(1), listener.address(), folder.path(),
                       reinterpret_cast<uint64_t>(tv.get()));
    listener.ask(1);
    player.poll();
    CHECK(player.isPlaying());
    const uint32_t written = listener.box->framesWritten;
    CHECK(written > 0);

    /* A movie takes the ring: the core stops the song, a new song appears in the folder.
     * The scan still happens in that one gated poll; starting and filling wait. */
    folder.write("b.wav", {}, steady(2000, size_t{MusicBox::ringSize} * 2));
    listener.box->wanted.list++;
    listener.box->wanted.framesRead = written; /* the movie's sound is taken from here */
    tv->play.state = static_cast<uint32_t>(TvBox::PlayState::Playing);
    listener.ask(0);
    player.poll();
    CHECK_EQUAL(listener.box->songCount, 2U);
    CHECK_EQUAL(listener.box->list, listener.box->wanted.list);
    CHECK(listener.box->answer.song != listener.box->wanted.song); /* the stop waits too */
    CHECK_EQUAL(listener.box->framesWritten, written);             /* and nothing fills */

    tv->play.state = static_cast<uint32_t>(TvBox::PlayState::Idle);
    player.poll();
    CHECK(!player.isPlaying());
    CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);

    listener.ask(2); /* back to the radio, with the song the scan found during the movie */
    player.poll();
    CHECK(player.isPlaying());
    CHECK_EQUAL(listener.box->answer.song, listener.box->wanted.song);
    CHECK(listener.box->answer.state == MusicBox::SongState::Playing);
    CHECK_EQUAL(listener.hear().size(), size_t{MusicBox::ringSize});
}
