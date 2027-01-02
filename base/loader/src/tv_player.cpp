#include "ol_loader/tv_player.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <utility>

#include <dirent.h>
#include <sys/stat.h>

#include "core/music_box.hpp"
#include "ol/text.hpp"
#include "ol_loader/files.hpp"
#include "ol_loader/log.hpp"

namespace ol::loader {

namespace {

bool endsWith(std::string_view name, std::string_view ending) {
    return name.size() > ending.size() &&
           std::ranges::equal(name.substr(name.size() - ending.size()), ending, [](char x, char y) {
               return std::tolower(static_cast<uint8_t>(x)) == y;
           });
}

/* The files of a folder with one of these endings, sorted by name, without the hidden ones. */
std::vector<std::string> filesIn(const std::string &folder, std::initializer_list<std::string_view> endings) {
    std::vector<std::string> names;
    if (DIR *const directory = opendir(folder.c_str())) {
        while (const dirent *const entry = readdir(directory)) {
            const std::string_view name = entry->d_name;
            if (name.front() != '.' &&
                std::ranges::any_of(endings, [name](std::string_view ending) { return endsWith(name, ending); })) {
                names.emplace_back(name);
            }
        }
        closedir(directory);
    }
    std::ranges::sort(names, comesBefore);
    return names;
}

std::string stemOf(const std::string &name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

} // namespace

TvPlayer::TvPlayer(const Process &process, uint64_t tvBox, uint64_t musicBox, std::string folder)
    : process_(process), tvBox_(tvBox), musicBox_(musicBox), folder_(std::move(folder)),
      engine_(TvEngine::Sink{
          .publishFrame = [this](const TvFrame &frame) { return publishFrame(frame); },
          .ringRoom =
              [this]() {
                  const uint32_t read =
                      process_.read<uint32_t>(musicBox_ + offsetof(MusicBox, wanted) +
                                              offsetof(MusicBox::Wanted, framesRead))
                          .value_or(framesWritten_);
                  const auto used = static_cast<int32_t>(framesWritten_ - read);
                  return static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(MusicBox::ringSize) - used,
                                                                   0, static_cast<int32_t>(MusicBox::ringSize)));
              },
          .writeRing =
              [this](const SoundFrame *frames, size_t count) {
                  const uint32_t place = framesWritten_ % MusicBox::ringSize;
                  const size_t first = std::min<size_t>(count, MusicBox::ringSize - place);
                  const auto writePart = [this](size_t at, const SoundFrame *part, size_t partCount) {
                      const Bytes bytes(reinterpret_cast<const uint8_t *>(part), partCount * sizeof(SoundFrame));
                      return partCount == 0 ||
                             process_.write(musicBox_ + offsetof(MusicBox, ring) + at * sizeof(SoundFrame), bytes);
                  };
                  if (!writePart(place, frames, first) || !writePart(0, frames + first, count - first)) {
                      return false;
                  }
                  framesWritten_ += static_cast<uint32_t>(count);
                  return writeMusic(offsetof(MusicBox, framesWritten), framesWritten_);
              },
          .resetRing =
              [this]() {
                  framesWritten_ = process_.read<uint32_t>(musicBox_ + offsetof(MusicBox, wanted) +
                                                           offsetof(MusicBox::Wanted, framesRead))
                                       .value_or(framesWritten_);
                  static_cast<void>(writeMusic(offsetof(MusicBox, framesWritten), framesWritten_));
              },
          .framesRead =
              [this]() {
                  return process_.read<uint32_t>(musicBox_ + offsetof(MusicBox, wanted) +
                                                 offsetof(MusicBox::Wanted, framesRead))
                      .value_or(framesWritten_);
              },
      }) {}

TvPlayer::~TvPlayer() {
    stop();
}

template <typename T> bool TvPlayer::writeTv(size_t place, const T &value) const {
    return process_.write(tvBox_ + place, bytesOf(value));
}

template <typename T> bool TvPlayer::writeMusic(size_t place, const T &value) const {
    return process_.write(musicBox_ + place, bytesOf(value));
}

void TvPlayer::poll() {
    engine_.tick(); /* reap parked workers; watchdog a stuck Opening */
    const auto wanted = process_.read<TvBox::Wanted>(tvBox_ + offsetof(TvBox, wanted));
    if (!wanted) {
        return;
    }
    if (!hasList_ || wanted->list != listSeen_) {
        readList(wanted->list);
    }
    if (wanted->frameAck > frameAcked_.load()) {
        frameAcked_.store(wanted->frameAck);
    }
    if (wanted->command != 0 && wanted->command != commandSeen_) {
        commandSeen_ = wanted->command;
        takeCommand(wanted->command, wanted->arg);
    }
    publishPlay(false);
}

void TvPlayer::stop() {
    engine_.stop();
    publishPlay(true);
}

void TvPlayer::readList(uint32_t number) {
    mkdir(folder_.c_str(), 0777);
    mkdir((folder_ + "/movies").c_str(), 0777);
    std::vector<Listed> entries;

    size_t channels = 0;
    for (const std::string &name : filesIn(folder_, {".m3u", ".m3u8"})) {
        if (channels >= TvBox::mostChannels) {
            break;
        }
        const std::string path = folder_ + "/" + name;
        struct stat status = {};
        if (stat(path.c_str(), &status) != 0 || !S_ISREG(status.st_mode) ||
            status.st_size > static_cast<off_t>(mostPlaylistBytes)) {
            log("tv: playlist ", name, " is not used: it cannot be read or is larger than 4 MB");
            continue;
        }
        const std::optional<std::string> text = readFile(path.c_str());
        if (!text) {
            continue;
        }
        for (TvChannel &channel : parsePlaylist(*text, stemOf(name), TvBox::mostChannels - channels)) {
            entries.push_back({.kind = TvBox::Kind::Channel,
                               .name = std::move(channel.name),
                               .group = std::move(channel.group),
                               .url = std::move(channel.url)});
            channels++;
        }
    }
    if (channels >= TvBox::mostChannels) {
        log("tv: only the first ", static_cast<int32_t>(TvBox::mostChannels), " channels are used");
    }

    size_t movies = 0;
    /* Movies and sound-only files share the list and the player: MP4/MKV/MOV picture,
     * WAV/FLAC/MP3/M4A/Ogg/Opus sound over the still picture. Album folders under movies
     * (two folders deep at most: Album/Disc/file) are listed with their folder as the
     * group, so the menu shows them as folders to open, like channel groups. */
    struct MovieFile {
        std::string group; /* the album folder under movies, or "" */
        std::string name;
    };
    std::vector<MovieFile> movieFiles;
    const auto collect = [&](auto &&self, const std::string &folder, const std::string &group, int32_t depth) -> void {
        for (const std::string &name :
             filesIn(folder, {".mp4", ".mkv", ".mov", ".m4v", ".wav", ".flac", ".mp3", ".m4a", ".ogg", ".opus"})) {
            movieFiles.push_back({.group = group, .name = name});
        }
        if (depth >= 2) {
            return;
        }
        DIR *const directory = opendir(folder.c_str());
        if (!directory) {
            return;
        }
        std::vector<std::string> folders;
        while (const dirent *const entry = readdir(directory)) {
            const std::string name = entry->d_name;
            struct stat status = {};
            if (!name.starts_with('.') && stat((folder + "/" + name).c_str(), &status) == 0 &&
                S_ISDIR(status.st_mode)) {
                folders.push_back(name);
            }
        }
        closedir(directory);
        std::ranges::sort(folders, comesBefore);
        for (const std::string &name : folders) {
            self(self, folder + "/" + name, group.empty() ? name : group + "/" + name, depth + 1);
        }
    };
    collect(collect, folder_ + "/movies", "", 0);
    std::ranges::sort(movieFiles, [](const MovieFile &a, const MovieFile &b) {
        return a.group != b.group ? comesBefore(a.group, b.group) : comesBefore(a.name, b.name);
    });
    for (const MovieFile &file : movieFiles) {
        if (movies >= TvBox::mostMovies) {
            log("tv: only the first ", static_cast<int32_t>(TvBox::mostMovies), " movies are used");
            break;
        }
        /* Same stem in several formats (anubis-test.mkv/.wav/.flac) must not collapse into
         * identical rows that look like the sound files are missing: keep the ending then. */
        const bool twin = std::ranges::any_of(movieFiles, [&](const MovieFile &other) {
            return other.group == file.group && other.name != file.name && stemOf(other.name) == stemOf(file.name);
        });
        entries.push_back({.kind = TvBox::Kind::Movie,
                           .name = twin ? file.name : stemOf(file.name),
                           .group = file.group,
                           .path = folder_ + "/movies/" + (file.group.empty() ? file.name : file.group + "/" + file.name)});
        movies++;
    }

    std::vector<TvBox::Entry> listed(TvBox::mostEntries);
    for (size_t at = 0; at < entries.size(); at++) {
        copyText(listed[at].name, entries[at].name.c_str());
        copyText(listed[at].group, entries[at].group.c_str());
        listed[at].kind = static_cast<uint32_t>(entries[at].kind);
    }
    const Bytes bytes(reinterpret_cast<const uint8_t *>(listed.data()), listed.size() * sizeof(TvBox::Entry));
    if (writeTv(offsetof(TvBox, listCount), uint32_t{0}) &&
        process_.write(tvBox_ + offsetof(TvBox, entries), bytes) &&
        writeTv(offsetof(TvBox, listCount), static_cast<uint32_t>(entries.size())) &&
        writeTv(offsetof(TvBox, listDone), number)) {
        entries_ = std::move(entries);
        listSeen_ = number;
        hasList_ = true;
        log("tv: ", channels, " channels and ", movies, " movies listed");
    }
}

void TvPlayer::takeCommand(uint32_t word, int32_t arg) {
    using Command = TvBox::Command;
    switch (TvBox::commandOf(word)) {
    case Command::Play: {
        const uint32_t index = TvBox::indexOf(word);
        if (index >= entries_.size()) {
            engine_.stop();
            entryNow_ = -1;
            overrideState_ = TvBox::PlayState::Error;
            overrideError_ = TvBox::PlayError::NoSuchEntry;
            overrideTitle_.clear();
            hasOverride_ = true;
            break;
        }
        const Listed &entry = entries_[index];
        entryNow_ = static_cast<int32_t>(index);
        hasOverride_ = false;
        framesWritten_ = process_.read<uint32_t>(musicBox_ + offsetof(MusicBox, wanted) +
                                                 offsetof(MusicBox::Wanted, framesRead))
                             .value_or(0);
        if (entry.kind == TvBox::Kind::Channel) {
            static_cast<void>(engine_.start(entry.url, entry.name, true));
        } else {
            static_cast<void>(engine_.start(entry.path, entry.name));
        }
        break;
    }
    case Command::Pause:
        engine_.pause(arg != 0);
        break;
    case Command::Stop:
        engine_.stop();
        hasOverride_ = false;
        entryNow_ = -1;
        break;
    case Command::SeekBy:
        engine_.seekBy(arg);
        break;
    case Command::SetRepeat:
        engine_.setRepeat(arg != 0);
        break;
    case Command::None:
        break;
    }
    publishPlay(true);
}

bool TvPlayer::publishFrame(const TvFrame &frame) {
    /* Whole publish under the mutex: next/ack/buffer were computed outside it, so two
     * workers (playing + retiring) could take the same serial, the core never acked a
     * repeat, and every later frame dropped as unacknowledged. */
    std::lock_guard publishLock(publishMutex_);
    if (frame.pixels.size() != size_t{TvBox::width} * TvBox::height * TvBox::pixelSize) {
        return false;
    }
    const uint32_t ack = process_.read<uint32_t>(tvBox_ + offsetof(TvBox, wanted) +
                                                 offsetof(TvBox::Wanted, frameAck))
                             .value_or(0);
    if (ack > frameAcked_.load()) {
        frameAcked_.store(ack);
    }
    const uint32_t next = frameSeq_ + 1;
    if (next > TvBox::frameBuffers && ack < next - TvBox::frameBuffers) {
        return false; /* the core is still copying out of this buffer; drop, do not tear */
    }
    const uint32_t buffer = (next - 1) % TvBox::frameBuffers;
    const size_t place = offsetof(TvBox, pixels) + buffer * frame.pixels.size();
    if (!process_.write(tvBox_ + place, frame.pixels)) {
        return false;
    }
    frameSeq_ = next;
    frameBuffer_ = buffer;
    framePtsMs_ = frame.ptsMs;
    publishPlayLocked(true);
    return true;
}

void TvPlayer::publishPlay(bool force) {
    std::lock_guard lock(publishMutex_);
    publishPlayLocked(force);
}

void TvPlayer::publishPlayLocked(bool force) {
    TvBox::Play play = {};
    play.state = static_cast<uint32_t>(hasOverride_ ? overrideState_ : engine_.state());
    play.error = static_cast<uint32_t>(hasOverride_ ? overrideError_ : engine_.error());
    play.command = commandSeen_;
    play.entry = entryNow_ >= 0 ? static_cast<uint32_t>(entryNow_) : TvBox::mostEntries;
    copyText(play.title, hasOverride_ ? overrideTitle_.c_str() : engine_.title().c_str());
    play.width = static_cast<uint32_t>(std::max(engine_.width(), 0));
    play.height = static_cast<uint32_t>(std::max(engine_.height(), 0));
    play.positionMs = engine_.positionMs();
    play.durationMs = engine_.durationMs();
    play.framePtsMs = framePtsMs_;
    play.frameBuffer = frameBuffer_;
    play.repeat = engine_.repeat() ? 1 : 0;
    play.framesDecoded = engine_.framesDecoded();
    play.framesPresented = engine_.framesPresented();
    play.framesAcked = frameAcked_.load();
    play.audioQueued = engine_.audioQueued();
    play.audioRead = engine_.audioRead();
    play.clockMs = engine_.clockMs();
    play.audioFallback = engine_.audioFallback() ? 1 : 0;
    play.segmentsFetched = engine_.segmentsFetched();
    play.kilobytesFetched = engine_.kilobytesFetched();
    play.bufferMs = engine_.bufferMs();
    play.streamDiag = engine_.netStage() | (engine_.netAttempt() << 8) | (engine_.netRedirect() << 16) |
                      (std::min(engine_.netStageSeconds(), 255U) << 24);
    play.streamError = engine_.netError();
    play.streamBytes = engine_.netBytes();
    play.fetchCount = engine_.fetchCount();
    play.retiring = engine_.retiringCount();
    play.frameSeq = frameSeq_;

    if (!force && hasPublished_) {
        TvBox::Play before = published_;
        const int32_t moved = play.positionMs - before.positionMs;
        before.positionMs = play.positionMs;
        before.framesDecoded = play.framesDecoded;
        before.framesPresented = play.framesPresented;
        before.framesAcked = play.framesAcked;
        before.audioQueued = play.audioQueued;
        before.audioRead = play.audioRead;
        before.clockMs = play.clockMs;
        before.segmentsFetched = play.segmentsFetched;
        before.kilobytesFetched = play.kilobytesFetched;
        before.bufferMs = play.bufferMs;
        if (std::memcmp(&before, &play, sizeof play) == 0 && moved < 250 && moved > -250) {
            return; /* nothing the menu would show has changed */
        }
    }
    const uint64_t place = tvBox_ + offsetof(TvBox, play);
    const Bytes head{reinterpret_cast<const uint8_t *>(&play), offsetof(TvBox::Play, frameSeq)};
    if (process_.write(place, head) &&
        process_.write(place + offsetof(TvBox::Play, frameSeq), bytesOf(play.frameSeq))) {
        published_ = play;
        hasPublished_ = true;
    }
}

} // namespace ol::loader
