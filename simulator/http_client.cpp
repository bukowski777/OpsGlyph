#include "http_client.hpp"

#include "model/snapshot.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <stdexcept>
#include <utility>

namespace opsglyph {
namespace {

struct CurlRuntime {
    CurlRuntime() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw std::runtime_error("Could not initialize HTTPS client");
        }
    }
    ~CurlRuntime() {
        curl_global_cleanup();
    }
};

CurlRuntime runtime;

struct ResponseBuffer {
    std::string body;
    std::string etag;
    bool exceeded = false;
    std::uint64_t project_age_s = unknown_project_age_s;
};

std::size_t write_body(char* bytes, std::size_t size, std::size_t count, void* context) {
    auto& response = *static_cast<ResponseBuffer*>(context);
    const auto length = size * count;
    if (length > max_snapshot_bytes - response.body.size()) {
        response.exceeded = true;
        return 0;
    }
    response.body.append(bytes, length);
    return length;
}

std::string_view trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return value;
}

std::size_t read_header(char* bytes, std::size_t size, std::size_t count, void* context) {
    auto& response = *static_cast<ResponseBuffer*>(context);
    const auto length = size * count;
    const std::string_view line(bytes, length);
    const auto colon = line.find(':');
    if (colon != line.npos) {
        const auto name = line.substr(0, colon);
        const auto value = trim(line.substr(colon + 1));
        const auto matches = [name](std::string_view expected) {
            return name.size() == expected.size() &&
                   std::equal(name.begin(), name.end(), expected.begin(),
                              [](char left, char right) {
                                  return std::tolower(static_cast<unsigned char>(left)) == right;
                              });
        };
        if (matches("etag")) {
            if (value.size() <= 256 && value.find_first_of("\r\n") == value.npos) {
                response.etag.assign(value);
            }
        } else if (matches("x-opsglyph-project-age")) {
            response.project_age_s = project_age_from_header(value);
        }
    }
    return length;
}

template <typename T>
bool option(CURL* handle, CURLoption key, T value) {
    return curl_easy_setopt(handle, key, value) == CURLE_OK;
}

} // namespace

HttpSnapshotClient::HttpSnapshotClient(HttpSnapshotConfig config) : config_(std::move(config)) {
    if (config_.url.rfind("https://", 0) != 0 || config_.ca_path.empty() ||
        config_.connect_timeout_ms <= 0 || config_.request_timeout_ms <= 0 ||
        config_.connect_timeout_ms > config_.request_timeout_ms) {
        throw std::invalid_argument("HTTPS URL, CA and bounded timeouts are required");
    }
}

HttpResult HttpSnapshotClient::fetch(std::string_view etag) const {
    const auto started = std::chrono::steady_clock::now();
    HttpResult result;
    ResponseBuffer response;
    response.body.reserve(max_snapshot_bytes);
    std::array<char, CURL_ERROR_SIZE> curl_error{};

    auto* handle = curl_easy_init();
    if (!handle) {
        result.error = "Could not create HTTPS request";
        return result;
    }
    struct curl_slist* headers = nullptr;
    std::string validator;
    if (!etag.empty()) {
        if (etag.size() > 256 || etag.find_first_of("\r\n") != etag.npos) {
            curl_easy_cleanup(handle);
            result.error = "Cached ETag is invalid";
            return result;
        }
        validator = "If-None-Match: ";
        validator.append(etag);
        headers = curl_slist_append(headers, validator.c_str());
        if (!headers) {
            curl_easy_cleanup(handle);
            result.error = "Could not allocate the snapshot validator header";
            return result;
        }
    }
    auto* requested_view = curl_slist_append(headers, "X-OpsGlyph-View: projects");
    if (!requested_view) {
        curl_slist_free_all(headers);
        curl_easy_cleanup(handle);
        result.error = "Could not allocate the project view header";
        return result;
    }
    headers = requested_view;

    const bool configured =
        option(handle, CURLOPT_URL, config_.url.c_str()) &&
        option(handle, CURLOPT_CAINFO, config_.ca_path.c_str()) &&
        option(handle, CURLOPT_SSL_VERIFYPEER, 1L) &&
        option(handle, CURLOPT_SSL_VERIFYHOST, 2L) &&
        option(handle, CURLOPT_PROTOCOLS_STR, "https") &&
        option(handle, CURLOPT_NOPROXY, "*") &&
        option(handle, CURLOPT_FOLLOWLOCATION, 0L) &&
        option(handle, CURLOPT_CONNECTTIMEOUT_MS, config_.connect_timeout_ms) &&
        option(handle, CURLOPT_TIMEOUT_MS, config_.request_timeout_ms) &&
        option(handle, CURLOPT_NOSIGNAL, 1L) &&
        option(handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1) &&
        option(handle, CURLOPT_USERAGENT, "OpsGlyph-Simulator/0.1") &&
        option(handle, CURLOPT_WRITEFUNCTION, write_body) &&
        option(handle, CURLOPT_WRITEDATA, &response) &&
        option(handle, CURLOPT_HEADERFUNCTION, read_header) &&
        option(handle, CURLOPT_HEADERDATA, &response) &&
        option(handle, CURLOPT_ERRORBUFFER, curl_error.data()) &&
        option(handle, CURLOPT_MAXFILESIZE_LARGE,
               static_cast<curl_off_t>(max_snapshot_bytes)) &&
        option(handle, CURLOPT_HTTPHEADER, headers);

    CURLcode code = CURLE_FAILED_INIT;
    long status = 0;
    if (configured) {
        code = curl_easy_perform(handle);
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(handle);

    const auto received = std::chrono::steady_clock::now();
    result.elapsed_ms = static_cast<std::uint64_t>(
        std::chrono::ceil<std::chrono::milliseconds>(received - started).count());
    result.received_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(received.time_since_epoch()).count());
    result.project_age_s = project_age_at_receipt(response.project_age_s, result.elapsed_ms);
    if (!configured) {
        result.error = "Could not configure HTTPS request";
    } else if (response.exceeded) {
        result.error = "Snapshot exceeds 12 KiB";
    } else if (code != CURLE_OK) {
        result.error = curl_error.front() == '\0' ? curl_easy_strerror(code) : curl_error.data();
    } else if (status == 200) {
        result.kind = HttpResultKind::updated;
        result.body = std::move(response.body);
        result.etag = std::move(response.etag);
    } else if (status == 304 && !etag.empty() && response.etag == etag) {
        result.kind = HttpResultKind::not_modified;
        result.etag = std::move(response.etag);
    } else {
        result.error = "Snapshot endpoint returned HTTP " + std::to_string(status);
    }
    return result;
}

SnapshotPoller::SnapshotPoller(HttpSnapshotConfig config, std::chrono::milliseconds interval)
    : client_(std::move(config)), interval_(interval) {
    if (interval_.count() <= 0) {
        throw std::invalid_argument("Polling interval must be positive");
    }
}

SnapshotPoller::~SnapshotPoller() {
    stop();
}

void SnapshotPoller::start() {
    std::lock_guard lock(mutex_);
    if (!worker_.joinable()) {
        stopping_ = false;
        worker_ = std::thread(&SnapshotPoller::run, this);
    }
}

void SnapshotPoller::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::optional<HttpResult> SnapshotPoller::take_latest() {
    std::lock_guard lock(mutex_);
    return std::exchange(latest_, std::nullopt);
}

void SnapshotPoller::acknowledge(std::string etag) {
    std::lock_guard lock(mutex_);
    accepted_etag_ = std::move(etag);
}

void SnapshotPoller::run() {
    std::string etag;
    while (true) {
        auto result = client_.fetch(etag);
        std::unique_lock lock(mutex_);
        // A 304 is only useful for a body that reached the model and decoded successfully.
        if (result.kind != HttpResultKind::not_modified) accepted_etag_.clear();
        latest_ = std::move(result);
        if (wake_.wait_for(lock, interval_, [this] { return stopping_; })) {
            return;
        }
        etag = accepted_etag_;
    }
}

} // namespace opsglyph
