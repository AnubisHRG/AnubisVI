#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ol::loader {

/*
 * Reading an HLS channel's playlists: which rendition to play, and which pieces it is made
 * of. Pure text in, plain structs out — fetching the playlists and the pieces, and decoding
 * them, belong to the caller. Addresses in the answers are already resolved against the
 * playlist's own address, ready to fetch.
 */

/* The bounds a playlist is read within, however it was made. A live playlist longer than
 * the segment bound keeps its newest pieces, which are the ones still to play. */
inline constexpr size_t mostTvHlsBytes = 4 * 1024 * 1024;
inline constexpr size_t mostTvHlsVariants = 64;
inline constexpr size_t mostTvHlsSegments = 512;

/* One rendition a master playlist offers. `width`/`height` are 0 when it did not say. */
struct TvHlsVariant {
    std::string uri;
    int64_t bandwidth = 0;
    int width = 0;
    int height = 0;
    std::string codecs;
};

/*
 * One piece of a media playlist. `sequence` is its number in the stream, counting from the
 * playlist's media sequence; a live playlist read again later can be matched against it.
 * When `encrypted` is set, `keyUri` is where the AES-128 key is fetched from and `iv` is
 * ready to use: the playlist's own IV when it gave one (`hasIv`), otherwise the sequence
 * number written big-endian, as HLS says.
 */
struct TvHlsSegment {
    std::string uri;
    double duration = 0;
    int64_t sequence = 0;
    bool discontinuity = false;
    std::string keyUri;
    std::array<uint8_t, 16> iv{};
    bool hasIv = false;
    bool encrypted = false;
};

/* A media playlist as read. `live` is simply "no end list yet": more pieces are coming and
 * the playlist must be read again. `targetDuration` is 0 when the playlist did not say. */
struct TvHlsMedia {
    bool live = false;
    double targetDuration = 0;
    int64_t mediaSequence = 0;
    std::vector<TvHlsSegment> segments;
    bool endList = false;
};

/* Whether a playlist is a master (it offers renditions) rather than a media playlist. */
bool isTvHlsMaster(std::string_view text);

/*
 * The renditions a master playlist offers, in the order written. False when there are none
 * to offer. Attribute values in quotes may hold commas, as CODECS does.
 */
bool parseTvHlsMaster(std::string_view text, const std::string &baseUrl, std::vector<TvHlsVariant> &variants);

/*
 * The rendition to play on a 640x360 television: the tallest that is no taller than
 * `maxHeight` (720), preferring H.264/AAC (`avc1`/`mp4a`) when heights tie, then the
 * widest bandwidth. A rendition whose codecs name HEVC (`hev1`/`hvc1`), AV1 (`av01`) or
 * VP9 is never chosen — the decoder cannot play it — and neither is one with no address.
 * When every usable rendition is taller than `maxHeight`, the shortest of them is chosen
 * rather than nothing; one that did not state its height is taken before those, since it
 * may well fit. `maxHeight` of 0 or less means no cap. Null when nothing is usable. The
 * answer points into `variants`.
 */
const TvHlsVariant *chooseTvHlsVariant(const std::vector<TvHlsVariant> &variants, int maxHeight);

/*
 * The pieces a media playlist lists. False for a playlist that cannot be played as read: a
 * master playlist handed in by mistake, no pieces, a piece with no sane duration, a key
 * method other than AES-128 or NONE, an EXT-X-MAP (fragmented MP4 pieces, which the player
 * does not take) or an EXT-X-BYTERANGE or EXT-X-SKIP. On refusal `media` is left reset.
 */
bool parseTvHlsMedia(std::string_view text, const std::string &baseUrl, TvHlsMedia &media);

/*
 * Undo AES-128-CBC encryption of one piece, in place, taking the PKCS#7 padding off the
 * end. Written here rather than borrowed, so the player needs no crypto library for it.
 * False — with `data` left as it was — when the size is not a whole number of blocks or
 * the padding is not padding, which is also how a wrong key shows up.
 */
bool tvAes128CbcDecrypt(const std::array<uint8_t, 16> &key, const std::array<uint8_t, 16> &iv,
                        std::vector<uint8_t> &data);

} // namespace ol::loader
