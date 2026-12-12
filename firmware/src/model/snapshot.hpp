#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace opsglyph {

inline constexpr std::size_t max_snapshot_bytes = 12 * 1024;
inline constexpr std::size_t max_history_points = 24;
inline constexpr std::size_t max_incident_title_bytes = 80;
inline constexpr std::size_t utc_minute_chars = sizeof("YYYY-MM-DD HH:MM") - 1;
inline constexpr std::size_t max_target_name_bytes = 48;
inline constexpr std::size_t max_project_id_bytes = 64;
inline constexpr std::size_t max_projects = 3;
inline constexpr std::uint64_t unknown_project_age_s = 86'401;
inline constexpr std::size_t max_workflow_status_bytes = 40;
inline constexpr std::size_t max_workflow_branch_bytes = 255;

enum class Health { unknown, ok, warning, critical, disabled };
enum class Freshness : std::uint8_t { unknown, fresh, stale, unavailable };
enum class HttpReason : std::uint8_t { none, content_mismatch, content_unavailable };
enum class Mode { demo, live };
enum class CollectionStatus : std::uint8_t { legacy, pending, current, unavailable, rate_limited };
enum class HomeBlock : std::uint8_t { health, sources, latency, incidents, delivery };

inline constexpr std::array home_blocks{
    HomeBlock::health, HomeBlock::sources, HomeBlock::latency, HomeBlock::incidents, HomeBlock::delivery,
};

struct HomeLayout {
    std::array<HomeBlock, home_blocks.size()> blocks = home_blocks;
    std::size_t count = 4;
};

struct SourceState {
    Health health = Health::unknown;
    Freshness freshness = Freshness::unknown;
    bool current() const {
        return freshness == Freshness::fresh && health != Health::unknown && health != Health::disabled;
    }
};

enum class ProjectGlyph : std::uint8_t { pulse, grid, focus };

enum class RunResult : std::uint8_t { none, reported, passed, failed, cancelled, timed_out, working, queued };

struct ProjectSource {
    std::array<char, max_target_name_bytes + 1> name{};
    std::uint32_t valid_for_s = 0;
    bool present() const { return name.front() != '\0'; }
};

struct ProjectHttp {
    ProjectSource source;
    Health health = Health::unknown;
    HttpReason reason = HttpReason::none;
    std::optional<std::uint16_t> status;
    std::optional<std::uint16_t> latency_ms;
    std::array<char, utc_minute_chars + 1> last_success_utc{};
    std::array<char, max_history_points + 1> attempts{};
    std::uint32_t latest_attempt_age_s = 0;
};

struct ProjectHost {
    ProjectSource source;
    Health health = Health::unknown;
    std::optional<float> cpu_pct;
    std::optional<float> ram_pct;
    std::optional<float> disk_pct;
};

struct ProjectDelivery {
    ProjectSource source;
    CollectionStatus collection = CollectionStatus::legacy;
    RunResult result = RunResult::none;
    // Keep an on-screen branch prefix rather than storing three 255-byte names.
    std::array<char, max_target_name_bytes + 1> branch{};
    std::array<char, utc_minute_chars + 1> updated_utc{};
};

struct ProjectIncident {
    ProjectSource source;
    bool is_host = false;
    std::array<char, utc_minute_chars + 1> opened_utc{};
};

struct ProjectDetails {
    ProjectHttp http;
    ProjectHost host;
    ProjectDelivery delivery;
    ProjectIncident incident;
    std::uint32_t fresh_for_s = 0;
    std::uint8_t fresh = 0;
    std::uint8_t missing = 0;
    std::uint8_t open_incidents = 0;
    bool available = false;
};

struct ProjectReading {
    ProjectGlyph glyph = ProjectGlyph::pulse;
    Health health = Health::unknown;
    std::uint8_t required = 0;
    std::uint8_t verified_required = 0;
    std::uint8_t total = 0;
    std::uint32_t valid_for_s = 0;
    std::uint32_t coverage_for_s = 0;
    std::array<char, max_project_id_bytes + 1> id{};
    std::array<char, max_target_name_bytes + 1> name{};
    std::array<char, 65> source{};
    std::array<char, utc_minute_chars + 1> observed_utc{};
    ProjectDetails details;
};

struct Snapshot {
    std::uint64_t sequence = 0;
    std::array<char, 65> generation{};
    HomeLayout home;
    Mode mode = Mode::demo;
    Health health = Health::unknown;
    std::uint8_t fresh_targets = 0;
    std::uint8_t total_targets = 0;
    bool visible_sources_nominal = true;
    std::uint16_t open_incidents = 0;
    std::uint64_t project_observation = 0;
    std::uint32_t projects_revision = 0;
    bool projects_available = false;
    std::uint8_t project_count = 0;
    std::array<ProjectReading, max_projects> projects{};
    bool has_http = false;
    std::array<char, max_target_name_bytes + 1> http_name{};
    std::array<char, utc_minute_chars + 1> http_last_success_utc{};
    std::optional<std::uint16_t> latency_ms;
    SourceState http;
    HttpReason http_reason = HttpReason::none;
    std::uint32_t stale_after_s = 0;
    std::array<std::uint16_t, max_history_points> latency_history{};
    std::size_t history_count = 0;
    std::array<char, max_incident_title_bytes + 1> incident_title{};
    std::array<char, 65> incident_source{};
    std::array<char, utc_minute_chars + 1> incident_opened_utc{};
    Health incident_severity = Health::unknown;
    bool incident_current = false;
    bool has_host = false;
    SourceState host;
    std::array<char, max_target_name_bytes + 1> host_name{};
    std::optional<float> host_cpu_pct;
    std::optional<float> host_ram_pct;
    std::optional<float> host_disk_pct;
    std::optional<std::uint64_t> host_uptime_s;
    bool has_delivery_target = false;
    SourceState delivery;
    CollectionStatus github_collection = CollectionStatus::legacy;
    bool has_workflow = false;
    std::array<char, max_target_name_bytes + 1> delivery_name{};
    std::array<char, max_workflow_status_bytes + 1> workflow_status{};
    std::array<char, max_workflow_status_bytes + 1> workflow_conclusion{};
    std::array<char, max_workflow_branch_bytes + 1> workflow_branch{};
    std::optional<std::uint64_t> workflow_duration_s;
    std::array<char, utc_minute_chars + 1> workflow_updated_utc{};
};

// Decodes the fields used by the terminal. Failure preserves the previous view.
bool parse_snapshot(std::string_view json, Snapshot& previous);
std::uint64_t project_age_from_header(std::string_view value);
// The request duration bounds time spent in transit after the server reported the age.
std::uint64_t project_age_at_receipt(std::uint64_t reported_s, std::uint64_t request_ms);

class SnapshotState {
public:
    bool accept(std::string_view json, std::uint64_t monotonic_ms, std::uint64_t initial_project_age = 0);
    void accept_snapshot(const Snapshot& next, std::uint64_t monotonic_ms, std::uint64_t initial_project_age = 0);
    bool confirm_not_modified();
    void mark_offline();

    bool has_snapshot() const;
    bool online() const;
    const Snapshot& snapshot() const;
    std::uint64_t age_seconds(std::uint64_t monotonic_ms) const;
    std::uint64_t projects_age_seconds(std::uint64_t monotonic_ms) const;
    bool stale(std::uint64_t monotonic_ms) const;

private:
    Snapshot snapshot_{};
    std::uint64_t received_at_ms_ = 0;
    std::uint64_t projects_received_at_ms_ = 0;
    std::uint64_t projects_age_at_receipt_s_ = 0;
    bool has_snapshot_ = false;
    bool online_ = false;
};

} // namespace opsglyph
