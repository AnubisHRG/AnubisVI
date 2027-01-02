#include "check.hpp"

#include "ol_loader/tv_net.hpp"

#include <string>
#include <vector>

using namespace ol::loader;

TEST(readsPlainAddresses) {
    TvUrl url;
    CHECK(parseTvUrl("https://Example.Invalid/news/index.m3u8?token=abc", url));
    CHECK(url.https);
    CHECK_EQUAL(url.host, "example.invalid");
    CHECK_EQUAL(url.port, 443);
    CHECK_EQUAL(url.path, "/news/index.m3u8?token=abc");
    CHECK_EQUAL(tvUrlHostHeader(url), "example.invalid");

    CHECK(parseTvUrl("http://192.168.1.9:8080", url));
    CHECK(!url.https);
    CHECK_EQUAL(url.host, "192.168.1.9");
    CHECK_EQUAL(url.port, 8080);
    CHECK_EQUAL(url.path, "/");
    CHECK_EQUAL(tvUrlHostHeader(url), "192.168.1.9:8080");

    CHECK(parseTvUrl("http://example.invalid?live=1", url));
    CHECK_EQUAL(url.path, "/?live=1");
    CHECK_EQUAL(url.port, 80);

    /* An explicit default port is still the default port, and the fragment is dropped. */
    CHECK(parseTvUrl("https://example.invalid:443/a.m3u8#part", url));
    CHECK_EQUAL(url.port, 443);
    CHECK_EQUAL(url.path, "/a.m3u8");
    CHECK_EQUAL(tvUrlHostHeader(url), "example.invalid");
}

TEST(readsIpv6Addresses) {
    TvUrl url;
    CHECK(parseTvUrl("http://[::1]:8080/tv.m3u8", url));
    CHECK_EQUAL(url.host, "::1");
    CHECK_EQUAL(url.port, 8080);
    CHECK_EQUAL(tvUrlHostHeader(url), "[::1]:8080");

    CHECK(parseTvUrl("https://[2001:DB8::1]/tv.m3u8", url));
    CHECK_EQUAL(url.host, "2001:db8::1");
    CHECK_EQUAL(url.port, 443);
    CHECK_EQUAL(tvUrlHostHeader(url), "[2001:db8::1]");

    CHECK(!parseTvUrl("http://::1/tv.m3u8", url));      /* brackets are not optional */
    CHECK(!parseTvUrl("http://[::1/tv.m3u8", url));     /* nor is the closing one */
    CHECK(!parseTvUrl("http://[fe80::1%eth0]/x", url)); /* no zone ids */
}

TEST(refusesAddressesItCannotFetch) {
    TvUrl url;
    CHECK(!parseTvUrl("", url));
    CHECK(!parseTvUrl("example.invalid/news.m3u8", url));        /* no scheme */
    CHECK(!parseTvUrl("//example.invalid/news.m3u8", url));      /* still no scheme */
    CHECK(!parseTvUrl("ftp://example.invalid/news.m3u8", url));  /* not ours to fetch */
    CHECK(!parseTvUrl("https:///news.m3u8", url));               /* no host */
    CHECK(!parseTvUrl("https://user:secret@example.invalid/x", url));
    CHECK(!parseTvUrl("https://example.invalid:0/x", url));
    CHECK(!parseTvUrl("https://example.invalid:65536/x", url));
    CHECK(!parseTvUrl("https://example.invalid:https/x", url));
    CHECK(!parseTvUrl("https://exam ple.invalid/x", url));
    CHECK(!parseTvUrl("https://example..invalid/x", url));
    CHECK(!parseTvUrl("https://example.invalid/a b.m3u8", url));
    CHECK(url.host.empty()); /* a refusal leaves it reset */
}

TEST(resolvesAddressesAgainstABase) {
    const std::string base = "https://example.invalid/news/live/index.m3u8?token=old";
    CHECK_EQUAL(resolveTvUrl(base, "chunk1.ts"), "https://example.invalid/news/live/chunk1.ts");
    CHECK_EQUAL(resolveTvUrl(base, "chunk1.ts?token=new"),
                "https://example.invalid/news/live/chunk1.ts?token=new");
    CHECK_EQUAL(resolveTvUrl(base, "./chunk1.ts"), "https://example.invalid/news/live/chunk1.ts");
    CHECK_EQUAL(resolveTvUrl(base, "../chunk1.ts"), "https://example.invalid/news/chunk1.ts");
    CHECK_EQUAL(resolveTvUrl(base, "../../chunk1.ts"), "https://example.invalid/chunk1.ts");
    CHECK_EQUAL(resolveTvUrl(base, "../../../chunk1.ts"), "https://example.invalid/chunk1.ts");
    CHECK_EQUAL(resolveTvUrl(base, "a/./b/../c.ts"), "https://example.invalid/news/live/a/c.ts");
    CHECK_EQUAL(resolveTvUrl(base, "/sport/index.m3u8"), "https://example.invalid/sport/index.m3u8");
    CHECK_EQUAL(resolveTvUrl(base, "/sport/../news/x.ts"), "https://example.invalid/news/x.ts");
    CHECK_EQUAL(resolveTvUrl(base, "?token=new"), "https://example.invalid/news/live/index.m3u8?token=new");
    CHECK_EQUAL(resolveTvUrl(base, ""), "https://example.invalid/news/live/index.m3u8?token=old");
    CHECK_EQUAL(resolveTvUrl(base, "#later"), "https://example.invalid/news/live/index.m3u8?token=old");
    CHECK_EQUAL(resolveTvUrl(base, "//cdn.invalid:8443/x.ts"), "https://cdn.invalid:8443/x.ts");
    CHECK_EQUAL(resolveTvUrl(base, "http://other.invalid/x.ts"), "http://other.invalid/x.ts");
    CHECK_EQUAL(resolveTvUrl(base, "HTTPS://OTHER.invalid:443/x.ts"), "https://other.invalid/x.ts");
    CHECK_EQUAL(resolveTvUrl("http://example.invalid", "x.ts"), "http://example.invalid/x.ts");
    CHECK_EQUAL(resolveTvUrl(base, "ftp://other.invalid/x.ts"), "");
    CHECK_EQUAL(resolveTvUrl("not an address", "x.ts"), "");
}

TEST(readsAnHttpHead) {
    TvHttpHead head;
    const std::string bytes = "HTTP/1.1 200 OK\r\n"
                              "Content-Type: application/vnd.apple.mpegurl\r\n"
                              "Content-Length: 1234\r\n"
                              "\r\n"
                              "#EXTM3U\n";
    CHECK(parseTvHttpHead(bytes, head));
    CHECK_EQUAL(head.status, 200);
    CHECK_EQUAL(head.contentLength, int64_t{1234});
    CHECK(!head.chunked);
    CHECK(!head.gzip);
    CHECK(head.location.empty());
    CHECK_EQUAL(head.headBytes, bytes.size() - 8);
    CHECK_EQUAL(bytes.substr(head.headBytes), "#EXTM3U\n");
}

TEST(readsRedirectChunkedAndGzipHeads) {
    TvHttpHead head;
    CHECK(parseTvHttpHead("HTTP/1.1 302 Found\r\nLocation: /news/live.m3u8?token=abc\r\n"
                          "Content-Length: 0\r\n\r\n",
                          head));
    CHECK_EQUAL(head.status, 302);
    CHECK_EQUAL(head.location, "/news/live.m3u8?token=abc");

    CHECK(parseTvHttpHead("HTTP/1.1 200 OK\nTransfer-Encoding: gzip, chunked\n"
                          "Content-Encoding: gzip\n\nbody",
                          head));
    CHECK(head.chunked);
    CHECK(head.gzip);
    CHECK_EQUAL(head.contentLength, int64_t{-1});

    CHECK(parseTvHttpHead("HTTP/1.0 404 Not Found\r\n\r\n", head));
    CHECK_EQUAL(head.status, 404);
    CHECK_EQUAL(head.contentLength, int64_t{-1});

    /* The same length said twice, in a header and in a list, is still one length. */
    CHECK(parseTvHttpHead("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 5, 5\r\n\r\n", head));
    CHECK_EQUAL(head.contentLength, int64_t{5});
}

TEST(refusesHeadsThatAreNotWholeOrNotHeads) {
    TvHttpHead head;
    CHECK(!parseTvHttpHead("", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n", head)); /* not whole yet */
    CHECK(!parseTvHttpHead("hello\r\n\r\n", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 99 Odd\r\n\r\n", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 200 OK\r\nnot a header\r\n\r\n", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 200 OK\r\n folded\r\n\r\n", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 200 OK\r\nContent-Length: five\r\n\r\n", head));
    CHECK(!parseTvHttpHead("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\n", head));
    CHECK_EQUAL(head.status, 0); /* a refusal leaves it reset */
}

TEST(undoesChunkedBodies) {
    std::vector<uint8_t> out;
    CHECK(decodeTvChunked("4\r\nWiki\r\n5;name=value\r\npedia\r\n0\r\nX-Trailer: done\r\n\r\n", out, 1024));
    CHECK_EQUAL(std::string(out.begin(), out.end()), "Wikipedia");

    CHECK(decodeTvChunked("A\n0123456789\n0\n\n", out, 1024)); /* bare LF, capital hex */
    CHECK_EQUAL(out.size(), size_t{10});

    CHECK(decodeTvChunked("0\r\n\r\n", out, 1024));
    CHECK(out.empty());

    /* The connection closes after the answer, so no final empty line is whole enough. */
    CHECK(decodeTvChunked("3\r\nabc\r\n0\r\n", out, 1024));
    CHECK_EQUAL(std::string(out.begin(), out.end()), "abc");
}

TEST(refusesChunkedBodiesThatDoNotFitOrDoNotRead) {
    std::vector<uint8_t> out;
    CHECK(!decodeTvChunked("4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n", out, 8)); /* past the bound */
    CHECK(out.empty());
    CHECK(!decodeTvChunked("100\r\nshort\r\n0\r\n\r\n", out, 16)); /* one chunk past the bound */
    CHECK(!decodeTvChunked("4\r\nWi", out, 1024));                 /* cut short */
    CHECK(!decodeTvChunked("zz\r\nWiki\r\n0\r\n\r\n", out, 1024));
    CHECK(!decodeTvChunked("4\r\nWikiXX0\r\n\r\n", out, 1024)); /* no line ending after the bytes */
    CHECK(!decodeTvChunked("", out, 1024));
    CHECK(out.empty());
}

TEST(writesTheGetRequest) {
    TvUrl url;
    CHECK(parseTvUrl("https://example.invalid:8443/news/index.m3u8?token=abc", url));
    CHECK_EQUAL(tvHttpRequest(url, "AnubisVI/0.7"),
                "GET /news/index.m3u8?token=abc HTTP/1.1\r\n"
                "Host: example.invalid:8443\r\n"
                "User-Agent: AnubisVI/0.7\r\n"
                "Accept: */*\r\n"
                "Accept-Encoding: identity\r\n"
                "Connection: close\r\n"
                "\r\n");

    CHECK(parseTvUrl("http://[::1]/x", url));
    CHECK(tvHttpRequest(url, "").find("Host: [::1]\r\n") != std::string::npos);
    CHECK(tvHttpRequest(url, "").find("User-Agent: AnubisVI\r\n") != std::string::npos);

    /* A user agent cannot smuggle in a header of its own. */
    const std::string request = tvHttpRequest(url, "mine\r\nX-Smuggled: yes");
    CHECK(request.find("\r\nX-Smuggled") == std::string::npos);
}
