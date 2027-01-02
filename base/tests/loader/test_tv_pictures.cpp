#include "check.hpp"
#include "wave_file.hpp"

#include "ol_loader/picture.hpp"
#include "ol_loader/tv_pictures.hpp"

#include <memory>
#include <string>
#include <vector>

using namespace ol;
using namespace ol::loader;

namespace {

std::string pictureOf(uint32_t width, uint32_t height, const Color &color) {
    return writePng({.width = width, .height = height, .pixels = std::vector<Color>(size_t{width} * height, color)});
}

/* A folder with pictures, and what the core does with them. */
struct Player {
    SongFolder folder;
    std::unique_ptr<TvBox> box = std::make_unique<TvBox>();
    TvPictures pictures{Process(1), reinterpret_cast<uint64_t>(box.get()), folder.path()};

    const TvBox::Answer &ask(TvBox::Action action = TvBox::Action::Reload) {
        const uint32_t number = (box->wanted.picture >> TvBox::actionBits) + 1;
        box->wanted.picture = (number << TvBox::actionBits) | static_cast<uint32_t>(action);
        pictures.poll();
        return box->answer;
    }

    /* The first pixel, as blue, green, red and opacity. */
    std::vector<uint8_t> firstPixel() const {
        return {box->pixels[0][0], box->pixels[0][1], box->pixels[0][2], box->pixels[0][3]};
    }
};

} // namespace

TEST(givesTheTestPatternWhenTheFolderIsEmpty) {
    Player player;
    const TvBox::Answer &answer = player.ask();
    CHECK_EQUAL(answer.source, static_cast<uint32_t>(TvBox::Source::TestPattern));
    CHECK_EQUAL(answer.count, 0U);
    CHECK_EQUAL(answer.wanted, player.box->wanted.picture);
    /* The white edge of the pattern, in the order of a television picture. */
    CHECK(player.firstPixel() == std::vector<uint8_t>({255, 255, 255, 255}));
}

TEST(givesAPictureFittedToTheTelevision) {
    Player player;
    player.folder.write("b.png", pictureOf(10, 10, {0, 0, 255, 255})); /* blue */
    player.folder.write("a.PNG", pictureOf(20, 5, {255, 0, 0, 255})); /* red, first by name */
    player.folder.write("notes.txt", "not a picture");
    const TvBox::Answer &answer = player.ask();
    CHECK_EQUAL(answer.source, static_cast<uint32_t>(TvBox::Source::Picture));
    CHECK_EQUAL(std::string(answer.name), "a.PNG");
    CHECK_EQUAL(answer.count, 2U);
    CHECK_EQUAL(answer.index, 0U);
    /* Red in, blue-green-red-opacity out. */
    CHECK(player.firstPixel() == std::vector<uint8_t>({0, 0, 255, 255}));
}

TEST(nextPictureGoesRoundTheFolder) {
    Player player;
    player.folder.write("a.png", pictureOf(4, 4, {255, 0, 0, 255}));
    player.folder.write("b.png", pictureOf(4, 4, {0, 255, 0, 255}));
    CHECK_EQUAL(std::string(player.ask().name), "a.png");
    CHECK_EQUAL(std::string(player.ask(TvBox::Action::Next).name), "b.png");
    CHECK(player.firstPixel() == std::vector<uint8_t>({0, 255, 0, 255}));
    CHECK_EQUAL(std::string(player.ask(TvBox::Action::Next).name), "a.png");
    /* Asking again without Next gives the same picture, read afresh. */
    CHECK_EQUAL(std::string(player.ask().name), "a.png");
}

TEST(aBrokenPictureDoesNotStopTheOthers) {
    Player player;
    player.folder.write("a.png", "this is not a PNG");
    player.folder.write("b.png", pictureOf(4, 4, {0, 0, 255, 255}));
    const TvBox::Answer &answer = player.ask();
    CHECK_EQUAL(answer.source, static_cast<uint32_t>(TvBox::Source::Picture));
    CHECK_EQUAL(std::string(answer.name), "b.png");
    CHECK_EQUAL(answer.index, 1U);
}

TEST(doesNothingUntilAskedAgain) {
    Player player;
    player.ask();
    const uint32_t wanted = player.box->answer.wanted;
    player.folder.write("a.png", pictureOf(4, 4, {255, 0, 0, 255}));
    player.pictures.poll(); /* no new ask, no new picture */
    CHECK_EQUAL(player.box->answer.wanted, wanted);
    CHECK_EQUAL(player.box->answer.source, static_cast<uint32_t>(TvBox::Source::TestPattern));
    CHECK_EQUAL(std::string(player.ask().name), "a.png");
}
