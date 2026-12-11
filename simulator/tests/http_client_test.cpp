#include "http_client.hpp"
#include "model/snapshot.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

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

        opsglyph::HttpSnapshotClient untrusted({url, wrong_ca, 500, 1'000});
        check(untrusted.fetch({}).kind == opsglyph::HttpResultKind::error,
              "A certificate signed by an untrusted CA was accepted");

        opsglyph::HttpSnapshotClient mismatched({wrong_host(url), ca, 500, 1'000});
        check(mismatched.fetch({}).kind == opsglyph::HttpResultKind::error,
              "A certificate with the wrong SAN was accepted");

        opsglyph::HttpSnapshotClient timeout({argv[4], ca, 200, 450});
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
