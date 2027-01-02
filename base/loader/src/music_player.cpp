#include "ol_loader/music_player.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <sys/stat.h>

#include "ol/text.hpp"
#include "core/tv_box.hpp"
#include "ol_loader/log.hpp"
#include "ol_loader/song_tags.hpp"

namespace ol::loader {

namespace {

using Name = std::array<char, MusicBox::nameSize>;
static_assert(sizeof(MusicBox::names) == MusicBox::mostSongs * sizeof(Name));

/* The name of a file without its ending. A letter that does not fit whole is left out. */
Name nameOf(const std::string &file, bool withEnding = false) {
    const auto isInsideLetter = [](char byte) { return (static_cast<uint8_t>(byte) & 0xc0U) == 0x80; };
    Name name = {};
    size_t length = withEnding ? file.size() : file.rfind('.');
    if (length >= name.size()) {
        length = name.size() - 1;
        while (length > 0 && isInsideLetter(file[length])) {
            length--;
        }
    }
    std::copy_n(file.begin(), length, name.begin());
    return name;
}

/* What does not fit is left out. */
MusicBox::Tags tagsOf(const std::string &path) {
    const SongTags tags = readSongTags(path);
    MusicBox::Tags out = {};
    copyText(out.title, tags.title.c_str());
    copyText(out.artist, tags.artist.c_str());
    return out;
}

template <typename T> Bytes bytesOfAll(const std::vector<T> &values) {
    return {reinterpret_cast<const uint8_t *>(values.data()), values.size() * sizeof(T)};
}

} // namespace

MusicPlayer::MusicPlayer(const Process &process, uint64_t box, std::string folder, uint64_t tvBox)
    : process_(process), box_(box), stations_(process, box + offsetof(MusicBox, stations), std::move(folder)),
      tvBox_(tvBox) {
    folder_ = stations_.folderOf(0);
    mkdir(folder_.c_str(), 0777);
}

template <typename T> bool MusicPlayer::write(size_t place, const T &value) const {
    return process_.write(box_ + place, bytesOf(value));
}

void MusicPlayer::poll() {
    const auto wanted = process_.read<MusicBox::Wanted>(box_ + offsetof(MusicBox, wanted));
    if (!wanted) {
        return;
    }
    /* The stations and songs are read first, whatever the television is doing: reading
     * them takes nothing from the ring, and gating the scan on the movie left the radio
     * with no stations or songs at all after a movie (the gate below held every poll
     * while a song was asked for, so the lists were never read). */
    if (stationsRead_ != wanted->stations) {
        readStations(wanted->stations);
    }
    if (list_ != wanted->list && stationsRead_ == wanted->stations) {
        folder_ = stations_.folderOf(wanted->station);
        station_ = wanted->station;
        readFolder(wanted->list);
    }
    stations_.pollPictures();
    /* One ring, one owner: while a movie plays, its sound is in the ring and songs wait.
     * Only starting and filling a song are gated. The core stops the movie when a song is
     * chosen, and stops the song when a movie is. But a song asked for is proof the core
     * chose it and sent that stop: if the television still claims the ring seconds later,
     * its state is stale and must not silence songs forever (Time stayed "-" with the song
     * named). Buffering owns the ring too. */
    if (tvBox_ != 0) {
        const auto playState =
            process_.read<uint32_t>(tvBox_ + offsetof(TvBox, play) + offsetof(TvBox::Play, state)).value_or(0);
        const bool tvOwns = playState == static_cast<uint32_t>(TvBox::PlayState::Opening) ||
                            playState == static_cast<uint32_t>(TvBox::PlayState::Buffering) ||
                            playState == static_cast<uint32_t>(TvBox::PlayState::Playing) ||
                            playState == static_cast<uint32_t>(TvBox::PlayState::Paused);
        if (tvOwns && answer_.song != wanted->song) {
            if (++tvGatePolls_ < 400) { /* about two seconds of polls at the serve rate */
                return;
            }
            log("music: television still claims the ring; playing the song anyway");
        }
    }
    tvGatePolls_ = 0;
    if (answer_.song != wanted->song) {
        start(*wanted);
    }
    if (song_) {
        fill(wanted->framesRead);
    }
}

void MusicPlayer::readStations(uint32_t number) {
    if (stations_.read()) {
        stationsRead_ = number;
    }
}

void MusicPlayer::readFolder(uint32_t number) {
    files_ = stations_.isMusicFolder(station_) ? songsDirectlyIn(folder_) : songsIn(folder_);
    if (files_.size() > MusicBox::mostSongs) {
        log("music: only the first ", int{MusicBox::mostSongs}, " of ", files_.size(), " songs are used");
        files_.resize(MusicBox::mostSongs);
    }
    std::vector<Name> names(MusicBox::mostSongs);
    /* Same stem, different endings (anubis-test.wav + anubis-test.flac) would show as two
     * identical rows and look like one format is missing: those keep their ending. */
    for (size_t i = 0; i < files_.size(); i++) {
        const Name stem = nameOf(files_[i]);
        const bool twin = std::ranges::any_of(files_, [&](const std::string &other) {
            return &other != &files_[i] && nameOf(other) == stem;
        });
        names[i] = nameOf(files_[i], twin);
    }
    std::vector<MusicBox::Tags> tags(MusicBox::mostSongs);
    std::ranges::transform(files_, tags.begin(),
                           [this](const std::string &file) { return tagsOf(folder_ + "/" + file); });
    const auto count = static_cast<uint32_t>(files_.size());
    if (write(offsetof(MusicBox, songCount), uint32_t{0}) &&
        process_.write(box_ + offsetof(MusicBox, names), bytesOfAll(names)) &&
        process_.write(box_ + offsetof(MusicBox, tags), bytesOfAll(tags)) &&
        write(offsetof(MusicBox, songCount), count) && write(offsetof(MusicBox, list), number)) {
        log("music: ", count, " songs in ", folder_.c_str());
        list_ = number;
    }
}

void MusicPlayer::start(const MusicBox::Wanted &wanted) {
    const uint32_t place = wanted.song & 0xffffU;
    /* After a song that ended, the next one follows without a gap. In any other case the rest is dropped. */
    if (answer_.state != MusicBox::SongState::Ended || place == 0) {
        framesWritten_ = wanted.framesRead;
        static_cast<void>(write(offsetof(MusicBox, framesWritten), framesWritten_));
    }
    song_ = place > 0 && place <= files_.size() ? Song::open(folder_ + "/" + files_[place - 1]) : std::nullopt;
    if (place > 0 && !song_) {
        log("music: cannot play song ", place);
    }
    answer_ = {
        .songStart = framesWritten_,
        .songSeconds = song_ ? song_->seconds() : 0,
        .song = wanted.song,
    };
    tell(song_ || place == 0 ? MusicBox::SongState::Playing : MusicBox::SongState::Failed);
}

void MusicPlayer::fill(uint32_t framesRead) {
    auto ready = static_cast<int32_t>(framesWritten_ - framesRead);
    if (ready < 0) {
        framesWritten_ = framesRead;
        ready = 0;
    }
    ready = std::min<int32_t>(ready, static_cast<int32_t>(MusicBox::ringSize));
    std::vector<SoundFrame> frames(MusicBox::ringSize - static_cast<uint32_t>(ready));
    const size_t wanted = frames.size();
    frames.resize(song_->read(frames));
    const bool isWritten = writeFrames(frames);
    if (!isWritten || frames.size() < wanted) {
        song_.reset();
        tell(isWritten ? MusicBox::SongState::Ended : MusicBox::SongState::Failed);
    }
}

/* The ring starts over at its end, so they can be in two parts. */
bool MusicPlayer::writeFrames(std::span<const SoundFrame> frames) {
    const uint32_t place = framesWritten_ % MusicBox::ringSize;
    const size_t first = std::min<size_t>(frames.size(), MusicBox::ringSize - place);
    const auto writePart = [this](size_t at, std::span<const SoundFrame> part) {
        const Bytes bytes(reinterpret_cast<const uint8_t *>(part.data()), part.size_bytes());
        return part.empty() || process_.write(box_ + offsetof(MusicBox, ring) + (at * sizeof(SoundFrame)), bytes);
    };
    if (!writePart(place, frames.first(first)) || !writePart(0, frames.subspan(first))) {
        return false;
    }
    framesWritten_ += static_cast<uint32_t>(frames.size());
    return write(offsetof(MusicBox, framesWritten), framesWritten_);
}

/* The song comes last in the answer, and tells the core that the rest is there. */
void MusicPlayer::tell(MusicBox::SongState state) {
    answer_.state = state;
    static_cast<void>(write(offsetof(MusicBox, answer), answer_));
}

} // namespace ol::loader
