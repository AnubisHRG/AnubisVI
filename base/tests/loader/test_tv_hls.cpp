#include "check.hpp"

#include "ol_loader/tv_hls.hpp"

#include <array>
#include <initializer_list>
#include <string>
#include <vector>

using namespace ol::loader;

namespace {

const char *masterText = "#EXTM3U\n"
                         "#EXT-X-VERSION:3\n"
                         "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS=\"avc1.64001f,mp4a.40.2\"\n"
                         "low/index.m3u8\n"
                         "#EXT-X-STREAM-INF:BANDWIDTH=2500000,RESOLUTION=1280x720,CODECS=\"avc1.640028,mp4a.40.2\"\n"
                         "mid/index.m3u8?token=abc\n"
                         "#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080,CODECS=\"avc1.640032,mp4a.40.2\"\n"
                         "high/index.m3u8\n"
                         "#EXT-X-STREAM-INF:BANDWIDTH=4000000,RESOLUTION=1280x720,CODECS=\"hev1.1.6.L120,mp4a.40.2\"\n"
                         "hevc/index.m3u8\n";

std::vector<uint8_t> bytesOf(std::initializer_list<int> values) {
    std::vector<uint8_t> bytes;
    for (const int value : values) {
        bytes.push_back(static_cast<uint8_t>(value));
    }
    return bytes;
}

} // namespace

TEST(tellsAMasterFromAMediaPlaylist) {
    CHECK(isTvHlsMaster(masterText));
    CHECK(!isTvHlsMaster("#EXTM3U\n#EXTINF:6.0,\nchunk1.ts\n#EXT-X-ENDLIST\n"));
    CHECK(!isTvHlsMaster(""));
    CHECK(!isTvHlsMaster("#EXTM3U\n#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=1,URI=\"frames.m3u8\"\n"));
}

TEST(readsAMasterPlaylist) {
    std::vector<TvHlsVariant> variants;
    CHECK(parseTvHlsMaster(masterText, "https://example.invalid/news/master.m3u8", variants));
    CHECK_EQUAL(variants.size(), size_t{4});
    CHECK_EQUAL(variants[0].uri, "https://example.invalid/news/low/index.m3u8");
    CHECK_EQUAL(variants[0].bandwidth, int64_t{800000});
    CHECK_EQUAL(variants[0].width, 640);
    CHECK_EQUAL(variants[0].height, 360);
    /* The comma inside the quotes is part of the value, not a split in the list. */
    CHECK_EQUAL(variants[0].codecs, "avc1.64001f,mp4a.40.2");
    CHECK_EQUAL(variants[1].uri, "https://example.invalid/news/mid/index.m3u8?token=abc");

    CHECK(!parseTvHlsMaster("#EXTM3U\n#EXTINF:6.0,\nchunk1.ts\n", "https://example.invalid/x.m3u8", variants));
    CHECK(variants.empty());
}

TEST(choosesTheTallestRenditionThatFits) {
    std::vector<TvHlsVariant> variants;
    CHECK(parseTvHlsMaster(masterText, "https://example.invalid/news/master.m3u8", variants));
    const TvHlsVariant *chosen = chooseTvHlsVariant(variants, 720);
    CHECK(chosen != nullptr);
    /* 720 fits and 1080 does not; the 720 HEVC rendition, wider bandwidth and all, is refused. */
    CHECK_EQUAL(chosen->uri, "https://example.invalid/news/mid/index.m3u8?token=abc");

    chosen = chooseTvHlsVariant(variants, 360);
    CHECK(chosen != nullptr);
    CHECK_EQUAL(chosen->height, 360);

    chosen = chooseTvHlsVariant(variants, 0); /* no cap: the tallest that plays */
    CHECK(chosen != nullptr);
    CHECK_EQUAL(chosen->height, 1080);
}

TEST(choosesTheShortestWhenAllAreTooTall) {
    const std::vector<TvHlsVariant> variants = {
        {"https://example.invalid/1080.m3u8", 6000000, 1920, 1080, "avc1.640032,mp4a.40.2"},
        {"https://example.invalid/2160.m3u8", 16000000, 3840, 2160, "avc1.640033,mp4a.40.2"},
    };
    const TvHlsVariant *chosen = chooseTvHlsVariant(variants, 720);
    CHECK(chosen != nullptr);
    CHECK_EQUAL(chosen->height, 1080);
}

TEST(refusesRenditionsTheDecoderCannotPlay) {
    const std::vector<TvHlsVariant> variants = {
        {"https://example.invalid/hevc.m3u8", 4000000, 1280, 720, "hvc1.1.6.L120,mp4a.40.2"},
        {"https://example.invalid/av1.m3u8", 3000000, 1280, 720, "av01.0.08M.08,mp4a.40.2"},
        {"", 1000000, 640, 360, "avc1.64001f,mp4a.40.2"}, /* no address */
    };
    CHECK(chooseTvHlsVariant(variants, 720) == nullptr);
    CHECK(chooseTvHlsVariant({}, 720) == nullptr);

    /* Nothing said about codecs or height is taken on trust, ahead of a too-tall rendition. */
    const std::vector<TvHlsVariant> unstated = {
        {"https://example.invalid/1080.m3u8", 6000000, 1920, 1080, "avc1.640032,mp4a.40.2"},
        {"https://example.invalid/plain.m3u8", 900000, 0, 0, ""},
    };
    const TvHlsVariant *chosen = chooseTvHlsVariant(unstated, 720);
    CHECK(chosen != nullptr);
    CHECK_EQUAL(chosen->uri, "https://example.invalid/plain.m3u8");
}

TEST(readsALiveMediaPlaylist) {
    TvHlsMedia media;
    CHECK(parseTvHlsMedia("#EXTM3U\n"
                          "#EXT-X-TARGETDURATION:6\n"
                          "#EXT-X-MEDIA-SEQUENCE:1042\n"
                          "#EXTINF:6.006,\n"
                          "chunk1042.ts\n"
                          "#EXT-X-DISCONTINUITY\n"
                          "#EXTINF:5.5,after the break\n"
                          "../other/chunk1043.ts?token=abc\n",
                          "https://example.invalid/news/live/index.m3u8", media));
    CHECK(media.live);
    CHECK(!media.endList);
    CHECK_EQUAL(media.targetDuration, 6.0);
    CHECK_EQUAL(media.mediaSequence, int64_t{1042});
    CHECK_EQUAL(media.segments.size(), size_t{2});
    CHECK_EQUAL(media.segments[0].uri, "https://example.invalid/news/live/chunk1042.ts");
    CHECK_EQUAL(media.segments[0].duration, 6.006);
    CHECK_EQUAL(media.segments[0].sequence, int64_t{1042});
    CHECK(!media.segments[0].discontinuity);
    CHECK(!media.segments[0].encrypted);
    CHECK_EQUAL(media.segments[1].uri, "https://example.invalid/news/other/chunk1043.ts?token=abc");
    CHECK_EQUAL(media.segments[1].sequence, int64_t{1043});
    CHECK(media.segments[1].discontinuity);
}

TEST(readsAFinishedMediaPlaylist) {
    TvHlsMedia media;
    CHECK(parseTvHlsMedia("#EXTM3U\r\n"
                          "#EXT-X-TARGETDURATION:10\r\n"
                          "#EXTINF:10,\r\n"
                          "/films/one.ts\r\n"
                          "#EXTINF:4.25,\r\n"
                          "//cdn.invalid/two.ts\r\n"
                          "#EXT-X-ENDLIST\r\n",
                          "https://example.invalid/films/index.m3u8", media));
    CHECK(!media.live);
    CHECK(media.endList);
    CHECK_EQUAL(media.segments.size(), size_t{2});
    CHECK_EQUAL(media.segments[0].uri, "https://example.invalid/films/one.ts");
    CHECK_EQUAL(media.segments[1].uri, "https://cdn.invalid/two.ts");
    CHECK_EQUAL(media.segments[1].sequence, int64_t{1});
}

TEST(readsEncryptionWithAnExplicitIv) {
    TvHlsMedia media;
    CHECK(parseTvHlsMedia("#EXTM3U\n"
                          "#EXT-X-TARGETDURATION:6\n"
                          "#EXT-X-MEDIA-SEQUENCE:7\n"
                          "#EXT-X-KEY:METHOD=AES-128,URI=\"keys/one.bin\",IV=0x000102030405060708090a0b0c0d0e0f\n"
                          "#EXTINF:6,\n"
                          "chunk7.ts\n"
                          "#EXT-X-KEY:METHOD=NONE\n"
                          "#EXTINF:6,\n"
                          "chunk8.ts\n",
                          "https://example.invalid/news/index.m3u8", media));
    CHECK_EQUAL(media.segments.size(), size_t{2});
    CHECK(media.segments[0].encrypted);
    CHECK(media.segments[0].hasIv);
    CHECK_EQUAL(media.segments[0].keyUri, "https://example.invalid/news/keys/one.bin");
    CHECK_EQUAL(media.segments[0].iv[0], 0);
    CHECK_EQUAL(media.segments[0].iv[15], 0x0f);
    CHECK(!media.segments[1].encrypted);
    CHECK(media.segments[1].keyUri.empty());
}

TEST(anIvNotGivenIsTheSequenceNumber) {
    TvHlsMedia media;
    CHECK(parseTvHlsMedia("#EXTM3U\n"
                          "#EXT-X-TARGETDURATION:6\n"
                          "#EXT-X-MEDIA-SEQUENCE:258\n"
                          "#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.invalid/one.bin\"\n"
                          "#EXTINF:6,\n"
                          "chunk258.ts\n",
                          "https://example.invalid/news/index.m3u8", media));
    CHECK(media.segments[0].encrypted);
    CHECK(!media.segments[0].hasIv); /* not given; the iv below is the sequence, ready to use */
    CHECK_EQUAL(media.segments[0].keyUri, "https://keys.invalid/one.bin");
    for (size_t at = 0; at < 14; at++) {
        CHECK_EQUAL(media.segments[0].iv[at], 0);
    }
    CHECK_EQUAL(media.segments[0].iv[14], 1); /* 258 is 0x0102, big-endian at the end */
    CHECK_EQUAL(media.segments[0].iv[15], 2);
}

TEST(refusesMediaPlaylistsItCannotPlay) {
    TvHlsMedia media;
    const std::string base = "https://example.invalid/news/index.m3u8";
    CHECK(!parseTvHlsMedia(masterText, base, media)); /* a master, handed in by mistake */
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXT-X-TARGETDURATION:6\n", base, media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXTINF:0,\nchunk.ts\n", base, media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXTINF:-6,\nchunk.ts\n", base, media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXTINF:long,\nchunk.ts\n", base, media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:6,\nchunk.m4s\n", base, media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"key.bin\"\n#EXTINF:6,\nchunk.ts\n", base,
                           media));
    CHECK(!parseTvHlsMedia("#EXTM3U\n#EXT-X-KEY:METHOD=AES-128\n#EXTINF:6,\nchunk.ts\n", base, media));
    CHECK(media.segments.empty()); /* a refusal leaves it reset */
}

TEST(aLongLivePlaylistKeepsItsNewestPieces) {
    std::string text = "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:100\n";
    for (int at = 0; at < 600; at++) {
        text += "#EXTINF:2,\nchunk" + std::to_string(100 + at) + ".ts\n";
    }
    TvHlsMedia media;
    CHECK(parseTvHlsMedia(text, "https://example.invalid/live/index.m3u8", media));
    CHECK_EQUAL(media.segments.size(), mostTvHlsSegments);
    CHECK_EQUAL(media.segments.front().sequence, int64_t{188}); /* 100 + 600 - 512 */
    CHECK_EQUAL(media.segments.back().sequence, int64_t{699});
}

TEST(decryptsAes128Cbc) {
    /* The NIST SP 800-38A CBC-AES128 example: its key, IV and four blocks of plaintext,
     * with PKCS#7 padding added, so a fifth block follows the four the example names. */
    const std::array<uint8_t, 16> key = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
                                         0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
    const std::array<uint8_t, 16> iv = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    std::vector<uint8_t> data = bytesOf({0x76, 0x49, 0xab, 0xac, 0x81, 0x19, 0xb2, 0x46, 0xce, 0xe9, 0x8e, 0x9b,
                                         0x12, 0xe9, 0x19, 0x7d, 0x50, 0x86, 0xcb, 0x9b, 0x50, 0x72, 0x19, 0xee,
                                         0x95, 0xdb, 0x11, 0x3a, 0x91, 0x76, 0x78, 0xb2, 0x73, 0xbe, 0xd6, 0xb8,
                                         0xe3, 0xc1, 0x74, 0x3b, 0x71, 0x16, 0xe6, 0x9e, 0x22, 0x22, 0x95, 0x16,
                                         0x3f, 0xf1, 0xca, 0xa1, 0x68, 0x1f, 0xac, 0x09, 0x12, 0x0e, 0xca, 0x30,
                                         0x75, 0x86, 0xe1, 0xa7, 0x8c, 0xb8, 0x28, 0x07, 0x23, 0x0e, 0x13, 0x21,
                                         0xd3, 0xfa, 0xe0, 0x0d, 0x18, 0xcc, 0x20, 0x12});
    CHECK(tvAes128CbcDecrypt(key, iv, data));
    CHECK_EQUAL(data.size(), size_t{64});
    const std::vector<uint8_t> plain = bytesOf({0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e,
                                                0x11, 0x73, 0x93, 0x17, 0x2a, 0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03,
                                                0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51, 0x30,
                                                0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19,
                                                0x1a, 0x0a, 0x52, 0xef, 0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b,
                                                0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10});
    CHECK(data == plain);
}

TEST(decryptsWholeBlocksAndEmptyPieces) {
    const std::array<uint8_t, 16> key = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                         0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const std::array<uint8_t, 16> iv = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
    /* "hello anubis tv!" is a whole block, so a whole block of padding follows it. */
    std::vector<uint8_t> data = bytesOf({0xe3, 0x7f, 0x86, 0x23, 0x2c, 0x9e, 0x49, 0xe6, 0x8a, 0x83, 0x83, 0x25,
                                         0x2c, 0xe6, 0xd2, 0x8b, 0x43, 0x66, 0x3d, 0xa0, 0xe9, 0x74, 0x4d, 0xb5,
                                         0x94, 0xc1, 0x56, 0x81, 0x92, 0x2a, 0x29, 0x54});
    CHECK(tvAes128CbcDecrypt(key, iv, data));
    CHECK_EQUAL(std::string(data.begin(), data.end()), "hello anubis tv!");

    const std::array<uint8_t, 16> noIv{};
    std::vector<uint8_t> empty = bytesOf({0x95, 0x4f, 0x64, 0xf2, 0xe4, 0xe8, 0x6e, 0x9e,
                                          0xee, 0x82, 0xd2, 0x02, 0x16, 0x68, 0x48, 0x99});
    CHECK(tvAes128CbcDecrypt(key, noIv, empty)); /* nothing but padding */
    CHECK(empty.empty());
}

TEST(refusesPiecesThatAreNotPaddedCipherText) {
    const std::array<uint8_t, 16> key{};
    const std::array<uint8_t, 16> iv{};
    std::vector<uint8_t> data;
    CHECK(!tvAes128CbcDecrypt(key, iv, data));
    data = bytesOf({1, 2, 3});
    CHECK(!tvAes128CbcDecrypt(key, iv, data));
    CHECK_EQUAL(data.size(), size_t{3}); /* left as it was */

    /* A whole block of padding, with its last byte spoiled, is not padding any more. */
    const std::array<uint8_t, 16> counted = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                             0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    data = bytesOf({0x95, 0x4f, 0x64, 0xf2, 0xe4, 0xe8, 0x6e, 0x9e,
                    0xee, 0x82, 0xd2, 0x02, 0x16, 0x68, 0x48, 0x98});
    const std::vector<uint8_t> was = data;
    CHECK(!tvAes128CbcDecrypt(counted, iv, data));
    CHECK(data == was);

    /* And the wrong key shows up the same way. */
    data = bytesOf({0x95, 0x4f, 0x64, 0xf2, 0xe4, 0xe8, 0x6e, 0x9e,
                    0xee, 0x82, 0xd2, 0x02, 0x16, 0x68, 0x48, 0x99});
    CHECK(!tvAes128CbcDecrypt(key, iv, data));
}
