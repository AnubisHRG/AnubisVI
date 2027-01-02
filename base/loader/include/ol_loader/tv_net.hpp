#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ol::loader {

/*
 * The text side of fetching a channel: addresses and HTTP messages, read and written as plain
 * strings. Nothing here opens a socket or speaks TLS; the caller fetches the bytes and hands
 * them over, so all of this can be tested without a network.
 */

/* The bounds an address and an HTTP head are read within, however they were made. */
inline constexpr size_t mostTvUrlBytes = 8192;
inline constexpr size_t mostTvHttpHeadBytes = 64 * 1024;

/*
 * One http or https address, taken apart. `host` is lower case and, for an IPv6 address,
 * without its brackets ("::1"); `port` is always the port to connect to, the scheme's own
 * when the address did not name one. `path` is what goes on the request line: it starts with
 * '/' and carries the query, if any. A fragment is never kept; it is not sent to a server.
 */
struct TvUrl {
    bool https = false;
    std::string host;
    uint16_t port = 0;
    std::string path;
};

/*
 * Read an address. Only http and https, only with a host: a name, an IPv4 address, or an
 * IPv6 address in brackets. An address with a user name in it ("https://user@host/") is
 * refused rather than quietly dropping the user name, and so is one with spaces, a bad port,
 * or no scheme. On refusal `url` is left reset.
 */
bool parseTvUrl(std::string_view text, TvUrl &url);

/*
 * The address `ref` means next to `base`: an absolute address stands, "//host/path" keeps the
 * base's scheme, "/path" keeps its host, "?query" keeps its path, and anything else is taken
 * from the folder the base's path is in, with "." and ".." worked out. An empty `ref` is the
 * base itself. The answer is written plainly — lower-case scheme and host, no default port,
 * no fragment — or is "" when either side cannot be read as an http/https address.
 */
std::string resolveTvUrl(const std::string &base, std::string_view ref);

/* The Host header's value for an address: the host, bracketed when IPv6, with ":port" only
 * when the port is not the scheme's own. */
std::string tvUrlHostHeader(const TvUrl &url);

/* What the head of an HTTP answer says. `headBytes` is where the body starts in the bytes
 * the head was read from; `contentLength` is -1 when the answer did not say. */
struct TvHttpHead {
    int status = 0;
    std::string location; /* where a redirect points, as written; resolve it against the address asked for */
    bool chunked = false;
    int64_t contentLength = -1;
    bool gzip = false; /* the body is gzip-encoded and must be undone before it is read */
    size_t headBytes = 0;
};

/*
 * Read the head of an HTTP answer from the first bytes of it. False while the head is not
 * whole yet, and false for a head that is not one: the caller, reading until the server
 * closes, tells the two apart by whether more bytes can still come. Lines may end CRLF or
 * just LF. On refusal `head` is left reset.
 */
bool parseTvHttpHead(std::string_view bytes, TvHttpHead &head);

/*
 * Undo chunked transfer coding: the body a chunked answer carries, gathered whole. Chunk
 * extensions and trailers are read past. False for a body that is cut short, is not chunked
 * text, or would grow past `maxBytes`; then `out` is left empty, never half a body.
 */
bool decodeTvChunked(std::string_view body, std::vector<uint8_t> &out, size_t maxBytes);

/*
 * The GET request for an address, ready to send. It asks for the body as it is
 * (Accept-Encoding: identity) and for the connection to close after the answer, so the end
 * of the body is never in doubt. An empty user agent is sent as "AnubisVI"; a user agent
 * with line breaks in it has them taken out, so it cannot smuggle in another header.
 */
std::string tvHttpRequest(const TvUrl &url, std::string_view userAgent);

} // namespace ol::loader
