#include "check.hpp"

#include "ol_loader/tv_playlist.hpp"

#include <string>

using namespace ol::loader;

TEST(readsChannelsWithGroups) {
    const auto channels = parsePlaylist("#EXTM3U\n"
                                        "#EXTINF:-1 tvg-id=\"w\" group-title=\"News\",Weazel News\n"
                                        "https://example.invalid/news.m3u8\n"
                                        "#EXTINF:-1 group-title=\"Sport, Live\",Match, Tonight\n"
                                        "https://example.invalid/sport.m3u8\n",
                                        "mine", 512);
    CHECK_EQUAL(channels.size(), size_t{2});
    CHECK_EQUAL(channels[0].name, "Weazel News");
    CHECK_EQUAL(channels[0].group, "News");
    CHECK_EQUAL(channels[0].url, "https://example.invalid/news.m3u8");
    CHECK_EQUAL(channels[1].name, "Match, Tonight");
    CHECK_EQUAL(channels[1].group, "Sport, Live");
}

TEST(groupFallsBackToExtgrpThenPlaylistName) {
    const auto channels = parsePlaylist("#EXTM3U\r\n"
                                        "#EXTGRP:Films\r\n"
                                        "#EXTINF:-1,One\r\n"
                                        "https://example.invalid/one.m3u8\r\n"
                                        "#EXTINF:-1 group-title=\"Kids\",Two\r\n"
                                        "https://example.invalid/two.m3u8\r\n",
                                        "mine", 512);
    CHECK_EQUAL(channels.size(), size_t{2});
    CHECK_EQUAL(channels[0].group, "Films");
    CHECK_EQUAL(channels[1].group, "Kids");

    const auto plain = parsePlaylist("#EXTINF:-1,One\nhttps://example.invalid/one.m3u8\n", "mine", 512);
    CHECK_EQUAL(plain[0].group, "mine");
}

TEST(malformedLinesAreLeftOut) {
    const auto channels = parsePlaylist("\xef\xbb\xbf#EXTM3U\n"
                                        "#EXTINF:-1,Gone\n"
                                        "not an address\n"
                                        "#EXTINF:-1,Also gone\n"
                                        "also not an address\n"
                                        "#EXTVLCOPT:network-caching=1000\n"
                                        "\n"
                                        "https://example.invalid/kept.m3u8\n"
                                        "#EXTINF:-1\n"
                                        "https://example.invalid/unnamed.m3u8\n",
                                        "mine", 512);
    CHECK_EQUAL(channels.size(), size_t{2});
    CHECK_EQUAL(channels[0].name, "kept.m3u8");
    CHECK_EQUAL(channels[1].name, "unnamed.m3u8");
}

TEST(namesGroupsAndUrlsAreBounded) {
    const std::string longName(200, 'a');
    const std::string longGroup(100, 'b');
    const std::string text = "#EXTINF:-1 group-title=\"" + longGroup + "\"," + longName +
                             "\nhttps://example.invalid/x.m3u8\n"
                             "#EXTINF:-1,Too long\nhttps://example.invalid/" +
                             std::string(2000, 'c') + "\n";
    const auto channels = parsePlaylist(text, "mine", 512);
    CHECK_EQUAL(channels.size(), size_t{1});
    CHECK(channels[0].name.size() <= mostChannelName);
    CHECK(channels[0].group.size() <= mostChannelGroup);
}

TEST(channelCountIsBounded) {
    std::string text = "#EXTM3U\n";
    for (int32_t at = 0; at < 600; at++) {
        text += "#EXTINF:-1,Channel " + std::to_string(at) + "\nhttps://example.invalid/" + std::to_string(at) +
                ".m3u8\n";
    }
    CHECK_EQUAL(parsePlaylist(text, "mine", 512).size(), size_t{512});
    CHECK_EQUAL(parsePlaylist(text, "mine", 3).size(), size_t{3});
    CHECK(parsePlaylist("", "mine", 512).empty());
    CHECK(parsePlaylist("hello\nworld\n", "mine", 512).empty());
}
