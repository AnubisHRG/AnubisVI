#pragma once

#include <optional>
#include <string>
#include <vector>

#include "ol_loader/process.hpp"
#include "ol_loader/song.hpp"
#include "ol_loader/station_list.hpp"

namespace ol::loader {

/* Plays the songs that the core asks for, through the MusicBox in the game. */
class MusicPlayer {
  public:
    /* `tvBox` is where a playing movie says it owns the ring; 0 when there is no television. */
    MusicPlayer(const Process &process, uint64_t box, std::string folder, uint64_t tvBox = 0);

    /* Call it often enough while it plays, or the music stops for a moment. */
    void poll();
    [[nodiscard]] bool isPlaying() const { return song_.has_value(); }

  private:
    void readStations(uint32_t number);
    void readFolder(uint32_t number);
    void start(const MusicBox::Wanted &wanted);
    void fill(uint32_t framesRead);
    bool writeFrames(std::span<const SoundFrame> frames);
    void tell(MusicBox::SongState state);
    template <typename T> [[nodiscard]] bool write(size_t place, const T &value) const;

    Process process_;
    uint64_t box_;
    StationList stations_;
    uint64_t tvBox_;
    std::string folder_; /* of the station that is chosen */
    uint32_t station_ = 0; /* its place, for the music folder itself */
    std::vector<std::string> files_;
    std::optional<Song> song_;
    MusicBox::Answer answer_ = {};
    uint32_t framesWritten_ = 0;
    uint32_t tvGatePolls_ = 0; /* polls a chosen song has waited for the television's ring */
    std::optional<uint32_t> list_; /* the last one that was read */
    std::optional<uint32_t> stationsRead_;
};

} // namespace ol::loader
