#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "core/tv_box.hpp"

namespace ol::loader {

/*
 * One playing session's network control: shared between the worker fetching and the serve
 * loop that may stop it. `interrupt()` makes any stage give up at once — the stopping flag
 * for the waits that poll it, shutdown() for a socket already in a call, and the resolver
 * abort for a lookup in flight — so stop/switch never waits out a network timeout and
 * never joins a wedged worker. The stage fields are what the Status rows show, live.
 */
struct TvNetControl {
    std::atomic<bool> stopping{false};
    std::atomic<int> activeFd{-1};    /* the socket in use, -1 for none; worker-owned */
    std::atomic<int> resolverId{-1};  /* a sceNetResolver in flight, -1 for none */
    std::atomic<uint32_t> stage{0};   /* TvBox::NetStage */
    std::atomic<int64_t> stageSinceMs{0};
    std::atomic<uint32_t> attempt{0};
    std::atomic<uint32_t> redirect{0};
    std::atomic<int32_t> lastError{0}; /* errno, gai or BearSSL error of the last failure */
    std::atomic<uint32_t> fetchBytes{0};
    std::atomic<uint32_t> segmentsFetched{0}; /* live during Opening, unlike engine counters */
    std::atomic<uint32_t> kilobytesFetched{0};
    std::atomic<uint32_t> fetchCount{0}; /* fetches started, redirects included */

    void setStage(TvBox::NetStage next);
    void interrupt(); /* stop now: flag + socket shutdown + resolver abort */
    [[nodiscard]] bool stopped() const { return stopping.load(); }
    [[nodiscard]] int64_t stageAgeMs() const;
};

/* One fetched address: a playlist, a key, or a segment. Bounded, always. */
struct TvFetch {
    bool ok = false;
    TvBox::PlayError error = TvBox::PlayError::None;
    int status = 0;
    std::string finalUrl; /* after redirects; relative addresses resolve against this */
    std::vector<uint8_t> body;
};

/*
 * Fetches one http or https address whole, following redirects. HTTPS is BearSSL with the
 * Mozilla trust anchors vendored beside it: the certificate chain and the host name are
 * checked, always; there is no switch to turn that off. `timeoutMs` is a hard total for
 * the whole fetch, redirects included, and no stage (DNS, connect, TLS, head, body) may
 * idle past its own bound either: a drip of one byte at a time is a stall, not progress.
 * `control`, when given, interrupts the fetch at any stage and carries the live stage
 * for the Status rows. `bytesFetched`, when given, counts body bytes.
 */
TvFetch fetchTvUrl(const std::string &url, size_t maxBytes, TvNetControl *control, int timeoutMs = 20000,
                   std::atomic<uint64_t> *bytesFetched = nullptr);

} // namespace ol::loader
