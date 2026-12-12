#include "snapshot.hpp"

#include <ArduinoJson.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace opsglyph {
namespace {

constexpr std::size_t max_targets = 8;
constexpr std::size_t max_incidents = 5;
constexpr std::uint8_t max_configured_targets = 32;

struct Reader {
    std::string_view remaining;

    int read() {
        if (remaining.empty()) {
            return -1;
        }
        const auto byte = static_cast<unsigned char>(remaining.front());
        remaining.remove_prefix(1);
        return byte;
    }

    std::size_t readBytes(char* buffer, std::size_t requested) {
        const auto count = std::min(requested, remaining.size());
        if (count > 0) {
            std::memcpy(buffer, remaining.data(), count);
            remaining.remove_prefix(count);
        }
        return count;
    }
};

std::string_view text_of(JsonString value) {
    return value.isNull() ? std::string_view{} : std::string_view(value.c_str(), value.size());
}

HttpReason http_reason_from(std::string_view value) {
    if (value == "content_mismatch") return HttpReason::content_mismatch;
    if (value == "content_unavailable") return HttpReason::content_unavailable;
    return HttpReason::none;
}

Health health_from(std::string_view value) {
    if (value == "ok") {
        return Health::ok;
    }
    if (value == "warning") {
        return Health::warning;
    }
    if (value == "critical") {
        return Health::critical;
    }
    if (value == "disabled") {
        return Health::disabled;
    }
    return Health::unknown;
}

SourceState source_state(JsonObjectConst target) {
    const auto freshness = text_of(target["freshness"].as<JsonString>());
    return {
        health_from(text_of(target["health"].as<JsonString>())),
        freshness == "fresh" ? Freshness::fresh : freshness == "stale" ? Freshness::stale :
        freshness == "unavailable" ? Freshness::unavailable : Freshness::unknown,
    };
}

template <std::size_t Size>
bool copy_text(JsonVariantConst value, std::array<char, Size>& output, bool allow_null = false) {
    if (value.isNull()) {
        return allow_null;
    }
    if (!value.is<const char*>()) {
        return false;
    }
    const auto text = value.as<JsonString>();
    if (text.size() == 0 || text.size() >= Size || std::memchr(text.c_str(), 0, text.size()) != nullptr) {
        return false;
    }
    std::memcpy(output.data(), text.c_str(), text.size());
    return true;
}

bool read_percent(JsonVariantConst value, std::optional<float>& output) {
    if (value.isNull()) {
        return true;
    }
    if (!value.is<float>()) {
        return false;
    }
    const auto number = value.as<float>();
    if (!std::isfinite(number) || number < 0.0F || number > 100.0F) {
        return false;
    }
    output = number;
    return true;
}

bool read_layout(JsonVariantConst value, HomeLayout& layout) {
    if (value.isUnbound()) {
        return true;
    }
    const auto blocks = value.as<JsonArrayConst>();
    if (blocks.size() == 0 || blocks.size() > layout.blocks.size()) {
        return false;
    }
    constexpr std::array<std::string_view, home_blocks.size()> names{
        "health", "sources", "latency", "incidents", "delivery",
    };
    layout.count = 0;
    for (const auto block : blocks) {
        const auto name = text_of(block.as<JsonString>());
        const auto match = std::find(names.begin(), names.end(), name);
        if (match == names.end()) {
            return false;
        }
        const auto selection = home_blocks[static_cast<std::size_t>(match - names.begin())];
        const auto end = layout.blocks.begin() + static_cast<std::ptrdiff_t>(layout.count);
        if (std::find(layout.blocks.begin(), end, selection) != end) {
            return false;
        }
        layout.blocks[layout.count++] = selection;
    }
    return true;
}

bool read_host(JsonObjectConst target, Snapshot& next) {
    if (next.has_host) {
        return true;
    }
    if (!copy_text(target["name"], next.host_name)) {
        return false;
    }
    const auto metrics = target["metrics"].as<JsonObjectConst>();
    if (metrics.isNull() || !read_percent(metrics["cpu_pct"], next.host_cpu_pct) ||
        !read_percent(metrics["ram_pct"], next.host_ram_pct) ||
        !read_percent(metrics["disk_pct"], next.host_disk_pct)) {
        return false;
    }
    const auto uptime = metrics["uptime_s"];
    if (!uptime.isNull()) {
        if (!uptime.is<std::uint64_t>()) {
            return false;
        }
        next.host_uptime_s = uptime.as<std::uint64_t>();
    }
    next.has_host = true;
    next.host = source_state(target);
    return true;
}

void read_utc_minute(std::string_view utc, std::array<char, utc_minute_chars + 1>& output);

bool read_github(JsonObjectConst target, Snapshot& next) {
    if (next.has_delivery_target) {
        return true;
    }
    if (!copy_text(target["name"], next.delivery_name)) {
        return false;
    }
    next.has_delivery_target = true;
    next.delivery = source_state(target);
    const auto metrics = target["metrics"];
    const auto collection = metrics["collection_status"];
    const auto status = text_of(collection.as<JsonString>());
    if (!collection.isUnbound()) {
        next.github_collection = status == "pending" ? CollectionStatus::pending :
                                 status == "current" ? CollectionStatus::current :
                                 status == "rate_limited" ? CollectionStatus::rate_limited :
                                 CollectionStatus::unavailable;
    }
    const auto workflow = metrics["workflow"];
    if (workflow.isNull()) {
        return true;
    }
    if (!workflow.is<JsonObjectConst>()) {
        return false;
    }
    const auto object = workflow.as<JsonObjectConst>();
    if (!copy_text(object["status"], next.workflow_status) ||
        !copy_text(object["conclusion"], next.workflow_conclusion, true) ||
        !copy_text(object["branch"], next.workflow_branch)) {
        return false;
    }
    const auto duration = object["duration_s"];
    if (!duration.isNull()) {
        if (!duration.is<std::uint64_t>()) {
            return false;
        }
        next.workflow_duration_s = duration.as<std::uint64_t>();
    }
    const auto updated = object["updated_at"];
    if (!updated.isNull() && !updated.is<const char*>()) {
        return false;
    }
    read_utc_minute(text_of(updated.as<JsonString>()), next.workflow_updated_utc);
    next.has_workflow = true;
    return true;
}

bool read_summary(JsonObjectConst summary, Snapshot& next) {
    if (!summary["health"].is<const char*>() || !summary["fresh"].is<std::uint8_t>() ||
        !summary["total"].is<std::uint8_t>() || !summary["open_incidents"].is<std::uint16_t>()) {
        return false;
    }
    next.health = health_from(text_of(summary["health"].as<JsonString>()));
    next.fresh_targets = summary["fresh"].as<std::uint8_t>();
    next.total_targets = summary["total"].as<std::uint8_t>();
    next.open_incidents = summary["open_incidents"].as<std::uint16_t>();
    return next.total_targets <= max_configured_targets && next.fresh_targets <= next.total_targets;
}

bool read_targets(JsonArrayConst targets, bool truncated, Snapshot& next) {
    if (targets.isNull() || targets.size() > max_targets || targets.size() > next.total_targets) {
        return false;
    }
    next.visible_sources_nominal = targets.size() == next.total_targets ||
                                   (truncated && targets.size() == max_targets);
    bool first_http = true;
    for (JsonObjectConst target : targets) {
        if (!target["kind"].is<const char*>() || !target["ttl_s"].is<std::uint32_t>()) {
            return false;
        }
        const auto ttl = target["ttl_s"].as<std::uint32_t>();
        if (ttl == 0 || ttl > 86'400) {
            return false;
        }
        next.stale_after_s = next.stale_after_s == 0 ? ttl : std::min(next.stale_after_s, ttl);
        const auto history = target["sparkline"];
        if (!history.isNull() &&
            (!history.is<JsonArrayConst>() || history.size() > max_history_points)) {
            return false;
        }
        const auto kind = text_of(target["kind"].as<JsonString>());
        const bool known_kind = kind == "host" || kind == "github" || kind == "http";
        const auto state = source_state(target);
        next.visible_sources_nominal = next.visible_sources_nominal && known_kind &&
                                       state.freshness == Freshness::fresh && state.health == Health::ok;
        if (kind == "host") {
            if (!read_host(target, next)) return false;
            continue;
        }
        if (kind == "github") {
            if (!read_github(target, next)) return false;
            continue;
        }
        if (kind != "http") {
            continue;
        }
        const auto metrics = target["metrics"];
        const auto latency = metrics["latency_ms"];
        if (!latency.isNull() && !latency.is<std::uint16_t>()) {
            return false;
        }
        std::size_t count = 0;
        for (const auto point : history.as<JsonArrayConst>()) {
            if (!point.is<std::uint16_t>()) {
                return false;
            }
            if (first_http) {
                next.latency_history[count] = point.as<std::uint16_t>();
            }
            ++count;
        }
        if (first_http) {
            next.has_http = true;
            next.http = state;
            next.http_reason = http_reason_from(text_of(metrics["reason"].as<JsonString>()));
            // Keep the observation readable with a generic label if the source name is unavailable.
            copy_text(target["name"], next.http_name, true);
            read_utc_minute(text_of(metrics["last_success_at"].as<JsonString>()), next.http_last_success_utc);
            if (!latency.isNull()) {
                next.latency_ms = latency.as<std::uint16_t>();
            }
            next.history_count = count;
            first_http = false;
        }
    }
    return true;
}

void read_utc_minute(std::string_view utc, std::array<char, utc_minute_chars + 1>& output) {
    output.fill('\0');
    if (utc.size() < 20 || utc.back() != 'Z' || utc[4] != '-' || utc[7] != '-' ||
        (utc[10] != 'T' && utc[10] != 't') || utc[13] != ':' || utc[16] != ':') {
        return;
    }
    constexpr std::array digits{0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18};
    const auto is_digit = [](char byte) { return byte >= '0' && byte <= '9'; };
    for (const auto position : digits) {
        if (!is_digit(utc[position])) return;
    }
    const auto fraction = utc.substr(19, utc.size() - 20);
    if (!fraction.empty() && (fraction.front() != '.' || fraction.size() == 1 ||
                             !std::all_of(fraction.begin() + 1, fraction.end(), is_digit))) {
        return;
    }
    const auto pair = [utc](std::size_t position) {
        return (utc[position] - '0') * 10 + utc[position + 1] - '0';
    };
    const int year = pair(0) * 100 + pair(2);
    const int month = pair(5);
    const int day = pair(8);
    constexpr std::array month_days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12 || day < 1 || pair(11) > 23 || pair(14) > 59 || pair(17) > 60) {
        return;
    }
    const bool leap_day = month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > month_days[month - 1] + leap_day) return;

    std::memcpy(output.data(), utc.data(), utc_minute_chars);
    output[10] = ' ';
}

bool read_validity(JsonVariantConst value, std::uint32_t& output) {
    if (!value.is<std::uint32_t>() || value.as<std::uint32_t>() > 86'400) return false;
    output = value.as<std::uint32_t>();
    return true;
}

bool read_unsigned_metric(JsonVariantConst value, std::optional<std::uint16_t>& output) {
    if (value.isNull()) return true;
    if (!value.is<std::uint16_t>()) return false;
    output = value.as<std::uint16_t>();
    return true;
}

CollectionStatus collection_from(std::string_view value) {
    if (value == "pending") return CollectionStatus::pending;
    if (value == "current") return CollectionStatus::current;
    if (value == "unavailable") return CollectionStatus::unavailable;
    if (value == "rate_limited") return CollectionStatus::rate_limited;
    return CollectionStatus::legacy;
}

RunResult run_result(JsonObjectConst run) {
    const auto status = text_of(run["status"].as<JsonString>());
    if (status == "in_progress") return RunResult::working;
    if (status == "queued" || status == "pending" || status == "waiting" || status == "requested") {
        return RunResult::queued;
    }
    const auto conclusion = text_of(run["conclusion"].as<JsonString>());
    if (status == "completed") {
        if (conclusion == "success") return RunResult::passed;
        if (conclusion == "failure") return RunResult::failed;
        if (conclusion == "cancelled") return RunResult::cancelled;
        if (conclusion == "timed_out") return RunResult::timed_out;
    }
    return RunResult::reported;
}

bool read_project_workflow(JsonVariantConst value, ProjectDelivery& delivery) {
    if (value.isNull()) return true;
    const auto run = value.as<JsonObjectConst>();
    const auto branch = text_of(run["branch"].as<JsonString>());
    if (!run["status"].is<const char*>() || !run["branch"].is<const char*>() ||
        branch.size() > max_workflow_branch_bytes || branch.find('\0') != branch.npos) {
        return false;
    }
    auto length = std::min(branch.size(), delivery.branch.size() - 1);
    if (length < branch.size()) {
        while (length > 0 && (static_cast<unsigned char>(branch[length]) & 0xC0) == 0x80) --length;
    }
    if (length) std::memcpy(delivery.branch.data(), branch.data(), length);
    read_utc_minute(text_of(run["updated_at"].as<JsonString>()), delivery.updated_utc);
    delivery.result = run_result(run);
    return true;
}

using SelectedSourceIds = std::array<std::string_view, max_projects * 3>;

bool read_project_details(JsonVariantConst value, ProjectReading& project, SelectedSourceIds& source_ids) {
    if (value.isUnbound()) return true;
    auto& details = project.details;
    if (!value["fresh"].is<std::uint8_t>() || !value["missing"].is<std::uint8_t>() ||
        !value["open_incidents"].is<std::uint8_t>() || !read_validity(value["fresh_for_s"], details.fresh_for_s)) {
        return false;
    }
    details.fresh = value["fresh"].as<std::uint8_t>();
    details.missing = value["missing"].as<std::uint8_t>();
    details.open_incidents = value["open_incidents"].as<std::uint8_t>();
    if (details.fresh + details.missing > project.total || details.open_incidents + details.missing > project.total ||
        (details.fresh == 0) != (details.fresh_for_s == 0)) {
        return false;
    }
    const auto read_source = [&](JsonVariantConst entry, ProjectSource& source) {
        const auto id = text_of(entry["id"].as<JsonString>());
        if (id.empty() || id.size() > 64 || !std::all_of(id.begin(), id.end(), [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                       (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            }) || std::find(source_ids.begin(), source_ids.end(), id) != source_ids.end()) {
            return false;
        }
        const auto slot = std::find(source_ids.begin(), source_ids.end(), std::string_view{});
        if (slot == source_ids.end()) return false;
        *slot = id;
        return copy_text(entry["name"], source.name) && read_validity(entry["valid_for_s"], source.valid_for_s);
    };
    const auto http = value["http"];
    if (!http.isNull()) {
        if (!read_source(http, details.http.source) || !http["health"].is<const char*>() ||
            !read_unsigned_metric(http["status"], details.http.status) ||
            !read_unsigned_metric(http["latency_ms"], details.http.latency_ms) ||
            (details.http.status && (*details.http.status < 100 || *details.http.status > 999))) {
            return false;
        }
        details.http.health = health_from(text_of(http["health"].as<JsonString>()));
        details.http.reason = http_reason_from(text_of(http["reason"].as<JsonString>()));
        const auto attempts = http["attempts"];
        if (!attempts.isUnbound() &&
            (!copy_text(attempts["outcomes"], details.http.attempts) ||
             std::string_view(details.http.attempts.data()).find_first_not_of("SFU") != std::string_view::npos ||
             !read_validity(attempts["age_s"], details.http.latest_attempt_age_s))) {
            return false;
        }
        read_utc_minute(text_of(http["last_success_at"].as<JsonString>()), details.http.last_success_utc);
    }
    const auto host = value["host"];
    if (!host.isNull()) {
        if (!read_source(host, details.host.source) || !host["health"].is<const char*>() ||
            !read_percent(host["cpu_pct"], details.host.cpu_pct) || !read_percent(host["ram_pct"], details.host.ram_pct) ||
            !read_percent(host["disk_pct"], details.host.disk_pct)) {
            return false;
        }
        details.host.health = health_from(text_of(host["health"].as<JsonString>()));
    }
    const auto delivery = value["delivery"];
    if (!delivery.isNull()) {
        if (!read_source(delivery, details.delivery.source) || !delivery["collection_status"].is<const char*>() ||
            !read_project_workflow(delivery["workflow"], details.delivery)) {
            return false;
        }
        details.delivery.collection = collection_from(text_of(delivery["collection_status"].as<JsonString>()));
    }
    if (details.http.source.present() + details.host.source.present() + details.delivery.source.present() +
            details.missing > project.total) {
        return false;
    }
    const auto incident = value["incident"];
    if (incident.isNull() != (details.open_incidents == 0)) return false;
    if (!incident.isNull()) {
        const auto kind = text_of(incident["kind"].as<JsonString>());
        if ((kind != "http" && kind != "host") ||
            !copy_text(incident["name"], details.incident.source.name) ||
            !read_validity(incident["valid_for_s"], details.incident.source.valid_for_s)) {
            return false;
        }
        details.incident.is_host = kind == "host";
        read_utc_minute(text_of(incident["opened_at"].as<JsonString>()), details.incident.opened_utc);
        if (!details.incident.opened_utc.front()) return false;
    }
    details.available = true;
    return true;
}

bool read_projects(JsonVariantConst view, Snapshot& next) {
    if (view.isUnbound()) return true;
    const auto items = view["items"].as<JsonArrayConst>();
    const auto revision = view["revision"];
    const auto observation = view["observation"];
    if (!revision.is<std::uint32_t>() || !observation.is<std::uint64_t>() ||
        items.isNull() || items.size() > next.projects.size()) {
        return false;
    }
    next.projects_available = true;
    next.projects_revision = revision.as<std::uint32_t>();
    next.project_observation = observation.as<std::uint64_t>();
    SelectedSourceIds source_ids{};
    for (JsonObjectConst item : items) {
        auto& project = next.projects[next.project_count];
        if (!copy_text(item["id"], project.id) || !copy_text(item["name"], project.name) ||
            !copy_text(item["source"], project.source, true) ||
            !item["health"].is<const char*>() || !item["required"].is<std::uint8_t>() ||
            !item["verified_required"].is<std::uint8_t>() || !item["total"].is<std::uint8_t>() ||
            !item["valid_for_s"].is<std::uint32_t>() || !item["coverage_for_s"].is<std::uint32_t>()) {
            return false;
        }
        for (std::size_t index = 0; index < next.project_count; ++index) {
            if (next.projects[index].id == project.id) return false;
        }
        ++next.project_count;
        project.required = item["required"].as<std::uint8_t>();
        project.verified_required = item["verified_required"].as<std::uint8_t>();
        project.total = item["total"].as<std::uint8_t>();
        project.valid_for_s = item["valid_for_s"].as<std::uint32_t>();
        project.coverage_for_s = item["coverage_for_s"].as<std::uint32_t>();
        if (project.verified_required > project.required || project.required > project.total ||
            project.total > max_configured_targets || project.valid_for_s > 86'400 || project.coverage_for_s > 86'400) {
            return false;
        }
        const auto glyph = text_of(item["glyph"].as<JsonString>());
        if (glyph != "pulse" && glyph != "grid" && glyph != "focus") return false;
        project.glyph = glyph == "grid" ? ProjectGlyph::grid :
                        glyph == "focus" ? ProjectGlyph::focus : ProjectGlyph::pulse;
        project.health = health_from(text_of(item["health"].as<JsonString>()));
        if (project.health == Health::ok &&
            (project.required == 0 || project.verified_required != project.required ||
             project.valid_for_s == 0 || project.valid_for_s > project.coverage_for_s)) {
            project.health = Health::unknown;
        }
        read_utc_minute(text_of(item["observed_at"].as<JsonString>()), project.observed_utc);
        if (!read_project_details(item["details"], project, source_ids)) return false;
    }
    return true;
}

bool read_incidents(JsonArrayConst incidents, JsonArrayConst targets, Snapshot& next) {
    if (incidents.isNull() || incidents.size() > max_incidents || incidents.size() > next.open_incidents) {
        return false;
    }
    unsigned best_priority = 0;
    for (JsonObjectConst incident : incidents) {
        const auto title = incident["title"].as<JsonString>();
        if (title.isNull() || title.size() == 0 || title.size() > max_incident_title_bytes ||
            std::memchr(title.c_str(), 0, title.size()) != nullptr) {
            return false;
        }
        if (!incident["severity"].is<const char*>()) return false;
        const auto severity = health_from(text_of(incident["severity"].as<JsonString>()));
        const auto target_id = text_of(incident["target_id"].as<JsonString>());
        auto source = incident["target_id"];
        bool current = false;
        if (!target_id.empty()) {
            for (JsonObjectConst target : targets) {
                if (text_of(target["id"].as<JsonString>()) != target_id) {
                    continue;
                }
                const auto state = source_state(target);
                current = state.current() && ((severity == Health::critical && state.health == Health::critical) ||
                          (severity == Health::warning && (state.health == Health::critical ||
                                                           state.health == Health::warning)));
                if (target["name"].is<const char*>()) {
                    source = target["name"];
                }
                break;
            }
        }
        const unsigned priority = 1 + (current ? 2 : 0) + (severity == Health::critical ? 1 : 0);
        if (priority <= best_priority) continue;

        best_priority = priority;
        next.incident_title.fill('\0');
        std::memcpy(next.incident_title.data(), title.c_str(), title.size());
        next.incident_source.fill('\0');
        if (!copy_text(source, next.incident_source)) {
            copy_text(incident["target_id"], next.incident_source);
        }
        read_utc_minute(text_of(incident["opened_at"].as<JsonString>()), next.incident_opened_utc);
        next.incident_severity = severity;
        next.incident_current = current;
    }
    return true;
}

} // namespace

bool parse_snapshot(std::string_view json, Snapshot& previous) {
    if (json.empty() || json.size() > max_snapshot_bytes || json.find('\0') != json.npos) {
        return false;
    }
    Reader reader{json};
    JsonDocument document;
    if (deserializeJson(document, reader, DeserializationOption::NestingLimit(8)) ||
        reader.remaining.find_first_not_of(" \t\r\n") != json.npos) {
        return false;
    }
    const auto root = document.as<JsonObjectConst>();
    if (!root["schema_version"].is<unsigned>() || root["schema_version"].as<unsigned>() != 1 ||
        !root["sequence"].is<std::uint64_t>() ||
        !root["truncated"].is<bool>() || !root["mode"].is<const char*>()) {
        return false;
    }
    Snapshot next;
    next.sequence = root["sequence"].as<std::uint64_t>();
    const auto mode = text_of(root["mode"].as<JsonString>());
    if (mode == "live") {
        next.mode = Mode::live;
    } else if (mode != "demo") {
        return false;
    }
    if (!copy_text(root["generation"], next.generation) || !read_layout(root["layout"], next.home) ||
        !read_projects(root["projects"], next) || !read_summary(root["summary"].as<JsonObjectConst>(), next) ||
        !read_targets(root["targets"].as<JsonArrayConst>(), root["truncated"].as<bool>(), next) ||
        !read_incidents(root["incidents"].as<JsonArrayConst>(), root["targets"].as<JsonArrayConst>(), next)) {
        return false;
    }
    previous = next;
    return true;
}

std::uint64_t project_age_from_header(std::string_view value) {
    if (value.empty()) return unknown_project_age_s;
    std::uint64_t seconds = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, seconds);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::min(seconds, unknown_project_age_s) : unknown_project_age_s;
}

std::uint64_t project_age_at_receipt(std::uint64_t reported_s, std::uint64_t request_ms) {
    const auto request_seconds = request_ms / 1000 + (request_ms % 1000 != 0);
    return std::min(std::min(reported_s, unknown_project_age_s) + request_seconds, unknown_project_age_s);
}

bool SnapshotState::accept(std::string_view json, std::uint64_t monotonic_ms,
                           std::uint64_t initial_project_age) {
    Snapshot next;
    if (!parse_snapshot(json, next)) {
        return false;
    }
    accept_snapshot(next, monotonic_ms, initial_project_age);
    return true;
}

void SnapshotState::accept_snapshot(const Snapshot& next, std::uint64_t monotonic_ms,
                                    std::uint64_t initial_project_age) {
    if (!has_snapshot_ || next.sequence != snapshot_.sequence || next.generation != snapshot_.generation) {
        received_at_ms_ = monotonic_ms;
    }
    if (next.project_count != 0) {
        const bool same_observation = has_snapshot_ && snapshot_.project_count != 0 &&
            snapshot_.generation == next.generation && snapshot_.project_observation == next.project_observation;
        const auto elapsed = same_observation ? projects_age_seconds(monotonic_ms) : 0;
        projects_age_at_receipt_s_ = std::max(elapsed, std::min(initial_project_age, unknown_project_age_s));
        projects_received_at_ms_ = monotonic_ms;
    }
    snapshot_ = next;
    has_snapshot_ = true;
    online_ = true;
}

bool SnapshotState::confirm_not_modified() {
    if (!has_snapshot_) {
        return false;
    }
    online_ = true;
    return true;
}

void SnapshotState::mark_offline() {
    online_ = false;
}

bool SnapshotState::has_snapshot() const {
    return has_snapshot_;
}

bool SnapshotState::online() const {
    return online_;
}

const Snapshot& SnapshotState::snapshot() const {
    return snapshot_;
}

std::uint64_t SnapshotState::age_seconds(std::uint64_t monotonic_ms) const {
    if (!has_snapshot_ || monotonic_ms <= received_at_ms_) {
        return 0;
    }
    return (monotonic_ms - received_at_ms_) / 1000;
}

std::uint64_t SnapshotState::projects_age_seconds(std::uint64_t monotonic_ms) const {
    if (!has_snapshot_ || snapshot_.project_count == 0) return 0;
    const auto elapsed = monotonic_ms <= projects_received_at_ms_ ? 0 : (monotonic_ms - projects_received_at_ms_) / 1000;
    return projects_age_at_receipt_s_ + elapsed;
}

bool SnapshotState::stale(std::uint64_t monotonic_ms) const {
    return has_snapshot_ && snapshot_.stale_after_s > 0 &&
           age_seconds(monotonic_ms) >= snapshot_.stale_after_s;
}

} // namespace opsglyph
