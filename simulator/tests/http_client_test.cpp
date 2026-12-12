#include "http_client.hpp"
#include "model/snapshot.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string wrong_host(std::string url) {
    const auto host = url.find("localhost");
    check(host != std::string::npos, "Test URL must use localhost for the matching SAN");
    url.replace(host, std::string("localhost").size(), "127.0.0.1");
    return url;
}

} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 5, "Usage: http-client-test URL CA WRONG_CA TIMEOUT_URL");
        const std::string url = argv[1];
        const std::string ca = argv[2];
        const std::string wrong_ca = argv[3];

        opsglyph::HttpSnapshotClient client({url, ca, 1'500, 2'500});
        const auto first = client.fetch({});
        check(first.kind == opsglyph::HttpResultKind::updated && !first.etag.empty(),
              "Trusted HTTPS fetch did not return a snapshot and ETag");
        opsglyph::Snapshot parsed;
        check(opsglyph::parse_snapshot(first.body, parsed),
              "Trusted HTTPS response did not contain a valid v1 snapshot");

        const auto cached = client.fetch(first.etag);
        check(cached.kind == opsglyph::HttpResultKind::not_modified && cached.body.empty(),
              "If-None-Match did not produce an empty 304 result");

        opsglyph::SnapshotPoller poller({url, ca}, std::chrono::milliseconds(50));
        poller.start();
        const auto next = [&poller] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < deadline) {
                if (auto result = poller.take_latest()) return std::move(*result);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            throw std::runtime_error("No HTTPS poll result within two seconds");
        };
        // Discard the first result as a consumer would after a decode failure.
        check(next().kind == opsglyph::HttpResultKind::updated, "Missing initial snapshot");
        const auto retry = next();
        check(retry.kind == opsglyph::HttpResultKind::updated && opsglyph::parse_snapshot(retry.body, parsed),
              "The poller requested a 304 for a snapshot the consumer never accepted");
        poller.acknowledge(retry.etag);
        // A full request may already be in flight when the consumer acknowledges.
        bool reused = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const auto response = next();
            if (response.kind == opsglyph::HttpResultKind::not_modified) {
                reused = true;
                break;
            }
            check(response.kind == opsglyph::HttpResultKind::updated &&
                      opsglyph::parse_snapshot(response.body, parsed),
                  "Invalid response while waiting for cache revalidation");
            poller.acknowledge(response.etag);
        }
        check(reused, "The poller did not reuse the accepted snapshot");
        poller.stop();

        opsglyph::HttpSnapshotClient untrusted({url, wrong_ca, 500, 1'000});
        check(untrusted.fetch({}).kind == opsglyph::HttpResultKind::error,
              "A certificate signed by an untrusted CA was accepted");

        opsglyph::HttpSnapshotClient mismatched({wrong_host(url), ca, 500, 1'000});
        check(mismatched.fetch({}).kind == opsglyph::HttpResultKind::error,
              "A certificate with the wrong SAN was accepted");

        opsglyph::HttpSnapshotClient timeout({argv[4], ca, 200, 450});
        check(timeout.fetch({}).kind == opsglyph::HttpResultKind::error,
              "An unsolicited 304 was accepted");
        check(timeout.fetch(first.etag).kind == opsglyph::HttpResultKind::error,
              "A 304 with a different ETag was accepted");
        check(timeout.fetch(first.etag).kind == opsglyph::HttpResultKind::error,
              "A 304 without the required ETag was accepted");
        const auto started = std::chrono::steady_clock::now();
        const auto timed_out = timeout.fetch({});
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        if (timed_out.kind != opsglyph::HttpResultKind::error || elapsed.count() < 350 ||
            elapsed.count() >= 1'200) {
            throw std::runtime_error("A stalled peer exceeded the bounded request deadline: " +
                                     std::to_string(elapsed.count()) + " ms, " + timed_out.error);
        }

        std::cout << "HTTPS: trusted CA/SAN 200, ETag 304, invalid CA/SAN rejected, timeout "
                  << elapsed.count() << " ms\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
