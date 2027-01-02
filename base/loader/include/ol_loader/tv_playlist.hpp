#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ol::loader {

/* One channel of a playlist. The address stays in the loader; only the name and group are
 * shown in the menu, so an address may be as long as a playlist makes it, within reason. */
struct TvChannel {
    std::string name;
    std::string group;
    std::string url;
};

/* The bounds a playlist is read within, however it was made. */
inline constexpr size_t mostChannelName = 63;
inline constexpr size_t mostChannelGroup = 31;
inline constexpr size_t mostChannelUrl = 1024;
inline constexpr size_t mostPlaylistBytes = 4 * 1024 * 1024;

/*
 * The channels of an .m3u/.m3u8 playlist, in the order they are written:
 *
 *     #EXTM3U
 *     #EXTINF:-1 group-title="News",Weazel News
 *     https://example.invalid/news.m3u8
 *
 * `#EXTGRP:` names the group of the channels after it when they have no group-title of their
 * own; `fallbackGroup` (the playlist's own name) is used when neither says. A channel whose
 * name is missing is named from its address. Anything that cannot be read as a channel — an
 * #EXTINF with no address after it, an over-long address, a line that is not an address — is
 * left out, never guessed at. At most `most` channels are taken.
 */
std::vector<TvChannel> parsePlaylist(std::string_view text, std::string_view fallbackGroup, size_t most);

} // namespace ol::loader
