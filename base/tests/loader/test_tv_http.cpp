#include "check.hpp"

#include "ol_loader/tv_http.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace ol;
using namespace ol::loader;

namespace {

/* A one-shot server on loopback: answers with `reply`, then holds the socket open
 * (drip/stall) or closes it, as the test asks. */
struct Server {
    int listener = -1;
    int port = 0;
    std::thread thread;
    std::atomic<bool> release{false};

    explicit Server(std::string reply, bool hold) {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in where = {};
        where.sin_family = AF_INET;
        where.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(listener, reinterpret_cast<sockaddr *>(&where), sizeof where);
        listen(listener, 1);
        socklen_t size = sizeof where;
        getsockname(listener, reinterpret_cast<sockaddr *>(&where), &size);
        port = ntohs(where.sin_port);
        thread = std::thread([this, reply, hold] {
            const int client = accept(listener, nullptr, nullptr);
            if (client >= 0) {
                char request[2048] = {};
                recv(client, request, sizeof request, 0);
                send(client, reply.data(), reply.size(), 0);
                if (hold) {
                    while (!release.load()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                }
                close(client);
            }
            close(listener);
        });
    }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port) + "/playlist.m3u8"; }
    ~Server() {
        release.store(true);
        if (thread.joinable()) {
            thread.join();
        }
    }
};

int64_t elapsedMs(std::chrono::steady_clock::time_point began) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
}

} // namespace

TEST(fetchReadsAWholeAnswer) {
    Server server("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello", false);
    TvNetControl control;
    const TvFetch answer = fetchTvUrl(server.url(), 1024, &control, 5000);
    CHECK(answer.ok);
    CHECK_EQUAL(answer.body.size(), size_t{5});
}

TEST(fetchStallTimesOutInsteadOfHanging) {
    /* Head promises 100 bytes, sends 5, then silence: the total bound must fire. */
    Server server("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nhello", true);
    TvNetControl control;
    const auto began = std::chrono::steady_clock::now();
    const TvFetch answer = fetchTvUrl(server.url(), 1024, &control, 1500);
    CHECK(!answer.ok);
    CHECK(elapsedMs(began) < 4000);
    CHECK(control.stage.load() == static_cast<uint32_t>(TvBox::NetStage::HttpBody));
}

TEST(fetchInterruptStopsAStallAtOnce) {
    Server server("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nhello", true);
    TvNetControl control;
    TvFetch answer;
    std::thread fetching([&] { answer = fetchTvUrl(server.url(), 1024, &control, 60000); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto began = std::chrono::steady_clock::now();
    control.interrupt();
    fetching.join();
    CHECK(!answer.ok);
    CHECK(elapsedMs(began) < 2000);
}
