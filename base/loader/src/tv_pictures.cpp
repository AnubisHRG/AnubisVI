#include "ol_loader/tv_pictures.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>

#include "ol/text.hpp"
#include "ol_loader/files.hpp"
#include "ol_loader/log.hpp"
#include "ol_loader/picture_fit.hpp"
#include "ol_loader/png_reader.hpp"

namespace ol::loader {

namespace {

/* As with themes: a folder is not read without end, and a picture is not read however large. */
constexpr size_t mostPictures = 64;
constexpr off_t mostBytes = 0x800000; /* 8 MB */

/* Case does not matter, as it does not on most computers either. */
bool endsWithPng(std::string_view name) {
    constexpr std::string_view ending = ".png";
    if (name.size() <= ending.size()) {
        return false;
    }
    const std::string_view tail = name.substr(name.size() - ending.size());
    return std::ranges::equal(tail, ending, [](char x, char y) {
        return std::tolower(static_cast<uint8_t>(x)) == y;
    });
}

/* The PNG files of the folder, sorted by name, without the hidden ones. */
std::vector<std::string> picturesIn(const std::string &folder) {
    std::vector<std::string> names;
    if (DIR *const directory = opendir(folder.c_str())) {
        while (const dirent *const entry = readdir(directory)) {
            if (entry->d_name[0] != '.' && endsWithPng(entry->d_name)) {
                names.emplace_back(entry->d_name);
            }
        }
        closedir(directory);
    }
    std::ranges::sort(names, comesBefore);
    if (names.size() > mostPictures) {
        log("tv: only the first ", static_cast<int32_t>(mostPictures), " pictures of ", folder, " are used");
        names.resize(mostPictures);
    }
    return names;
}

/* The picture as red, green and blue, fitted to the television, or nothing with the reason. */
std::optional<std::vector<uint8_t>> readPicture(const std::string &path, const char *&problem) {
    struct stat status = {};
    if (stat(path.c_str(), &status) != 0 || !S_ISREG(status.st_mode) || status.st_size > mostBytes) {
        problem = "it cannot be read or is larger than 8 MB";
        return std::nullopt;
    }
    const std::optional<std::string> bytes = readFile(path.c_str());
    if (!bytes) {
        problem = "it cannot be read";
        return std::nullopt;
    }
    const PictureFile file = readPng({reinterpret_cast<const uint8_t *>(bytes->data()), bytes->size()});
    problem = file.problem;
    if (problem) {
        return std::nullopt;
    }
    constexpr uint32_t background = 0x000000;
    return fitPicture(file.image, TvBox::width, TvBox::height, background);
}

/*
 * Colour bars over a grey ramp, with a white edge: unmistakable on a television, and it shows at
 * once whether the picture is the right way round and the colours are in the right order.
 */
std::vector<uint8_t> testPattern() {
    constexpr std::array<std::array<uint8_t, 3>, 7> bars = {{
        {255, 255, 255}, /* white */
        {255, 255, 0},   /* yellow */
        {0, 255, 255},   /* cyan */
        {0, 255, 0},     /* green */
        {255, 0, 255},   /* magenta */
        {255, 0, 0},     /* red */
        {0, 0, 255},     /* blue */
    }};
    constexpr int32_t edge = 4;
    std::vector<uint8_t> rgb(size_t{TvBox::width} * TvBox::height * 3);
    for (int32_t y = 0; y < TvBox::height; y++) {
        for (int32_t x = 0; x < TvBox::width; x++) {
            std::array<uint8_t, 3> color;
            if (x < edge || y < edge || x >= TvBox::width - edge || y >= TvBox::height - edge) {
                color = {255, 255, 255};
            } else if (y < TvBox::height * 2 / 3) {
                color = bars[static_cast<size_t>(x * static_cast<int32_t>(bars.size()) / TvBox::width)];
            } else {
                const auto grey = static_cast<uint8_t>(x * 255 / (TvBox::width - 1));
                color = {grey, grey, grey};
            }
            uint8_t *const pixel = &rgb[(static_cast<size_t>(y) * TvBox::width + x) * 3];
            pixel[0] = color[0];
            pixel[1] = color[1];
            pixel[2] = color[2];
        }
    }
    return rgb;
}

/*
 * The game shows a TV picture brighter than the numbers in it, so the numbers are lifted first, as
 * Leonida's television does. Without this a picture looks dark on the television.
 */
uint8_t lifted(uint8_t value) {
    const double x = value / 255.0;
    const double y = x * (x * (x * 0.30530602 + 0.68217111) + 0.012522878);
    return static_cast<uint8_t>(std::lround(std::clamp(y, 0.0, 1.0) * 255.0));
}

/* Red, green and blue in, blue, green, red and opacity out: the order of a TV picture. */
std::vector<uint8_t> asTvPicture(const std::vector<uint8_t> &rgb) {
    std::array<uint8_t, 256> lift = {};
    for (int32_t value = 0; value < 256; value++) {
        lift[static_cast<size_t>(value)] = lifted(static_cast<uint8_t>(value));
    }
    std::vector<uint8_t> out(size_t{TvBox::width} * TvBox::height * TvBox::pixelSize);
    for (size_t pixel = 0; pixel < size_t{TvBox::width} * TvBox::height; pixel++) {
        out[pixel * 4] = lift[rgb[pixel * 3 + 2]];
        out[pixel * 4 + 1] = lift[rgb[pixel * 3 + 1]];
        out[pixel * 4 + 2] = lift[rgb[pixel * 3]];
        out[pixel * 4 + 3] = 255;
    }
    return out;
}

} // namespace

/* `wanted` comes last in the answer, and tells the core that the rest is there. */
void TvPictures::poll() {
    const uint32_t wanted =
        process_.read<uint32_t>(box_ + offsetof(TvBox, wanted) + offsetof(TvBox::Wanted, picture))
            .value_or(answered_);
    if (wanted == answered_) {
        return;
    }
    /* A playing movie owns both frame buffers. The picture waits, unanswered, until it stops. */
    const auto playState = process_.read<uint32_t>(box_ + offsetof(TvBox, play) + offsetof(TvBox::Play, state))
                               .value_or(0);
    if (playState == static_cast<uint32_t>(TvBox::PlayState::Opening) ||
        playState == static_cast<uint32_t>(TvBox::PlayState::Playing) ||
        playState == static_cast<uint32_t>(TvBox::PlayState::Paused)) {
        return;
    }
    answered_ = wanted;
    mkdir(folder_.c_str(), 0777);

    const std::vector<std::string> names = picturesIn(folder_);
    const auto action = static_cast<TvBox::Action>(wanted & TvBox::actionMask);
    if (action == TvBox::Action::Next && shown_ && !names.empty()) {
        index_++;
    }

    TvBox::Answer answer = {};
    std::optional<std::vector<uint8_t>> rgb;
    if (!names.empty()) {
        /* A picture that cannot be read does not stop the others: the next one is tried. */
        for (size_t tried = 0; tried < names.size() && !rgb; tried++) {
            const uint32_t place = (index_ + static_cast<uint32_t>(tried)) % static_cast<uint32_t>(names.size());
            const char *problem = nullptr;
            rgb = readPicture(folder_ + "/" + names[place], problem);
            if (rgb) {
                index_ = place;
                answer.source = static_cast<uint32_t>(TvBox::Source::Picture);
                copyText(answer.name, names[place].c_str());
                answer.count = static_cast<uint32_t>(names.size());
                answer.index = place;
            } else {
                log("tv: ", names[place], " is not used: ", problem);
            }
        }
    }
    if (!rgb) {
        rgb = testPattern();
        answer.source = static_cast<uint32_t>(TvBox::Source::TestPattern);
        copyText(answer.name, "test pattern (no PNG in the tv folder)");
        answer.count = 0;
        answer.index = 0;
    }
    shown_ = true;
    log("tv: ", static_cast<const char *>(answer.name), " for the television");

    const std::vector<uint8_t> pixels = asTvPicture(*rgb);
    if (!process_.write(box_ + offsetof(TvBox, pixels), pixels) /* buffer 0 */) {
        return;
    }
    const uint64_t place = box_ + offsetof(TvBox, answer);
    const Bytes head{reinterpret_cast<const uint8_t *>(&answer), offsetof(TvBox::Answer, wanted)};
    if (process_.write(place, head)) {
        static_cast<void>(process_.write(place + offsetof(TvBox::Answer, wanted), bytesOf(wanted)));
    }
}

} // namespace ol::loader
