#include "about/about.hpp"

#include "ol_build.hpp"

using namespace ol;

namespace {


constexpr Item items[] = {
    Info(Name{version::menuName}, [](TextWriter &out) { out.append(version::menu); }),
    Info("Discord ID", [](TextWriter &out) { out.append("@anubis686"); }),
    Info("Build ID", [](TextWriter &out) { out.append(version::build); }),
    Info("Base", [](TextWriter &out) { out.append(version::base); }),
    Info("Game", [](TextWriter &out) { out.append(gameVersion()); }),
    Info("License", [](TextWriter &out) { out.append("MIT"); }),
};

} // namespace

void writeMenuVersion(TextWriter &out) {
    out.append("v", version::menu);
}

bool hasUpdate(const Item & /*item*/) {
    return false; /* AnubisVI never asks anywhere for a newer version */
}

const Page aboutPage = {
    .title = "About",
    .items = items,
    .note = writeMenuVersion,
};
