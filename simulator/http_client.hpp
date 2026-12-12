#pragma once

#include <cstdint>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace opsglyph {

enum class HttpResultKind { updated, not_modified, error };

struct HttpResult {
    HttpResultKind kind = HttpResultKind::error;
    std::string body;
    std::string etag;
    std::string error;
    std::uint64_t elapsed_ms = 0;
    std::uint64_t received_ms = 0;
    std::uint64_t project_age_s = 0;
};

struct HttpSnapshotConfig {
    std::string url;
    std::string ca_path;
    long connect_timeout_ms = 1'500;
    long request_timeout_ms = 3'000;
};

class HttpSnapshotClient {
public:
    explicit HttpSnapshotClient(HttpSnapshotConfig config);
    HttpResult fetch(std::string_view etag) const;

private:
    HttpSnapshotConfig config_;
};

class SnapshotPoller {
public:
    SnapshotPoller(HttpSnapshotConfig config, std::chrono::milliseconds interval);
    ~SnapshotPoller();
    void start();
    void stop();
    std::optional<HttpResult> take_latest();
    void acknowledge(std::string etag);

    SnapshotPoller(const SnapshotPoller&) = delete;
    SnapshotPoller& operator=(const SnapshotPoller&) = delete;

private:
    void run();

    HttpSnapshotClient client_;
    std::chrono::milliseconds interval_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<HttpResult> latest_;
    std::string accepted_etag_;
    std::thread worker_;
    bool stopping_ = false;
};

} // namespace opsglyph
