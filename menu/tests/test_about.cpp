#include "check.hpp"
#include "game.hpp"
#include "rows.hpp"

#include "ol/ol.hpp"
#include "ol_version.hpp"

using namespace ol;

namespace {

constexpr int32_t newer = 999'000'001;


} // namespace


TEST(aboutHasNoNewestVersionWhenNobodyAsks) {
    test::start("update_check=0\n");
    test::game.newestVersion = newer;
    test::openMenu();
    CHECK(rows::choose("About"));
    CHECK(!test::shows("Newest version"));
}



TEST(noUpdateCheckIsOffered) {
    test::start();
    test::game.newestVersion = newer;
    test::openMenu();
    CHECK(!config.updateCheck);
    CHECK(!test::hasDot("Settings"));
    CHECK(!rows::choose("Ask GitHub for new versions"));
}
