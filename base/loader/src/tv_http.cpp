#include "ol_loader/tv_http.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <utility>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "ol_loader/log.hpp"
#include "ol_loader/socket.hpp"
#include "ol_loader/tv_net.hpp"

/*
 * Fetching a channel's playlist, key and segments. Plain HTTP is the socket the loader already
 * knows, turned around: resolve, connect, ask, read. HTTPS wraps that socket in BearSSL, with
 * the Mozilla trust anchors vendored in base/third_party/bearssl and the host name checked.
 *
 * Every stage is bounded twice: a hard total for the whole fetch (redirects included) and an
 * idle bound per stage, so neither a silent server nor a one-byte drip can hold Opening open.
 * Rotana Classic hung there for minutes with no error while other channels played: the old
 * deadline refreshed on any byte and DNS/entropy sat outside it entirely. Stop interrupts
 * any stage through TvNetControl (flag + shutdown + resolver abort), and the live stage is
 * published for the Status rows, so a screenshot names where a fetch is stuck.
 */

extern "C" {
#include <bearssl/inc/bearssl.h>
#include <bearssl/trust_anchors.h>
#ifdef OL_PAYLOAD
/* libSceNet, already linked. No header ships in the SDK; these are its declarations
 * (sdk libc/shared/netdb.c). sceNetCtlInit must never be called from a payload. */
int sceNetInit(void);
int sceNetPoolCreate(const char *name, int size, int flags);
int sceNetPoolDestroy(int pool);
int sceNetResolverCreate(const char *name, int pool, int flags);
int sceNetResolverDestroy(int rid);
int sceNetResolverStartNtoa(int rid, const char *hostname, in_addr_t *addr, int timeout, int retry, int flags);
int sceNetResolverAbort(int rid, int flags);
int *sceNetErrnoLoc(void);
#endif
}

namespace ol::loader {

namespace {

constexpr int mostRedirects = 5;
constexpr size_t mostHeadBytes = 64 * 1024;
constexpr const char *userAgent = "AnubisVI/0.9.2 (PS5)";
constexpr int64_t dnsBudgetMs = 6000;
constexpr int64_t tcpBudgetMs = 6000;
constexpr int64_t tlsBudgetMs = 10000;
constexpr int64_t idleBudgetMs = 8000; /* no bytes for this long is a stall, drip or not */

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool stopped(const TvNetControl *control) {
    return control != nullptr && control->stopped();
}

void stage(TvNetControl *control, TvBox::NetStage next) {
    if (control != nullptr) {
        control->setStage(next);
    }
}

void noteError(TvNetControl *control, int32_t error) {
    if (control != nullptr && error != 0) {
        control->lastError.store(error);
    }
}

/* Waits until the socket can be read (or written), the deadline passes, or playing stops.
 * 100 ms slices, so stop is seen promptly even if shutdown() does not wake the poll. */
bool waitFor(const Socket &socket, bool writing, int64_t deadlineMs, TvNetControl *control) {
    while (!stopped(control)) {
        const int64_t left = deadlineMs - nowMs();
        if (left <= 0) {
            return false;
        }
        pollfd waiting = {.fd = socket.file(), .events = static_cast<short>(writing ? POLLOUT : POLLIN), .revents = 0};
        const int ready = poll(&waiting, 1, static_cast<int>(std::min<int64_t>(left, 100)));
        if (ready > 0) {
            if ((waiting.revents & (POLLERR | POLLNVAL)) != 0 && (waiting.revents & (POLLIN | POLLOUT)) == 0) {
                noteError(control, EIO);
                return false;
            }
            return true; /* POLLHUP too: the read that follows says end-of-stream honestly */
        }
        if (ready < 0 && errno != EINTR) {
            noteError(control, errno);
            return false;
        }
    }
    return false;
}

/* Host -> address, briefly: a channel fetches playlists and segments from one or two hosts,
 * and re-resolving for every segment is where a slow resolver multiplies. */
struct DnsCache {
    std::mutex lock;
    std::map<std::string, std::pair<in_addr_t, int64_t>> held;
};
DnsCache &dnsCache() {
    static DnsCache cache;
    return cache;
}

/* A cached address that just failed TCP/TLS is not tried again for 120 s: CDN edges
 * blackhole, and every retry reusing the dead edge is a stall that looks like TLS. */
void forgetHost(const std::string &host) {
    std::lock_guard lock(dnsCache().lock);
    dnsCache().held.erase(host);
}

bool resolveHost(const std::string &host, int64_t deadlineMs, TvNetControl *control, in_addr_t &address) {
    stage(control, TvBox::NetStage::Dns);
    in_addr numeric = {};
    if (inet_pton(AF_INET, host.c_str(), &numeric) == 1) {
        address = numeric.s_addr;
        return true;
    }
    {
        std::lock_guard lock(dnsCache().lock);
        const auto found = dnsCache().held.find(host);
        if (found != dnsCache().held.end() && nowMs() - found->second.second < 120000) {
            address = found->second.first;
            return true;
        }
    }
    const int64_t budget = std::min(deadlineMs, nowMs() + dnsBudgetMs);
    bool ok = false;
#ifdef OL_PAYLOAD
    /* The SDK's getaddrinfo resolves with timeout=0,retry=0: console defaults, no bound we
     * control, and no way to interrupt it. The resolver directly takes a timeout (micro-
     * seconds; 0 would mean the 1 s default) and can be aborted from the stop path. */
    static std::once_flag netOnce;
    std::call_once(netOnce, [] {
        const int rc = sceNetInit();
        log("tv: sceNetInit rc=", rc);
    });
    /* Unique per resolve: two workers switching channels created same-named pools. */
    static std::atomic<uint32_t> poolSeq{0};
    char poolName[24] = {};
    std::snprintf(poolName, sizeof poolName, "anubistv%u", poolSeq.fetch_add(1) % 1000);
    const int pool = sceNetPoolCreate(poolName, 0x4000, 0);
    const int rid = pool >= 0 ? sceNetResolverCreate(poolName, pool, 0) : -1;
    if (rid < 0) {
        noteError(control, -1003);
        log("tv: dns pool/resolver could not be made for ", host);
    }
    if (rid >= 0) {
        if (control != nullptr) {
            control->resolverId.store(rid);
        }
        in_addr_t resolved = 0;
        const int64_t leftUs = std::max<int64_t>(1000000, (budget - nowMs()) * 1000);
        const int rc = sceNetResolverStartNtoa(rid, host.c_str(), &resolved, static_cast<int>(leftUs), 1, 0);
        if (control != nullptr) {
            control->resolverId.store(-1);
        }
        if (rc == 0 && resolved != 0) {
            address = resolved;
            ok = true;
        } else {
            noteError(control, rc != 0 ? rc : *sceNetErrnoLoc());
            log("tv: dns ", host, " failed rc=", rc, " sce=", *sceNetErrnoLoc());
        }
        sceNetResolverDestroy(rid);
    }
    if (pool >= 0) {
        sceNetPoolDestroy(pool);
    }
#else
    /* Host tests: getaddrinfo on a sacrificial thread, waited on in slices against the
     * deadline and stopping; abandoned (leaked) if it outlives either. */
    struct Lookup {
        std::string host;
        std::atomic<bool> done{false};
        std::atomic<bool> ok{false};
        in_addr_t address = 0;
        int error = 0;
    };
    auto *lookup = new Lookup{.host = host};
    const auto entry = [](void *given) -> void * {
        auto *self = static_cast<Lookup *>(given);
        addrinfo hints = {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *found = nullptr;
        const int rc = getaddrinfo(self->host.c_str(), nullptr, &hints, &found);
        if (rc == 0 && found != nullptr) {
            self->address = reinterpret_cast<sockaddr_in *>(found->ai_addr)->sin_addr.s_addr;
            self->ok.store(true);
            freeaddrinfo(found);
        } else {
            self->error = rc;
        }
        self->done.store(true);
        return nullptr;
    };
    pthread_t thread{};
    if (pthread_create(&thread, nullptr, entry, lookup) == 0) {
        pthread_detach(thread);
        while (!lookup->done.load() && !stopped(control) && nowMs() < budget) {
            usleep(20000);
        }
        if (lookup->done.load()) {
            ok = lookup->ok.load();
            address = lookup->address;
            noteError(control, lookup->error);
            delete lookup;
        } /* else abandoned: it frees nothing and touches only its own Lookup */
    } else {
        delete lookup;
    }
#endif
    if (ok) {
        std::lock_guard lock(dnsCache().lock);
        dnsCache().held[host] = {address, nowMs()};
    }
    return ok && !stopped(control) && nowMs() < deadlineMs;
}

/* Resolves and connects, each inside its own bound. The socket is registered with the
 * control before connecting, so stop can shutdown() it mid-connect. */
Socket connectTo(const TvUrl &url, int64_t deadlineMs, TvNetControl *control, TvBox::PlayError &error) {
    in_addr_t address = 0;
    if (!resolveHost(url.host, deadlineMs, control, address)) {
        error = stopped(control) ? TvBox::PlayError::Offline : TvBox::PlayError::DnsFailed;
        return {};
    }
    stage(control, TvBox::NetStage::Tcp);
    Socket socket(::socket(AF_INET, SOCK_STREAM, 0));
    if (!socket || !prepare(socket)) {
        noteError(control, errno);
        error = TvBox::PlayError::TcpFailed;
        return {};
    }
    /* Belt and braces: even if O_NONBLOCK were accepted-but-ineffective on this stack,
     * no single syscall may wait longer than this. */
    timeval limit = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(socket.file(), SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(socket.file(), SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    if (control != nullptr) {
        control->activeFd.store(socket.file());
    }
    sockaddr_in where = {};
    where.sin_family = AF_INET;
    where.sin_port = htons(url.port);
    where.sin_addr.s_addr = address;
    const int64_t budget = std::min(deadlineMs, nowMs() + tcpBudgetMs);
    bool connected = ::connect(socket.file(), reinterpret_cast<sockaddr *>(&where), sizeof where) == 0;
    if (!connected && errno == EINPROGRESS && waitFor(socket, true, budget, control)) {
        int failed = 0;
        socklen_t size = sizeof failed;
        connected = getsockopt(socket.file(), SOL_SOCKET, SO_ERROR, &failed, &size) == 0 && failed == 0;
        noteError(control, failed);
    } else if (!connected) {
        noteError(control, errno);
    }
    if (!connected) {
        if (control != nullptr) {
            control->activeFd.store(-1);
        }
        error = stopped(control) ? TvBox::PlayError::Offline : TvBox::PlayError::TcpFailed;
        return {};
    }
    return socket;
}

/* Entropy for BearSSL. arc4random_buf is the SDK's own (sysctl KERN_ARND on console) and
 * cannot block on a device node the way the old /dev/urandom fread could; that open/read
 * sat unbounded between connect and ClientHello on every HTTPS fetch. */
void seedEntropy(br_ssl_engine_context *engine, TvNetControl *control) {
    stage(control, TvBox::NetStage::Entropy);
    uint8_t seed[64] = {};
    arc4random_buf(seed, sizeof seed);
    br_ssl_engine_inject_entropy(engine, seed, sizeof seed);
}

/* One connection, plain or secure, read and written whole pieces at a time. The secure
 * side drives the BearSSL engine directly instead of br_sslio: every iteration checks
 * the deadline and stopping, and a no-progress iteration is a failure, so the engine
 * can never spin without an I/O callback the way br_sslio's run_until can. */
struct Connection {
    Socket socket;
    int64_t totalDeadlineMs = 0; /* never refreshed */
    int64_t idleDeadlineMs = 0;  /* refreshed by real progress, capped by the total */
    int64_t handshakeDeadlineMs = 0; /* hard TLS bound: progress never extends it */
    TvNetControl *control = nullptr;
    bool secure = false;
    bool handshook = false;
    br_ssl_client_context client = {};
    br_x509_minimal_context x509 = {};
    uint8_t ioBuffer[BR_SSL_BUFSIZE_BIDI] = {};

    [[nodiscard]] int64_t deadline() const {
        int64_t bound = std::min(totalDeadlineMs, idleDeadlineMs);
        if (handshakeDeadlineMs != 0) {
            bound = std::min(bound, handshakeDeadlineMs);
        }
        return bound;
    }

    void progress() { idleDeadlineMs = std::min(totalDeadlineMs, nowMs() + idleBudgetMs); }

    int lowRead(uint8_t *data, size_t size) {
        while (waitFor(socket, false, deadline(), control)) {
            const ssize_t read = recv(socket.file(), data, size, 0);
            if (read > 0) {
                progress();
                return static_cast<int>(read);
            }
            if (read == 0) {
                noteError(control, -1001); /* EOF/reset: err=0 said nothing; this does */
                return -1;
            }
            if (!hasToWait()) {
                noteError(control, errno);
                return -1;
            }
        }
        return -1;
    }

    int lowWrite(const uint8_t *data, size_t size) {
        size_t sent = 0;
        while (sent < size && waitFor(socket, true, deadline(), control)) {
            const ssize_t wrote = send(socket.file(), data + sent, size - sent, sendFlags);
            if (wrote > 0) {
                sent += static_cast<size_t>(wrote);
                progress();
            } else if (wrote < 0 && !hasToWait()) {
                noteError(control, errno);
                return -1;
            }
        }
        return sent == size ? static_cast<int>(size) : -1;
    }

    /* One engine step: move records whichever way the engine wants. False on failure,
     * deadline, stopping, or an iteration that moved nothing. */
    bool pump() {
        const unsigned state = br_ssl_engine_current_state(&client.eng);
        if (state == BR_SSL_CLOSED) {
            noteError(control, br_ssl_engine_last_error(&client.eng));
            return false;
        }
        bool moved = false;
        if ((state & BR_SSL_SENDREC) != 0) {
            size_t size = 0;
            unsigned char *buf = br_ssl_engine_sendrec_buf(&client.eng, &size);
            if (buf != nullptr && size > 0) {
                if (lowWrite(buf, size) < 0) {
                    return false;
                }
                br_ssl_engine_sendrec_ack(&client.eng, size);
                moved = true;
            }
        }
        /* SENDREC must drain completely before any read: a client flight is several
         * records exposed one per ack, and the server sends nothing until it has them
         * all. Reading on the entry state's RECVREC deadlocked every handshake (tv10
         * e=9 after the idle deadline, BearSSL error 0). br_sslio re-checks state the
         * same way; callers loop pump(), so the next record goes next iteration. */
        const unsigned fresh = br_ssl_engine_current_state(&client.eng);
        if ((fresh & BR_SSL_SENDREC) == 0 && (fresh & BR_SSL_RECVREC) != 0) {
            size_t size = 0;
            unsigned char *buf = br_ssl_engine_recvrec_buf(&client.eng, &size);
            if (buf != nullptr && size > 0) {
                const int read = lowRead(buf, size);
                if (read <= 0) {
                    return false;
                }
                br_ssl_engine_recvrec_ack(&client.eng, static_cast<size_t>(read));
                moved = true;
            }
        }
        if (!moved) {
            br_ssl_engine_flush(&client.eng, 0);
            const unsigned after = br_ssl_engine_current_state(&client.eng);
            if (after == state) {
                const int bear = br_ssl_engine_last_error(&client.eng);
                noteError(control, bear != 0 ? bear : -1002);
                return false; /* no progress is a failure, never a spin */
            }
        }
        return !stopped(control) && nowMs() < deadline();
    }

    bool open(const TvUrl &url, TvBox::PlayError &error) {
        socket = connectTo(url, totalDeadlineMs, control, error);
        if (!socket) {
            return false;
        }
        if (!url.https) {
            return true;
        }
        secure = true;
        br_ssl_client_init_full(&client, &x509, TAs, TAs_NUM);
        br_ssl_engine_set_buffer(&client.eng, ioBuffer, sizeof ioBuffer, 1);
        /* The certificate is checked against the console's clock. A clock before 2020 would
         * fail every channel, so it is set from time() and left to say so as e=9. */
        const std::time_t now = std::time(nullptr);
        if (now > 0) {
            /* BearSSL counts days from 1 January of year 0; the Unix epoch is day 719528. */
            br_x509_minimal_set_time(&x509, static_cast<uint32_t>(now / 86400) + 719528,
                                     static_cast<uint32_t>(now % 86400));
        }
        seedEntropy(&client.eng, control);
        stage(control, TvBox::NetStage::Tls);
        const bool isAddress = url.host.find_first_not_of("0123456789.") == std::string::npos;
        if (br_ssl_client_reset(&client, isAddress ? nullptr : url.host.c_str(), 0) == 0) {
            noteError(control, br_ssl_engine_last_error(&client.eng));
            error = TvBox::PlayError::TlsFailed;
            return false;
        }
        /* Handshake inside its own hard bound, from now: DNS/TCP already spent must not
         * truncate it (the old min with the creation-time idle deadline did), and bytes
         * arriving must not extend it either. Pump until application data is wanted. */
        handshakeDeadlineMs = std::min(totalDeadlineMs, nowMs() + tlsBudgetMs);
        idleDeadlineMs = handshakeDeadlineMs;
        while ((br_ssl_engine_current_state(&client.eng) & (BR_SSL_SENDAPP | BR_SSL_RECVAPP)) == 0) {
            if (!pump()) {
                error = stopped(control) ? TvBox::PlayError::Offline : TvBox::PlayError::TlsFailed;
                return false;
            }
        }
        handshook = true;
        handshakeDeadlineMs = 0;
        progress();
        return true;
    }

    bool writeAll(const std::string &text) {
        if (!secure) {
            return lowWrite(reinterpret_cast<const uint8_t *>(text.data()), text.size()) >= 0;
        }
        size_t sent = 0;
        while (sent < text.size()) {
            size_t size = 0;
            unsigned char *buf = br_ssl_engine_sendapp_buf(&client.eng, &size);
            if (buf != nullptr && size > 0) {
                const size_t take = std::min(size, text.size() - sent);
                std::memcpy(buf, text.data() + sent, take);
                br_ssl_engine_sendapp_ack(&client.eng, take);
                sent += take;
                if (sent >= text.size()) {
                    br_ssl_engine_flush(&client.eng, 0);
                }
            }
            if (!pump()) {
                return false;
            }
        }
        /* Flush the record out before reading the answer. */
        while ((br_ssl_engine_current_state(&client.eng) & BR_SSL_SENDREC) != 0) {
            if (!pump()) {
                return false;
            }
        }
        return true;
    }

    /* Reads once. 0 at the end, -1 on failure or stopping. */
    int readSome(uint8_t *data, size_t size) {
        if (!secure) {
            const int read = lowRead(data, size);
            return read < 0 ? 0 : read;
        }
        while (true) {
            size_t ready = 0;
            unsigned char *buf = br_ssl_engine_recvapp_buf(&client.eng, &ready);
            if (buf != nullptr && ready > 0) {
                const size_t take = std::min(ready, size);
                std::memcpy(data, buf, take);
                br_ssl_engine_recvapp_ack(&client.eng, take);
                return static_cast<int>(take);
            }
            if (br_ssl_engine_current_state(&client.eng) == BR_SSL_CLOSED) {
                return 0;
            }
            if (!pump()) {
                return 0;
            }
        }
    }

    ~Connection() {
        if (control != nullptr && socket) {
            int expected = socket.file();
            control->activeFd.compare_exchange_strong(expected, -1);
        }
    }
};

TvFetch fetchOnce(const std::string &url, size_t maxBytes, TvNetControl *control, int64_t totalDeadlineMs,
                  std::atomic<uint64_t> *bytesFetched) {
    TvFetch answer;
    answer.finalUrl = url;
    TvUrl parsed;
    if (!parseTvUrl(url, parsed)) {
        answer.error = TvBox::PlayError::HttpFailed;
        return answer;
    }
    if (control != nullptr) {
        control->fetchBytes.store(0);
    }
    Connection connection;
    connection.totalDeadlineMs = totalDeadlineMs;
    connection.idleDeadlineMs = std::min(totalDeadlineMs, nowMs() + idleBudgetMs);
    connection.control = control;
    if (!connection.open(parsed, answer.error)) {
        if (answer.error == TvBox::PlayError::TcpFailed || answer.error == TvBox::PlayError::TlsFailed) {
            forgetHost(parsed.host); /* next attempt re-resolves instead of retrying a dead edge */
        }
        return answer;
    }
    stage(control, TvBox::NetStage::HttpWrite);
    if (!connection.writeAll(tvHttpRequest(parsed, userAgent))) {
        answer.error = stopped(control) ? TvBox::PlayError::Offline
                       : parsed.https   ? TvBox::PlayError::TlsFailed
                                        : TvBox::PlayError::TcpFailed;
        return answer;
    }

    stage(control, TvBox::NetStage::HttpHead);
    std::vector<uint8_t> bytes;
    std::array<uint8_t, 16384> piece = {};
    TvHttpHead head;
    bool haveHead = false;
    while (!stopped(control) && nowMs() < totalDeadlineMs) {
        if (!haveHead) {
            const std::string_view soFar(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            if (parseTvHttpHead(soFar, head)) {
                haveHead = true;
                answer.status = head.status;
                stage(control, TvBox::NetStage::HttpBody);
                if (head.gzip) { /* identity was asked for; a server insisting is not read */
                    answer.error = TvBox::PlayError::HttpFailed;
                    return answer;
                }
                if (head.contentLength > static_cast<int64_t>(maxBytes)) {
                    answer.error = TvBox::PlayError::HttpFailed;
                    return answer;
                }
                if (answer.status >= 300 && answer.status < 400 && !head.location.empty()) {
                    break; /* a redirect's body is not read whole; the next hop matters */
                }
            } else if (bytes.size() > mostHeadBytes) {
                answer.error = TvBox::PlayError::HttpFailed;
                return answer;
            }
        }
        if (haveHead && !head.chunked && head.contentLength >= 0 &&
            bytes.size() - head.headBytes >= static_cast<size_t>(head.contentLength)) {
            break;
        }
        if (haveHead && head.chunked) {
            const std::string_view body(reinterpret_cast<const char *>(bytes.data()) + head.headBytes,
                                        bytes.size() - head.headBytes);
            std::vector<uint8_t> decoded;
            if (decodeTvChunked(body, decoded, maxBytes)) {
                break; /* terminal chunk seen; do not wait for the close */
            }
        }
        const int read = connection.readSome(piece.data(), piece.size());
        if (read == 0) {
            break;
        }
        bytes.insert(bytes.end(), piece.begin(), piece.begin() + read);
        if (control != nullptr) {
            control->fetchBytes.store(static_cast<uint32_t>(bytes.size()));
        }
        if (bytes.size() > maxBytes + mostHeadBytes) {
            answer.error = TvBox::PlayError::HttpFailed;
            return answer;
        }
        /* No deadline refresh here: lowRead already refreshed the idle bound, and the
         * total never moves. A drip dies at the idle bound; a flood dies at the total. */
    }
    if (stopped(control)) {
        answer.error = TvBox::PlayError::Offline;
        return answer;
    }
    if (!haveHead) {
        const std::string_view soFar(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        haveHead = parseTvHttpHead(soFar, head);
        answer.status = head.status;
    }
    if (!haveHead) {
        const bool timedOut = nowMs() >= totalDeadlineMs;
        answer.error = timedOut ? TvBox::PlayError::Timeout
                       : parsed.https && br_ssl_engine_last_error(&connection.client.eng) != 0
                           ? TvBox::PlayError::TlsFailed
                           : TvBox::PlayError::HttpFailed;
        if (parsed.https) {
            noteError(control, br_ssl_engine_last_error(&connection.client.eng));
        }
        return answer;
    }
    if (answer.status >= 300 && answer.status < 400 && !head.location.empty()) {
        stage(control, TvBox::NetStage::Redirect);
        answer.finalUrl = resolveTvUrl(url, head.location);
        answer.body.clear();
        return answer;
    }
    const std::string_view body(reinterpret_cast<const char *>(bytes.data()) + head.headBytes,
                                bytes.size() - head.headBytes);
    if (head.chunked) {
        if (!decodeTvChunked(body, answer.body, maxBytes)) {
            answer.error = TvBox::PlayError::HttpFailed;
            return answer;
        }
    } else if (head.contentLength >= 0) {
        if (body.size() < static_cast<size_t>(head.contentLength)) {
            answer.error = nowMs() >= totalDeadlineMs ? TvBox::PlayError::Timeout : TvBox::PlayError::HttpFailed;
            return answer;
        }
        answer.body.assign(body.begin(), body.begin() + head.contentLength);
    } else {
        if (body.size() > maxBytes) {
            answer.error = TvBox::PlayError::HttpFailed;
            return answer;
        }
        answer.body.assign(body.begin(), body.end());
    }
    if (bytesFetched != nullptr) {
        bytesFetched->fetch_add(answer.body.size());
    }
    if (control != nullptr) {
        control->kilobytesFetched.fetch_add(static_cast<uint32_t>(answer.body.size() / 1024));
    }
    answer.ok = answer.status >= 200 && answer.status < 300;
    if (!answer.ok) {
        answer.error = TvBox::PlayError::HttpFailed;
        noteError(control, answer.status);
    }
    return answer;
}

} // namespace

void TvNetControl::setStage(TvBox::NetStage next) {
    if (stage.exchange(static_cast<uint32_t>(next)) != static_cast<uint32_t>(next)) {
        stageSinceMs.store(nowMs());
    }
}

int64_t TvNetControl::stageAgeMs() const {
    const int64_t since = stageSinceMs.load();
    return since == 0 ? 0 : nowMs() - since;
}

void TvNetControl::interrupt() {
    stopping.store(true);
    setStage(TvBox::NetStage::Stopping);
    const int fd = activeFd.load();
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR); /* wakes poll/recv/send/connect; the worker still closes it */
    }
#ifdef OL_PAYLOAD
    const int rid = resolverId.load();
    if (rid >= 0) {
        sceNetResolverAbort(rid, 0);
    }
#endif
}

TvFetch fetchTvUrlInner(const std::string &url, size_t maxBytes, TvNetControl *control, int timeoutMs,
                   std::atomic<uint64_t> *bytesFetched) {
    const int64_t totalDeadlineMs = nowMs() + timeoutMs; /* one budget, redirects included */
    std::string at = url;
    for (int redirect = 0; redirect <= mostRedirects; redirect++) {
        if (control != nullptr) {
            control->redirect.store(static_cast<uint32_t>(redirect));
        }
        if (stopped(control)) {
            TvFetch answer;
            answer.error = TvBox::PlayError::Offline;
            answer.finalUrl = at;
            return answer;
        }
        if (nowMs() >= totalDeadlineMs) {
            TvFetch answer;
            answer.error = TvBox::PlayError::Timeout;
            answer.finalUrl = at;
            return answer;
        }
        if (control != nullptr) {
            control->fetchCount.fetch_add(1);
        }
        TvFetch answer = fetchOnce(at, maxBytes, control, totalDeadlineMs, bytesFetched);
        if (answer.status >= 300 && answer.status < 400) {
            if (answer.finalUrl == at || answer.finalUrl.empty()) {
                answer.ok = false;
                answer.error = TvBox::PlayError::HttpFailed;
                return answer;
            }
            at = answer.finalUrl;
            continue;
        }
        return answer;
    }
    TvFetch answer;
    answer.error = TvBox::PlayError::HttpFailed;
    answer.finalUrl = at;
    return answer;
}

/* HTTP first for speed (Frank): an https address on the default port is tried over plain
 * HTTP once per host with a short budget; success is remembered for the session, failure
 * is remembered too and the original HTTPS address is fetched with cert validation.
 * Redirects back to https are followed by the inner fetch, so nothing that needs TLS
 * breaks, and a blocked port 80 costs one short probe per host, not per segment. */
TvFetch fetchTvUrl(const std::string &url, size_t maxBytes, TvNetControl *control, int timeoutMs,
                   std::atomic<uint64_t> *bytesFetched) {
    TvUrl parsed;
    if (!parseTvUrl(url, parsed) || !parsed.https || parsed.port != 443) {
        return fetchTvUrlInner(url, maxBytes, control, timeoutMs, bytesFetched);
    }
    static std::mutex hostsMutex;
    static std::map<std::string, bool> httpWorks; /* host -> plain HTTP answered */
    bool known = false;
    bool works = false;
    {
        std::lock_guard<std::mutex> lock(hostsMutex);
        const auto found = httpWorks.find(parsed.host);
        known = found != httpWorks.end();
        works = known && found->second;
    }
    if (known && !works) {
        return fetchTvUrlInner(url, maxBytes, control, timeoutMs, bytesFetched);
    }
    std::string plain = "http://";
    plain += parsed.host.find(':') == std::string::npos ? parsed.host : "[" + parsed.host + "]";
    plain += parsed.path;
    const int probeMs = known ? timeoutMs : std::min(timeoutMs, 5000);
    TvFetch answer = fetchTvUrlInner(plain, maxBytes, control, probeMs, bytesFetched);
    if (answer.ok) {
        std::lock_guard<std::mutex> lock(hostsMutex);
        httpWorks[parsed.host] = answer.finalUrl.rfind("http://", 0) == 0;
        return answer;
    }
    if (known) {
        return answer; /* HTTP worked for this host before; this failure is the stream's */
    }
    {
        std::lock_guard<std::mutex> lock(hostsMutex);
        httpWorks[parsed.host] = false;
    }
    if (control != nullptr && control->stopping.load()) {
        return answer;
    }
    return fetchTvUrlInner(url, maxBytes, control, timeoutMs, bytesFetched);
}

} // namespace ol::loader
