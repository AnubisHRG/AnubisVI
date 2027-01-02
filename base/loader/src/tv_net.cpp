#include "ol_loader/tv_net.hpp"

#include <algorithm>
#include <cctype>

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
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
                             text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

/* Spaces, controls and backslashes have no place in an address we are willing to fetch. */
bool hasBadBytes(std::string_view text) {
    for (const char letter : text) {
        const auto byte = static_cast<uint8_t>(letter);
        if (byte <= ' ' || byte == 0x7f || letter == '\\') {
            return true;
        }
    }
    return false;
}

uint16_t defaultPort(bool https) {
    return https ? 443 : 80;
}

/* A host name or IPv4 address: letters, digits, hyphens and dots, no empty label in the
 * middle. A trailing dot (the root of a full name) is allowed and kept. Underscores turn up
 * in real host names often enough that refusing them would lose channels. */
bool isHostName(std::string_view host) {
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.front() == '-') {
        return false;
    }
    size_t label = 0;
    for (size_t at = 0; at < host.size(); at++) {
        const char letter = host[at];
        const bool letterOrDigit = std::isalnum(static_cast<uint8_t>(letter)) != 0;
        if (letter == '.') {
            if (label == 0) {
                return false; /* ".." or a leading dot, already refused above */
            }
            label = 0;
        } else if (letterOrDigit || letter == '-' || letter == '_') {
            if (label == 0 && letter == '-') {
                return false;
            }
            label++;
            if (label > 63) {
                return false;
            }
        } else {
            return false;
        }
    }
    return label != 0 || host.back() == '.';
}

/* The inside of "[...]": hex groups and colons, maybe an IPv4 tail. Checked loosely on
 * purpose — the resolver has the last word — but it must at least look like IPv6. */
bool isIpv6(std::string_view host) {
    if (host.empty() || host.size() > 45 || host.find(':') == std::string_view::npos) {
        return false;
    }
    for (const char letter : host) {
        if (std::isxdigit(static_cast<uint8_t>(letter)) == 0 && letter != ':' && letter != '.') {
            return false; /* no zone ids ("%eth0") either; they mean nothing to a channel */
        }
    }
    return host.find(":::") == std::string_view::npos;
}

/* A port as written, or -1. An empty port ("host:/path") is the scheme's own, as the
 * standard allows; 0 and anything past 65535 are refused. */
int readPort(std::string_view text, bool https) {
    if (text.empty()) {
        return defaultPort(https);
    }
    int port = 0;
    for (const char letter : text) {
        if (std::isdigit(static_cast<uint8_t>(letter)) == 0) {
            return -1;
        }
        port = port * 10 + (letter - '0');
        if (port > 65535) {
            return -1;
        }
    }
    return port == 0 ? -1 : port;
}

/* The address written out plainly, as resolveTvUrl answers. */
std::string written(const TvUrl &url) {
    std::string text = url.https ? "https://" : "http://";
    text += tvUrlHostHeader(url);
    text += url.path.empty() ? "/" : url.path;
    return text;
}

/* "." and ".." worked out of a path, the way RFC 3986 says: "/a/b/../c" is "/a/c", and a
 * ".." at the root stays at the root. The query is not part of the path here. */
std::string withoutDots(std::string_view path) {
    std::string done;
    while (!path.empty()) {
        if (path.starts_with("../")) {
            path.remove_prefix(3);
        } else if (path.starts_with("./")) {
            path.remove_prefix(2);
        } else if (path.starts_with("/./")) {
            path.remove_prefix(2); /* keep the slash */
        } else if (path == "/.") {
            path = "/";
        } else if (path.starts_with("/../")) {
            path.remove_prefix(3);
            if (const size_t slash = done.rfind('/'); slash != std::string::npos) {
                done.erase(slash);
            }
        } else if (path == "/..") {
            path = "/";
            if (const size_t slash = done.rfind('/'); slash != std::string::npos) {
                done.erase(slash);
            }
        } else if (path == "." || path == "..") {
            path = {};
        } else {
            /* One whole part of the path, with its leading slash if it has one. */
            const size_t start = path.front() == '/' ? 1 : 0;
            const size_t slash = path.find('/', start);
            const size_t take = slash == std::string_view::npos ? path.size() : slash;
            done += path.substr(0, take);
            path.remove_prefix(take);
        }
    }
    return done.empty() ? "/" : done;
}

/* Whether `ref` begins with a scheme ("https:", "mailto:"), and where the scheme ends. */
size_t schemeEnd(std::string_view ref) {
    if (ref.empty() || std::isalpha(static_cast<uint8_t>(ref.front())) == 0) {
        return std::string_view::npos;
    }
    for (size_t at = 1; at < ref.size(); at++) {
        const char letter = ref[at];
        if (letter == ':') {
            return at;
        }
        if (std::isalnum(static_cast<uint8_t>(letter)) == 0 && letter != '+' && letter != '-' && letter != '.') {
            return std::string_view::npos;
        }
    }
    return std::string_view::npos;
}

} // namespace

bool parseTvUrl(std::string_view text, TvUrl &url) {
    url = TvUrl{};
    text = trimmed(text);
    if (text.empty() || text.size() > mostTvUrlBytes || hasBadBytes(text)) {
        return false;
    }
    if (const size_t hash = text.find('#'); hash != std::string_view::npos) {
        text = text.substr(0, hash); /* the fragment is for the reader, not the server */
    }
    const size_t colon = schemeEnd(text);
    if (colon == std::string_view::npos || !text.substr(colon).starts_with("://")) {
        return false;
    }
    const std::string_view scheme = text.substr(0, colon);
    bool https = false;
    if (sameWord(scheme, "https")) {
        https = true;
    } else if (!sameWord(scheme, "http")) {
        return false;
    }
    std::string_view rest = text.substr(colon + 3);
    const size_t slash = rest.find_first_of("/?");
    const std::string_view authority = rest.substr(0, slash == std::string_view::npos ? rest.size() : slash);
    std::string_view path = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash);
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        return false; /* no host, or a user name we will not quietly drop */
    }

    std::string_view host;
    std::string_view portText;
    bool bracketed = false;
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            return false;
        }
        host = authority.substr(1, close - 1);
        bracketed = true;
        const std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') {
                return false;
            }
            portText = after.substr(1);
        }
    } else {
        const size_t portColon = authority.rfind(':');
        host = portColon == std::string_view::npos ? authority : authority.substr(0, portColon);
        portText = portColon == std::string_view::npos ? std::string_view{} : authority.substr(portColon + 1);
        if (host.find(':') != std::string_view::npos) {
            return false; /* an IPv6 address without its brackets */
        }
    }
    if (bracketed ? !isIpv6(host) : !isHostName(host)) {
        return false;
    }
    const int port = readPort(portText, https);
    if (port < 0) {
        return false;
    }

    url.https = https;
    url.host.reserve(host.size());
    for (const char letter : host) {
        url.host += lowered(letter);
    }
    url.port = static_cast<uint16_t>(port);
    if (path.empty()) {
        url.path = "/";
    } else if (path.front() == '?') {
        url.path = "/" + std::string(path);
    } else {
        url.path = std::string(path);
    }
    return true;
}

std::string resolveTvUrl(const std::string &base, std::string_view ref) {
    TvUrl baseUrl;
    if (!parseTvUrl(base, baseUrl)) {
        return {};
    }
    ref = trimmed(ref);
    if (const size_t hash = ref.find('#'); hash != std::string_view::npos) {
        ref = ref.substr(0, hash);
    }
    if (ref.empty() || hasBadBytes(ref)) {
        return ref.empty() ? written(baseUrl) : std::string{};
    }
    if (schemeEnd(ref) != std::string_view::npos) {
        TvUrl absolute;
        return parseTvUrl(ref, absolute) ? written(absolute) : std::string{};
    }

    /* The query rides along untouched; dots are worked out of the path alone. */
    std::string_view refPath = ref;
    std::string_view query;
    if (const size_t mark = ref.find('?'); mark != std::string_view::npos) {
        refPath = ref.substr(0, mark);
        query = ref.substr(mark);
    }
    std::string path;
    if (ref.starts_with("//")) {
        TvUrl other;
        const std::string whole = std::string(baseUrl.https ? "https:" : "http:") + std::string(ref);
        if (!parseTvUrl(whole, other)) {
            return {};
        }
        other.path = withoutDots(other.path.substr(0, other.path.find('?'))) +
                     (other.path.find('?') == std::string::npos ? "" : other.path.substr(other.path.find('?')));
        return written(other);
    }
    if (refPath.empty()) {
        path = baseUrl.path.substr(0, baseUrl.path.find('?')); /* "?query": same path, new query */
    } else if (refPath.front() == '/') {
        path = withoutDots(refPath);
    } else {
        const std::string_view basePath = std::string_view(baseUrl.path).substr(0, baseUrl.path.find('?'));
        const size_t slash = basePath.rfind('/');
        const std::string_view folder = slash == std::string_view::npos ? "/" : basePath.substr(0, slash + 1);
        path = withoutDots(std::string(folder) + std::string(refPath));
    }
    TvUrl done = baseUrl;
    done.path = path + std::string(query);
    return written(done);
}

std::string tvUrlHostHeader(const TvUrl &url) {
    std::string header;
    if (url.host.find(':') != std::string::npos) {
        header = "[" + url.host + "]";
    } else {
        header = url.host;
    }
    if (url.port != 0 && url.port != defaultPort(url.https)) {
        header += ":" + std::to_string(url.port);
    }
    return header;
}

namespace {

/* One line of a head or a chunked body: where it ends, and the line without its ending.
 * False while no whole line is there yet. */
bool nextLine(std::string_view bytes, size_t &at, std::string_view &line) {
    const size_t end = bytes.find('\n', at);
    if (end == std::string_view::npos) {
        return false;
    }
    line = bytes.substr(at, end - at);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    at = end + 1;
    return true;
}

bool isHeaderName(std::string_view name) {
    if (name.empty()) {
        return false;
    }
    for (const char letter : name) {
        if (std::isalnum(static_cast<uint8_t>(letter)) == 0 &&
            std::string_view("!#$%&'*+-.^_`|~").find(letter) == std::string_view::npos) {
            return false;
        }
    }
    return true;
}

/* Whether a comma list ("gzip, deflate") names `word`, whole. */
bool listNames(std::string_view list, std::string_view word) {
    while (!list.empty()) {
        const size_t comma = list.find(',');
        const std::string_view part = trimmed(list.substr(0, comma == std::string_view::npos ? list.size() : comma));
        /* A part may carry ";q=..." or the like; the name is what comes before it. */
        if (sameWord(trimmed(part.substr(0, part.find(';'))), word)) {
            return true;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        list.remove_prefix(comma + 1);
    }
    return false;
}

/* A whole number as a header writes it, or -1. Nothing but digits, and not absurd. */
int64_t readCount(std::string_view text) {
    text = trimmed(text);
    if (text.empty()) {
        return -1;
    }
    int64_t value = 0;
    for (const char letter : text) {
        if (std::isdigit(static_cast<uint8_t>(letter)) == 0) {
            return -1;
        }
        if (value > (int64_t{1} << 58)) {
            return -1; /* longer than any body we would take; also keeps the sum from wrapping */
        }
        value = value * 10 + (letter - '0');
    }
    return value;
}

} // namespace

bool parseTvHttpHead(std::string_view bytes, TvHttpHead &head) {
    head = TvHttpHead{};
    size_t at = 0;
    std::string_view line;
    if (!nextLine(bytes, at, line)) {
        return false;
    }
    /* "HTTP/1.1 200 OK" — the reason after the number is the server's own words. */
    if (!line.starts_with("HTTP/") || line.size() < 12 || std::isdigit(static_cast<uint8_t>(line[5])) == 0 ||
        line[6] != '.' || std::isdigit(static_cast<uint8_t>(line[7])) == 0 || line[8] != ' ') {
        head = TvHttpHead{};
        return false;
    }
    const std::string_view statusText = line.substr(9, 3);
    if (statusText.size() != 3 ||
        !std::ranges::all_of(statusText, [](char c) { return std::isdigit(static_cast<uint8_t>(c)) != 0; }) ||
        (line.size() > 12 && line[12] != ' ')) {
        head = TvHttpHead{};
        return false;
    }
    head.status = (statusText[0] - '0') * 100 + (statusText[1] - '0') * 10 + (statusText[2] - '0');
    if (head.status < 100 || head.status > 599) {
        head = TvHttpHead{};
        return false;
    }

    bool sawLength = false;
    while (true) {
        if (at > mostTvHttpHeadBytes || !nextLine(bytes, at, line)) {
            head = TvHttpHead{};
            return false; /* not whole yet, or longer than a head has any business being */
        }
        if (line.empty()) {
            break;
        }
        if (line.front() == ' ' || line.front() == '\t' || line.find('\0') != std::string_view::npos) {
            head = TvHttpHead{};
            return false; /* a folded line, or a NUL: not a head we trust */
        }
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || !isHeaderName(line.substr(0, colon))) {
            head = TvHttpHead{};
            return false;
        }
        const std::string_view name = line.substr(0, colon);
        const std::string_view value = trimmed(line.substr(colon + 1));
        if (sameWord(name, "location")) {
            if (head.location.empty()) {
                head.location = std::string(value);
            }
        } else if (sameWord(name, "transfer-encoding")) {
            head.chunked = head.chunked || listNames(value, "chunked");
        } else if (sameWord(name, "content-encoding")) {
            head.gzip = head.gzip || listNames(value, "gzip") || listNames(value, "x-gzip");
        } else if (sameWord(name, "content-length")) {
            /* Written twice it must say the same thing twice, here or in one comma list. */
            std::string_view rest = value;
            while (true) {
                const size_t comma = rest.find(',');
                const int64_t count =
                    readCount(rest.substr(0, comma == std::string_view::npos ? rest.size() : comma));
                if (count < 0 || (sawLength && count != head.contentLength)) {
                    head = TvHttpHead{};
                    return false;
                }
                head.contentLength = count;
                sawLength = true;
                if (comma == std::string_view::npos) {
                    break;
                }
                rest.remove_prefix(comma + 1);
            }
        }
    }
    if (at > mostTvHttpHeadBytes) {
        head = TvHttpHead{};
        return false;
    }
    head.headBytes = at;
    return true;
}

bool decodeTvChunked(std::string_view body, std::vector<uint8_t> &out, size_t maxBytes) {
    out.clear();
    size_t at = 0;
    while (true) {
        std::string_view line;
        if (!nextLine(body, at, line)) {
            out.clear();
            return false;
        }
        /* The size in hex, then maybe ";extensions" we have no use for. */
        const std::string_view sizeText = trimmed(line.substr(0, line.find(';')));
        if (sizeText.empty() || sizeText.size() > 16) {
            out.clear();
            return false;
        }
        uint64_t size = 0;
        for (const char letter : sizeText) {
            if (std::isxdigit(static_cast<uint8_t>(letter)) == 0) {
                out.clear();
                return false;
            }
            const int digit = std::isdigit(static_cast<uint8_t>(letter)) != 0
                                  ? letter - '0'
                                  : lowered(letter) - 'a' + 10;
            size = size * 16 + static_cast<uint64_t>(digit);
            if (size > maxBytes) {
                out.clear();
                return false; /* this one chunk alone is already too much */
            }
        }
        if (size == 0) {
            /* Trailers, if any, then an empty line. The connection closes after the answer,
             * so a body that simply ends here — no empty line — is whole enough. */
            while (at < body.size()) {
                if (!nextLine(body, at, line)) {
                    break;
                }
                if (line.empty()) {
                    break;
                }
                if (line.find(':') == std::string_view::npos) {
                    out.clear();
                    return false;
                }
            }
            return true;
        }
        if (size > maxBytes - out.size() || body.size() - at < size) {
            out.clear();
            return false;
        }
        const auto *first = reinterpret_cast<const uint8_t *>(body.data() + at);
        out.insert(out.end(), first, first + size);
        at += static_cast<size_t>(size);
        /* The line ending after the chunk's bytes: CRLF, or a bare LF from a lax server. */
        if (at < body.size() && body[at] == '\r') {
            at++;
        }
        if (at >= body.size() || body[at] != '\n') {
            out.clear();
            return false;
        }
        at++;
    }
}

std::string tvHttpRequest(const TvUrl &url, std::string_view userAgent) {
    std::string path = url.path.empty() ? "/" : url.path;
    if (path.front() != '/') {
        path = "/" + path;
    }
    std::string agent;
    for (const char letter : trimmed(userAgent)) {
        const auto byte = static_cast<uint8_t>(letter);
        if (byte >= ' ' && byte != 0x7f) {
            agent += letter;
        }
    }
    if (agent.empty()) {
        agent = "AnubisVI";
    }
    return "GET " + path + " HTTP/1.1\r\n" + "Host: " + tvUrlHostHeader(url) + "\r\n" +
           "User-Agent: " + agent + "\r\n" + "Accept: */*\r\n" + "Accept-Encoding: identity\r\n" +
           "Connection: close\r\n\r\n";
}

} // namespace ol::loader
