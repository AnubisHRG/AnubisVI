#pragma once

#include <cstdint>
#include <string>

#include "core/tv_box.hpp"
#include "ol_loader/process.hpp"

/* The pictures for the game's television: PNG files in the tv folder, sorted by name. The core asks
 * for one and gets it fitted to 640 by 360; with no usable PNG it gets a test pattern instead, so
 * that the TV can be tried before any picture is put on the console. */

namespace ol::loader {

class TvPictures {
  public:
    TvPictures(const Process &process, uint64_t box, std::string folder)
        : process_(process), box_(box), folder_(std::move(folder)) {}

    /* Does nothing until the core asks for a picture it has not been given yet. */
    void poll();

  private:
    Process process_;
    uint64_t box_;
    std::string folder_;
    uint32_t answered_ = 0;
    uint32_t index_ = 0; /* which picture was given last */
    bool shown_ = false; /* whether one was given at all, so Next does not skip the first */
};

} // namespace ol::loader
