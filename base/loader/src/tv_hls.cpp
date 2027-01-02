#include "ol_loader/tv_hls.hpp"

#include "ol_loader/tv_net.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace ol::loader {

namespace {

char lowered(char letter) {
    return static_cast<char>(std::tolower(static_cast<uint8_t>(letter)));
}

bool sameWord(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::ranges::equal(a, b, [](char x, char y) { return lowered(x) == lowered(y); });
}

std::string_view trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

/* The lines of a playlist, one at a time, without their endings. A byte-order mark some
 * editors leave is stepped over. */
struct Lines {
    std::string_view rest;

    explicit Lines(std::string_view text) : rest(text) {
        if (rest.starts_with("\xef\xbb\xbf")) {
            rest.remove_prefix(3);
        }
    }

    bool next(std::string_view &line) {
        if (rest.empty()) {
            return false;
        }
        const size_t end = rest.find('\n');
        line = trimmed(rest.substr(0, end == std::string_view::npos ? rest.size() : end));
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        return true;
    }
};

/* A whole number, or false. Nothing but digits, and no wrapping past what fits. */
bool readWhole(std::string_view text, int64_t &value) {
    text = trimmed(text);
    if (text.empty()) {
        return false;
    }
    int64_t done = 0;
    for (const char letter : text) {
        if (std::isdigit(static_cast<uint8_t>(letter)) == 0 || done > (int64_t{1} << 58)) {
            return false;
        }
        done = done * 10 + (letter - '0');
    }
    value = done;
    return true;
}

/* A plain decimal ("6", "6.006", ".5"), or false. Written out rather than strtod, so "inf",
 * "nan" and hex floats a playlist has no business holding are refused with the rest. */
bool readDecimal(std::string_view text, double &value) {
    text = trimmed(text);
    size_t at = 0;
    double done = 0;
    bool anyDigit = false;
    while (at < text.size() && std::isdigit(static_cast<uint8_t>(text[at])) != 0) {
        done = done * 10 + (text[at] - '0');
        anyDigit = true;
        at++;
        if (done > 1e9) {
            return false;
        }
    }
    if (at < text.size() && text[at] == '.') {
        at++;
        double place = 0.1;
        while (at < text.size() && std::isdigit(static_cast<uint8_t>(text[at])) != 0) {
            done += (text[at] - '0') * place;
            place /= 10;
            anyDigit = true;
            at++;
        }
    }
    if (!anyDigit || at != text.size()) {
        return false;
    }
    value = done;
    return true;
}

/*
 * An attribute list as HLS writes it: NAME=value pairs split by commas, where a quoted
 * value may itself hold commas and equals signs — CODECS="avc1.640028,mp4a.40.2" is one
 * value, not two. Names are kept as written and looked up without regard to case.
 */
using Attributes = std::vector<std::pair<std::string, std::string>>;

Attributes readAttributes(std::string_view text) {
    Attributes attributes;
    while (!trimmed(text).empty()) {
        text = trimmed(text);
        const size_t equals = text.find('=');
        if (equals == std::string_view::npos) {
            break;
        }
        const std::string name(trimmed(text.substr(0, equals)));
        text.remove_prefix(equals + 1);
        std::string value;
        if (!text.empty() && text.front() == '"') {
            text.remove_prefix(1);
            const size_t close = text.find('"');
            value = std::string(text.substr(0, close == std::string_view::npos ? text.size() : close));
            text.remove_prefix(close == std::string_view::npos ? text.size() : close + 1);
        } else {
            const size_t comma = text.find(',');
            value = std::string(trimmed(text.substr(0, comma == std::string_view::npos ? text.size() : comma)));
            text.remove_prefix(comma == std::string_view::npos ? text.size() : comma);
        }
        if (!name.empty()) {
            attributes.emplace_back(name, value);
        }
        text = trimmed(text);
        if (!text.empty() && text.front() == ',') {
            text.remove_prefix(1);
        }
    }
    return attributes;
}

const std::string *attributeOf(const Attributes &attributes, std::string_view name) {
    for (const auto &[key, value] : attributes) {
        if (sameWord(key, name)) {
            return &value;
        }
    }
    return nullptr;
}

/* "1280x720" into its two numbers, or false. */
bool readResolution(std::string_view text, int &width, int &height) {
    const size_t cross = text.find_first_of("xX");
    int64_t wide = 0;
    int64_t tall = 0;
    if (cross == std::string_view::npos || !readWhole(text.substr(0, cross), wide) ||
        !readWhole(text.substr(cross + 1), tall) || wide <= 0 || tall <= 0 || wide > 16384 || tall > 16384) {
        return false;
    }
    width = static_cast<int>(wide);
    height = static_cast<int>(tall);
    return true;
}

/* An IV as a playlist writes it: "0x" and up to 32 hex digits, the short ones padded on
 * the left with zeroes, as HLS says a 128-bit number is read. */
bool readIv(std::string_view text, std::array<uint8_t, 16> &iv) {
    text = trimmed(text);
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    if (text.empty() || text.size() > 32) {
        return false;
    }
    iv.fill(0);
    size_t digitAt = 32 - text.size(); /* the first hex digit's place, counting from the left */
    for (const char letter : text) {
        if (std::isxdigit(static_cast<uint8_t>(letter)) == 0) {
            return false;
        }
        const int digit = std::isdigit(static_cast<uint8_t>(letter)) != 0 ? letter - '0' : lowered(letter) - 'a' + 10;
        uint8_t &byte = iv[digitAt / 2];
        byte = static_cast<uint8_t>(digitAt % 2 == 0 ? byte | (digit << 4) : byte | digit);
        digitAt++;
    }
    return true;
}

/* The sequence number as an IV: the number itself, big-endian in 16 bytes. */
std::array<uint8_t, 16> ivOfSequence(int64_t sequence) {
    std::array<uint8_t, 16> iv{};
    uint64_t rest = static_cast<uint64_t>(sequence);
    for (int at = 15; at >= 8 && rest != 0; at--) {
        iv[static_cast<size_t>(at)] = static_cast<uint8_t>(rest & 0xff);
        rest >>= 8;
    }
    return iv;
}

} // namespace

bool isTvHlsMaster(std::string_view text) {
    if (text.size() > mostTvHlsBytes) {
        return false;
    }
    Lines lines(text);
    std::string_view line;
    while (lines.next(line)) {
        if (line.starts_with("#EXT-X-STREAM-INF:") || line == "#EXT-X-STREAM-INF") {
            return true;
        }
    }
    return false;
}

bool parseTvHlsMaster(std::string_view text, const std::string &baseUrl, std::vector<TvHlsVariant> &variants) {
    variants.clear();
    if (text.size() > mostTvHlsBytes) {
        return false;
    }
    Lines lines(text);
    std::string_view line;
    bool pending = false;
    TvHlsVariant next;
    while (lines.next(line)) {
        if (line.empty()) {
            continue;
        }
        if (line.starts_with("#EXT-X-STREAM-INF:")) {
            const Attributes attributes = readAttributes(line.substr(18));
            next = TvHlsVariant{};
            pending = true;
            int64_t bandwidth = 0;
            if (const std::string *value = attributeOf(attributes, "BANDWIDTH");
                value != nullptr && readWhole(*value, bandwidth)) {
                next.bandwidth = bandwidth;
            } else if (const std::string *average = attributeOf(attributes, "AVERAGE-BANDWIDTH");
                       average != nullptr && readWhole(*average, bandwidth)) {
                next.bandwidth = bandwidth;
            }
            if (const std::string *value = attributeOf(attributes, "RESOLUTION"); value != nullptr) {
                readResolution(*value, next.width, next.height); /* a bad one just leaves 0x0 */
            }
            if (const std::string *value = attributeOf(attributes, "CODECS"); value != nullptr) {
                next.codecs = *value;
            }
        } else if (line.front() == '#') {
            continue; /* #EXT-X-MEDIA and the rest name renditions we do not pick between */
        } else if (pending) {
            pending = false;
            next.uri = resolveTvUrl(baseUrl, line);
            if (!next.uri.empty() && variants.size() < mostTvHlsVariants) {
                variants.push_back(std::move(next));
            }
            next = TvHlsVariant{};
        }
    }
    return !variants.empty();
}

namespace {

/*
 * How welcome a rendition's codecs are, or -1 for one the decoder cannot play at all.
 * CODECS names everything a rendition needs, so one unwelcome codec in it settles the
 * matter. No CODECS at all is taken on trust, below a rendition that names H.264/AAC.
 */
int codecWelcome(const std::string &codecs) {
    bool h264 = false;
    bool aac = false;
    bool named = false;
    std::string_view rest(codecs);
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        const std::string_view codec = trimmed(rest.substr(0, comma == std::string_view::npos ? rest.size() : comma));
        rest.remove_prefix(comma == std::string_view::npos ? rest.size() : comma + 1);
        if (codec.empty()) {
            continue;
        }
        named = true;
        const auto starts = [&codec](std::string_view start) {
            return codec.size() >= start.size() && sameWord(codec.substr(0, start.size()), start);
        };
        if (starts("hev1") || starts("hvc1") || starts("av01") || starts("vp09") || starts("vp9")) {
            return -1;
        }
        h264 = h264 || starts("avc1") || starts("avc3");
        aac = aac || starts("mp4a");
    }
    if (h264 && aac) {
        return 3;
    }
    if (h264) {
        return 2;
    }
    if (aac) {
        return 1;
    }
    return named ? 0 : 1; /* named but neither (AC-3 sound, say), or not named at all */
}

} // namespace

const TvHlsVariant *chooseTvHlsVariant(const std::vector<TvHlsVariant> &variants, int maxHeight) {
    const int cap = maxHeight <= 0 ? 1 << 30 : maxHeight;
    /* Three pools, best first: fits the cap, height not stated, taller than the cap. */
    const TvHlsVariant *best[3] = {nullptr, nullptr, nullptr};
    int welcome[3] = {-1, -1, -1};
    for (const TvHlsVariant &variant : variants) {
        if (variant.uri.empty()) {
            continue;
        }
        const int welcomeHere = codecWelcome(variant.codecs);
        if (welcomeHere < 0) {
            continue;
        }
        const int pool = variant.height == 0 ? 1 : (variant.height <= cap ? 0 : 2);
        const TvHlsVariant *held = best[pool];
        bool better = held == nullptr;
        if (!better && pool == 0) {
            better = variant.height > held->height ||
                     (variant.height == held->height &&
                      (welcomeHere > welcome[pool] ||
                       (welcomeHere == welcome[pool] && variant.bandwidth > held->bandwidth)));
        } else if (!better && pool == 1) {
            better = welcomeHere > welcome[pool] ||
                     (welcomeHere == welcome[pool] && variant.bandwidth > held->bandwidth);
        } else if (!better) {
            /* Over the cap, the shortest is the least work to shrink to the television. */
            better = variant.height < held->height ||
                     (variant.height == held->height &&
                      (welcomeHere > welcome[pool] ||
                       (welcomeHere == welcome[pool] && variant.bandwidth > held->bandwidth)));
        }
        if (better) {
            best[pool] = &variant;
            welcome[pool] = welcomeHere;
        }
    }
    for (const TvHlsVariant *held : best) {
        if (held != nullptr) {
            return held;
        }
    }
    return nullptr;
}

bool parseTvHlsMedia(std::string_view text, const std::string &baseUrl, TvHlsMedia &media) {
    media = TvHlsMedia{};
    if (text.size() > mostTvHlsBytes) {
        return false;
    }
    Lines lines(text);
    std::string_view line;

    double pendingDuration = -1; /* the EXTINF waiting for its piece; -1 when none is */
    bool pendingDiscontinuity = false;
    bool encrypted = false;
    std::string keyUri;
    std::array<uint8_t, 16> keyIv{};
    bool keyHasIv = false;
    int64_t sequence = 0;
    bool sequenceSet = false;

    const auto refuse = [&media] {
        media = TvHlsMedia{};
        return false;
    };

    while (lines.next(line)) {
        if (line.empty()) {
            continue;
        }
        if (line.starts_with("#EXT-X-STREAM-INF")) {
            return refuse(); /* a master playlist, handed in by mistake */
        }
        if (line.starts_with("#EXT-X-MAP") || line.starts_with("#EXT-X-BYTERANGE") || line.starts_with("#EXT-X-SKIP")) {
            return refuse(); /* pieces the player does not take; see the header */
        }
        if (line.starts_with("#EXT-X-TARGETDURATION:")) {
            double target = 0;
            if (!readDecimal(line.substr(22), target) || target <= 0 || target > 3600) {
                return refuse();
            }
            media.targetDuration = target;
        } else if (line.starts_with("#EXT-X-MEDIA-SEQUENCE:")) {
            int64_t first = 0;
            if (!readWhole(line.substr(22), first) || sequenceSet) {
                return refuse();
            }
            media.mediaSequence = first;
            sequence = first;
            sequenceSet = true;
        } else if (line.starts_with("#EXTINF:")) {
            const std::string_view rest = line.substr(8);
            double duration = 0;
            if (!readDecimal(rest.substr(0, rest.find(',')), duration) || duration <= 0 || duration > 3600) {
                return refuse();
            }
            pendingDuration = duration;
        } else if (line.starts_with("#EXT-X-KEY:")) {
            const Attributes attributes = readAttributes(line.substr(11));
            const std::string *method = attributeOf(attributes, "METHOD");
            if (method == nullptr) {
                return refuse();
            }
            if (sameWord(*method, "NONE")) {
                encrypted = false;
                keyUri.clear();
                keyHasIv = false;
            } else if (sameWord(*method, "AES-128")) {
                const std::string *format = attributeOf(attributes, "KEYFORMAT");
                const std::string *uri = attributeOf(attributes, "URI");
                if ((format != nullptr && !sameWord(*format, "identity")) || uri == nullptr) {
                    return refuse();
                }
                keyUri = resolveTvUrl(baseUrl, *uri);
                if (keyUri.empty()) {
                    return refuse();
                }
                encrypted = true;
                keyHasIv = false;
                if (const std::string *iv = attributeOf(attributes, "IV"); iv != nullptr) {
                    if (!readIv(*iv, keyIv)) {
                        return refuse();
                    }
                    keyHasIv = true;
                }
            } else {
                return refuse(); /* SAMPLE-AES and friends: not ours to undo */
            }
        } else if (line == "#EXT-X-DISCONTINUITY") {
            pendingDiscontinuity = true;
        } else if (line == "#EXT-X-ENDLIST") {
            media.endList = true;
        } else if (line.front() == '#') {
            continue; /* program dates, cue marks, versions: nothing the player needs */
        } else {
            TvHlsSegment segment;
            segment.uri = resolveTvUrl(baseUrl, line);
            if (segment.uri.empty()) {
                return refuse();
            }
            /* A piece with no EXTINF before it is taken at the target duration rather
             * than losing the channel over one missing line. */
            segment.duration = pendingDuration > 0 ? pendingDuration : media.targetDuration;
            segment.sequence = sequence++;
            segment.discontinuity = pendingDiscontinuity;
            segment.encrypted = encrypted;
            if (encrypted) {
                segment.keyUri = keyUri;
                segment.iv = keyHasIv ? keyIv : ivOfSequence(segment.sequence);
                segment.hasIv = keyHasIv;
            }
            media.segments.push_back(std::move(segment));
            pendingDuration = -1;
            pendingDiscontinuity = false;
            /* Keep the newest pieces only, and never hold more than twice the bound. */
            if (media.segments.size() > 2 * mostTvHlsSegments) {
                media.segments.erase(media.segments.begin(),
                                     media.segments.begin() + static_cast<std::ptrdiff_t>(mostTvHlsSegments));
            }
        }
    }
    if (media.segments.empty()) {
        return refuse();
    }
    if (media.segments.size() > mostTvHlsSegments) {
        media.segments.erase(media.segments.begin(),
                             media.segments.end() - static_cast<std::ptrdiff_t>(mostTvHlsSegments));
    }
    media.live = !media.endList;
    return true;
}

namespace {

/* AES-128, the decrypting half, written from FIPS-197. The substitution table is worked
 * out from its making (a multiplicative inverse in GF(2^8), then the affine step) rather
 * than copied in as 256 numbers nobody could check by eye. */

uint8_t gfMultiply(uint8_t a, uint8_t b) {
    uint8_t done = 0;
    while (b != 0) {
        if ((b & 1) != 0) {
            done = static_cast<uint8_t>(done ^ a);
        }
        a = static_cast<uint8_t>((a << 1) ^ ((a & 0x80) != 0 ? 0x1b : 0));
        b = static_cast<uint8_t>(b >> 1);
    }
    return done;
}

uint8_t gfInverse(uint8_t a) {
    if (a == 0) {
        return 0;
    }
    uint8_t done = 1; /* a^254, by squaring */
    uint8_t power = a;
    int exponent = 254;
    while (exponent != 0) {
        if ((exponent & 1) != 0) {
            done = gfMultiply(done, power);
        }
        power = gfMultiply(power, power);
        exponent >>= 1;
    }
    return done;
}

std::array<uint8_t, 256> inverseSubstitutions() {
    std::array<uint8_t, 256> inverse{};
    for (int at = 0; at < 256; at++) {
        const uint8_t inv = gfInverse(static_cast<uint8_t>(at));
        uint8_t substituted = inv;
        for (int turn = 1; turn <= 4; turn++) {
            substituted = static_cast<uint8_t>(substituted ^ ((inv << turn) | (inv >> (8 - turn))));
        }
        substituted = static_cast<uint8_t>(substituted ^ 0x63);
        inverse[substituted] = static_cast<uint8_t>(at);
    }
    return inverse;
}

uint8_t substitute(uint8_t byte) {
    const uint8_t inv = gfInverse(byte);
    uint8_t done = inv;
    for (int turn = 1; turn <= 4; turn++) {
        done = static_cast<uint8_t>(done ^ ((inv << turn) | (inv >> (8 - turn))));
    }
    return static_cast<uint8_t>(done ^ 0x63);
}

/* The eleven round keys, four words each, from the one key. */
std::array<std::array<uint8_t, 16>, 11> roundKeys(const std::array<uint8_t, 16> &key) {
    std::array<uint8_t, 176> words{};
    std::copy(key.begin(), key.end(), words.begin());
    uint8_t rcon = 1;
    for (size_t word = 4; word < 44; word++) {
        uint8_t first = words[(word - 1) * 4];
        uint8_t second = words[(word - 1) * 4 + 1];
        uint8_t third = words[(word - 1) * 4 + 2];
        uint8_t fourth = words[(word - 1) * 4 + 3];
        if (word % 4 == 0) {
            const uint8_t turned = first;
            first = static_cast<uint8_t>(substitute(second) ^ rcon);
            second = substitute(third);
            third = substitute(fourth);
            fourth = substitute(turned);
            rcon = gfMultiply(rcon, 2);
        }
        words[word * 4] = static_cast<uint8_t>(words[(word - 4) * 4] ^ first);
        words[word * 4 + 1] = static_cast<uint8_t>(words[(word - 4) * 4 + 1] ^ second);
        words[word * 4 + 2] = static_cast<uint8_t>(words[(word - 4) * 4 + 2] ^ third);
        words[word * 4 + 3] = static_cast<uint8_t>(words[(word - 4) * 4 + 3] ^ fourth);
    }
    std::array<std::array<uint8_t, 16>, 11> keys{};
    for (size_t round = 0; round < 11; round++) {
        std::copy_n(words.begin() + static_cast<std::ptrdiff_t>(round * 16), 16, keys[round].begin());
    }
    return keys;
}

void addRoundKey(std::array<uint8_t, 16> &state, const std::array<uint8_t, 16> &key) {
    for (size_t at = 0; at < 16; at++) {
        state[at] = static_cast<uint8_t>(state[at] ^ key[at]);
    }
}

/* The state is column by column: byte column*4+row. Undoing ShiftRows turns each row
 * back by its own number. */
void inverseShiftRows(std::array<uint8_t, 16> &state) {
    const std::array<uint8_t, 16> was = state;
    for (size_t row = 0; row < 4; row++) {
        for (size_t column = 0; column < 4; column++) {
            state[column * 4 + row] = was[((column + 4 - row) % 4) * 4 + row];
        }
    }
}

void inverseMixColumns(std::array<uint8_t, 16> &state) {
    for (size_t column = 0; column < 4; column++) {
        const uint8_t a = state[column * 4];
        const uint8_t b = state[column * 4 + 1];
        const uint8_t c = state[column * 4 + 2];
        const uint8_t d = state[column * 4 + 3];
        state[column * 4] = static_cast<uint8_t>(gfMultiply(a, 14) ^ gfMultiply(b, 11) ^ gfMultiply(c, 13) ^
                                                 gfMultiply(d, 9));
        state[column * 4 + 1] = static_cast<uint8_t>(gfMultiply(a, 9) ^ gfMultiply(b, 14) ^ gfMultiply(c, 11) ^
                                                     gfMultiply(d, 13));
        state[column * 4 + 2] = static_cast<uint8_t>(gfMultiply(a, 13) ^ gfMultiply(b, 9) ^ gfMultiply(c, 14) ^
                                                     gfMultiply(d, 11));
        state[column * 4 + 3] = static_cast<uint8_t>(gfMultiply(a, 11) ^ gfMultiply(b, 13) ^ gfMultiply(c, 9) ^
                                                     gfMultiply(d, 14));
    }
}

std::array<uint8_t, 16> decryptBlock(const std::array<std::array<uint8_t, 16>, 11> &keys,
                                     const std::array<uint8_t, 256> &inverse, std::array<uint8_t, 16> state) {
    addRoundKey(state, keys[10]);
    for (int round = 9; round >= 1; round--) {
        inverseShiftRows(state);
        for (uint8_t &byte : state) {
            byte = inverse[byte];
        }
        addRoundKey(state, keys[static_cast<size_t>(round)]);
        inverseMixColumns(state);
    }
    inverseShiftRows(state);
    for (uint8_t &byte : state) {
        byte = inverse[byte];
    }
    addRoundKey(state, keys[0]);
    return state;
}

} // namespace

bool tvAes128CbcDecrypt(const std::array<uint8_t, 16> &key, const std::array<uint8_t, 16> &iv,
                        std::vector<uint8_t> &data) {
    if (data.empty() || data.size() % 16 != 0) {
        return false;
    }
    const auto keys = roundKeys(key);
    const auto inverse = inverseSubstitutions();
    /* Worked on a copy, so a refusal leaves the caller's bytes as they were. */
    std::vector<uint8_t> plain(data.size());
    std::array<uint8_t, 16> chain = iv;
    for (size_t at = 0; at < data.size(); at += 16) {
        std::array<uint8_t, 16> block{};
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(at), 16, block.begin());
        const std::array<uint8_t, 16> opened = decryptBlock(keys, inverse, block);
        for (size_t byte = 0; byte < 16; byte++) {
            plain[at + byte] = static_cast<uint8_t>(opened[byte] ^ chain[byte]);
        }
        chain = block;
    }
    const uint8_t padding = plain.back();
    if (padding == 0 || padding > 16 || padding > plain.size()) {
        return false;
    }
    for (size_t at = plain.size() - padding; at < plain.size(); at++) {
        if (plain[at] != padding) {
            return false;
        }
    }
    plain.resize(plain.size() - padding);
    data = std::move(plain);
    return true;
}

} // namespace ol::loader
