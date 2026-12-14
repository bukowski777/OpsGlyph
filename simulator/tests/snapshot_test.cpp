#include "model/demo_replay.hpp"
#include "model/display_settings.hpp"
#include "model/snapshot.hpp"
#include "net/poll_result.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

using opsglyph::Health;
using opsglyph::Snapshot;
using opsglyph::SnapshotState;
using opsglyph::parse_snapshot;

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string fixture(const std::string& directory, const char* name) {
    const std::string path = directory + "/" + name + ".json";
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot open " + path);
    }
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string replace(std::string json, std::string_view from, std::string_view to) {
    const auto position = json.find(from);
    check(position != std::string::npos, "Test mutation did not match the fixture");
    json.replace(position, from.size(), to);
    return json;
}

void check_poll_retry() {
    using Kind = opsglyph::PollEventKind;
    for (auto first : {Kind::body_timeout, Kind::body_incomplete, Kind::transport_interrupted}) {
        for (auto second : {Kind::updated, Kind::body_timeout, Kind::body_incomplete,
                            Kind::offline, Kind::transport_interrupted, Kind::body_too_large,
                            Kind::response_rejected}) {
            unsigned calls = 0;
            const auto result = opsglyph::pollWithRetry([&](bool force_full) {
                check(force_full == (calls != 0), "Only the retry must force a full response");
                return calls++ == 0 ? first : second;
            });
            check(calls == 2, "A transient poll failure must trigger exactly one immediate retry");
            check(result.kind == second && result.retry_reason == first,
                  "Only the final outcome should reach the display, retaining the retry reason");
        }
    }
    for (auto first : {Kind::updated, Kind::not_modified, Kind::offline, Kind::body_too_large,
                       Kind::response_rejected, Kind::wifi_unavailable, Kind::clock_invalid}) {
        unsigned calls = 0;
        const auto result = opsglyph::pollWithRetry([&](bool force_full) {
            check(!force_full, "Unexpected unconditional request");
            ++calls;
            return first;
        });
        check(calls == 1 && result.kind == first && !result.retry_reason, "Unexpected retry");
    }
}

void check_demo_replay(const opsglyph::DemoReplay::Fixtures& fixtures, std::string_view live) {
    opsglyph::DemoReplay replay;
    Snapshot shown;
    check(!replay.active() && replay.advance(fixtures, shown) && replay.active() &&
              shown.mode == opsglyph::Mode::demo && shown.sequence == 1 && shown.health == Health::ok,
          "A DEMO session must start healthy");

    auto invalid = fixtures;
    invalid[1] = "{";
    check(!replay.advance(invalid, shown) && shown.sequence == 1 && shown.health == Health::ok,
          "An invalid fixture changed the visible DEMO snapshot");
    invalid[1] = live;
    check(!replay.advance(invalid, shown) && shown.sequence == 1 && shown.mode == opsglyph::Mode::demo,
          "A LIVE fixture changed the visible DEMO snapshot");
    check(replay.advance(fixtures, shown) && shown.sequence == 2 && shown.open_incidents == 1,
          "A rejected fixture skipped the incident");
    check(replay.advance(fixtures, shown) && shown.sequence == 3 && shown.open_incidents == 0,
          "The incident did not recover");
    check(replay.advance(fixtures, shown) && shown.sequence == 1, "The replay did not wrap to healthy");
    check(replay.advance(fixtures, shown) && shown.sequence == 2, "The second cycle did not reach incident");

    replay.reset();
    check(!replay.active(), "Leaving DEMO did not end the session");
    invalid[0] = "{";
    check(!replay.advance(invalid, shown) && !replay.active() && shown.sequence == 2,
          "A bad initial fixture entered DEMO or changed the visible snapshot");
    check(replay.advance(fixtures, shown) && shown.sequence == 1, "Re-entering DEMO did not start healthy");

    std::array<double, 120> samples{};
    for (auto& sample : samples) {
        const auto start = std::chrono::steady_clock::now();
        const bool advanced = replay.advance(fixtures, shown);
        sample = std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - start).count();
        check(advanced, "DEMO sample was rejected");
    }
    std::sort(samples.begin(), samples.end());
    const auto p95 = samples[113];
    std::cout << "DEMO replay: " << samples.size() << " decode and phase transitions, p95 "
              << p95 << " ms\n";
    check(p95 <= 5, "Desktop DEMO replay exceeded its p95 budget of 5 ms");
}

void check_display_settings() {
    opsglyph::DisplaySettings settings;
    check(!settings.quiet() && settings.brightness() == 160, "Default backlight changed");
    for (auto normal : {80, 120, 160}) {
        settings.cycle_brightness();
        check(settings.brightness() == normal, "Brightness step is missing");
        settings.toggle_quiet();
        const opsglyph::DisplaySettings restored(settings.encoded());
        check(restored.quiet() && restored.brightness() == normal / 2,
              "Restoring Quiet lost the dimmed backlight");
        settings.toggle_quiet();
        check(settings.brightness() == normal, "Disabling Quiet lost the selected brightness");
    }
    for (unsigned byte = 0; byte <= 255; ++byte) {
        const opsglyph::DisplaySettings restored(static_cast<std::uint8_t>(byte));
        check(restored.brightness() >= 40 && restored.brightness() <= 160,
              "A stored setting can blank or overdrive the backlight");
        if (byte > 5) check(!restored.quiet() && restored.brightness() == 160,
                            "Invalid stored settings should revert to the boot default");
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "Expected the fixture directory");
        check_display_settings();
        check_poll_retry();
        const auto healthy = fixture(argv[1], "healthy");
        const auto incident = fixture(argv[1], "incident");
        const auto recovered = fixture(argv[1], "recovered");
        const auto project_views = fixture(argv[1], "project-views");

        Snapshot portfolio;
        check(parse_snapshot(project_views, portfolio) && portfolio.project_count == 2 &&
                  std::string_view(portfolio.projects[0].id.data()) == "demo-sky-project" &&
                  portfolio.projects[0].details.http.latency_ms == 73 &&
                  portfolio.projects[0].details.delivery.result == opsglyph::RunResult::passed &&
                  portfolio.projects[1].details.http.status == 503 &&
                  !portfolio.projects[1].details.delivery.source.present(),
              "Per-project observations did not retain their assigned sources");
        const auto with_attempts = [&](const std::string& value) {
            return replace(project_views, R"("status": 503)", R"("status": 503, "attempts": )" + value);
        };
        const auto full = with_attempts(R"({"outcomes":"SFUSFUSFUSFUSFUSFUSFUSFU","age_s":86400})");
        const auto& http = portfolio.projects[1].details.http;
        check(parse_snapshot(full, portfolio) && std::string_view(http.attempts.data()) == "SFUSFUSFUSFUSFUSFUSFUSFU" &&
                  http.latest_attempt_age_s == 86400 && !portfolio.projects[0].details.http.attempts.front(),
              "Full HTTP history was lost or assigned to another project");
        for (const auto* invalid : {
                 "null", "[]", "{}", R"({"outcomes":"","age_s":0})", R"({"outcomes":"S"})",
                 R"({"outcomes":"SF?","age_s":1})", R"({"outcomes":"SF\u0000U","age_s":1})",
                 R"({"outcomes":"SFUSFUSFUSFUSFUSFUSFUSFUS","age_s":1})",
                 R"({"outcomes":"U","age_s":-1})", R"({"outcomes":"U","age_s":86401})"}) {
            check(!parse_snapshot(with_attempts(invalid), portfolio) && http.latest_attempt_age_s == 86400,
                  "Invalid HTTP history accepted or previous snapshot lost");
        }
        check(parse_snapshot(project_views, portfolio) && !http.attempts.front() && !http.latest_attempt_age_s,
              "Legacy snapshot retained an earlier HTTP history");
        const auto invalid_status = replace(project_views, "\"status\": 503", "\"status\": 99");
        const auto duplicate_source = replace(project_views, R"("http": {"id": "demo-harbor-http")",
                                              R"("http": {"id": "demo-sky-http")");
        const auto duplicate_project = replace(project_views, "demo-harbor-project", "demo-sky-project");
        const auto invalid_age = replace(project_views, "\"fresh_for_s\": 45", "\"fresh_for_s\": 86401");
        check(!parse_snapshot(invalid_status, portfolio) && !parse_snapshot(duplicate_source, portfolio) &&
                  !parse_snapshot(duplicate_project, portfolio) && !parse_snapshot(invalid_age, portfolio) &&
                  portfolio.projects[1].details.http.status == 503,
              "Malformed details replaced the previous valid snapshot");

        Snapshot state;
        check(parse_snapshot(healthy, state), "Healthy fixture was rejected");
        check(state.mode == opsglyph::Mode::demo && state.health == Health::ok,
              "Synthetic mode or health was lost");
        check(state.sequence == 1 && state.fresh_targets == 2 && state.total_targets == 2 && state.latency_ms == 42 &&
                  state.history_count == 8 && state.stale_after_s == 30 && state.visible_sources_nominal,
              "Healthy metrics were not projected");
        check(state.home.count == 4 && state.home.blocks[0] == opsglyph::HomeBlock::health,
              "Fixtures without a layout should keep the default Home blocks");
        for (const auto ttl : {65'535u, 65'536u, 86'400u, 86'401u}) {
            const auto field = std::string(R"("ttl_s": )") + std::to_string(ttl);
            const auto adjusted = replace(replace(healthy, R"("ttl_s": 45)", field), R"("ttl_s": 30)", field);
            if (ttl <= 86'400u) {
                check(parse_snapshot(adjusted, state) && state.stale_after_s == ttl,
                      "Terminal rejected or truncated a valid v1 TTL");
            } else {
                const auto previous_ttl = state.stale_after_s;
                check(!parse_snapshot(adjusted, state) && state.stale_after_s == previous_ttl,
                      "Out-of-range TTL replaced the last accepted snapshot");
            }
        }
        const auto initial_live = replace(replace(healthy, "\"mode\": \"demo\"", "\"mode\": \"live\""),
                                          "\"sequence\": 1", "\"sequence\": 0");
        check(parse_snapshot(initial_live, state) && state.sequence == 0 && state.mode == opsglyph::Mode::live,
              "The initial LIVE snapshot should decode before the first poll");
        check_demo_replay({healthy, incident, recovered}, initial_live);

        const std::string details = R"json({
          "schema_version":1,"generation":"detail-1","sequence":9,
          "generated_at":"2026-12-04T10:02:03Z","mode":"demo",
          "summary":{"health":"warning","fresh":2,"total":2,"open_incidents":1},
          "targets":[
            {"id":"host-1","name":"Edge node","kind":"host","health":"warning",
             "freshness":"fresh","observed_at":"2026-12-04T10:02:00Z","ttl_s":30,
             "metrics":{"cpu_pct":18.5,"ram_pct":42,"disk_pct":84.25,"uptime_s":90061}},
            {"id":"github-1","name":"Deploy","kind":"github","health":"ok",
             "freshness":"fresh","observed_at":"2026-12-04T10:02:03Z","ttl_s":90,
             "metrics":{"collection_status":"current","workflow":{"status":"completed","conclusion":"success",
             "duration_s":123,"updated_at":"2026-12-04T10:02:03Z","branch":"main"}}}
          ],
          "incidents":[{"id":"inc-1","target_id":"host-1","severity":"warning",
            "title":"Disk usage high","opened_at":"2026-12-04T10:01:00Z"}],"truncated":false
        })json";
        const auto grouped = replace(details, R"("summary":{)", R"(
          "projects":{"revision":8,"observation":1,"items":[{
            "id":"demo-app","name":"DEMO App","glyph":"focus","health":"ok",
            "required":1,"verified_required":1,"coverage_for_s":30,"valid_for_s":30,"total":2,
            "source":null,"observed_at":null
          }]},
          "summary":{)");
        check(parse_snapshot(grouped, state) && state.projects_available && state.project_count == 1 &&
                  state.projects_revision == 8 &&
                  state.projects[0].health == Health::ok && state.projects[0].valid_for_s == 30,
              "The optional project view was not decoded");
        const auto empty_grouped = replace(details, R"("summary":{)", R"(
          "projects":{"revision":9,"observation":2,"items":[]},
          "summary":{)");
        Snapshot empty_projects;
        check(parse_snapshot(empty_grouped, empty_projects) && empty_projects.projects_available &&
                  empty_projects.project_count == 0 && empty_projects.projects_revision == 9,
              "An empty grouped project view was not distinguished from a legacy snapshot");
        SnapshotState project_clock;
        const auto delayed_age = opsglyph::project_age_at_receipt(opsglyph::project_age_from_header("29"), 2'000);
        check(project_clock.accept(grouped, 1'000, delayed_age) &&
                  project_clock.projects_age_seconds(1'000) == 31,
              "An observation that expired during transport was accepted as current");
        auto layout_only = state;
        ++layout_only.projects_revision;
        project_clock.accept_snapshot(layout_only, 5'000, 0);
        check(project_clock.projects_age_seconds(5'000) == 35,
              "A project layout change refreshed an old observation");
        ++layout_only.project_observation;
        project_clock.accept_snapshot(layout_only, 8'000, 1);
        check(project_clock.projects_age_seconds(8'000) == 1 && project_clock.age_seconds(8'000) == 7,
              "Provider revalidation failed to renew project coverage independently");
        check(opsglyph::project_age_from_header("31") == 31 &&
                  opsglyph::project_age_from_header("bad") == opsglyph::unknown_project_age_s,
              "The project age header was not validated");
        const auto inconsistent = replace(grouped, R"("valid_for_s":30)", R"("valid_for_s":31)");
        Snapshot degraded_project;
        check(parse_snapshot(inconsistent, degraded_project) &&
                  degraded_project.projects[0].health == Health::unknown,
              "Healthy exceeded the verified required coverage");
        const auto invalid = replace(grouped, R"("valid_for_s":30,"total":2)", R"("valid_for_s":30,"total":0)");
        check(!parse_snapshot(invalid, state) && state.project_count == 1 && state.projects_revision == 8,
              "Invalid group coverage changed the last accepted snapshot");
        check(parse_snapshot(details, state) && !state.projects_available && state.project_count == 0,
              "Legacy detail metrics fixture was rejected or presented as an empty grouped view");
        check(state.has_host && state.host_cpu_pct == 18.5F && state.host_ram_pct == 42.0F &&
                  state.host_disk_pct == 84.25F && state.host_uptime_s == 90'061 &&
                  std::string_view(state.host_name.data()) == "Edge node",
              "Host metrics or uptime were not projected");
        check(state.has_workflow && std::string_view(state.workflow_status.data()) == "completed" &&
                  std::string_view(state.workflow_conclusion.data()) == "success" &&
                  state.workflow_duration_s == 123 &&
                  std::string_view(state.workflow_branch.data()) == "main" &&
                  std::string_view(state.workflow_updated_utc.data()) == "2026-12-04 10:02" &&
                  state.github_collection == opsglyph::CollectionStatus::current,
              "Workflow details were not projected");
        const auto limited = replace(details, R"("collection_status":"current")",
                                              R"("collection_status":"rate_limited")");
        check(parse_snapshot(limited, state) &&
                  state.github_collection == opsglyph::CollectionStatus::rate_limited &&
                  state.has_workflow && state.workflow_duration_s == 123,
              "Rate limiting lost the last available workflow");
        check(state.delivery.current() && state.host.current() && !state.visible_sources_nominal,
              "Per-source state was not projected");
        check(state.incident_severity == Health::warning && state.incident_current &&
                  std::string_view(state.incident_source.data()) == "Edge node",
              "Incident context did not preserve severity or provenance");
        const auto stale_host = replace(details, "\"freshness\":\"fresh\"", "\"freshness\":\"stale\"");
        check(parse_snapshot(stale_host, state) && state.host.freshness == opsglyph::Freshness::stale &&
                  !state.host.current() && !state.incident_current && !state.visible_sources_nominal &&
                  state.host_cpu_pct == 18.5F,
              "A stale source lost history or still appeared current");
        const auto unavailable = replace(details, "\"health\":\"ok\"", "\"health\":\"unknown\"");
        check(parse_snapshot(unavailable, state) && !state.delivery.current() && state.has_workflow,
              "A collector error in the TTL window still appeared current");
        const auto missing_target = replace(healthy, "\"total\": 2", "\"total\": 3");
        check(parse_snapshot(missing_target, state) && !state.visible_sources_nominal,
              "Missing required observations must fail closed even in a valid snapshot");
        const auto missing_origin = replace(details, "\"target_id\":\"host-1\"", "\"target_id\":\"omitted-source\"");
        check(parse_snapshot(missing_origin, state) && !state.incident_current &&
                  std::string_view(state.incident_source.data()) == "omitted-source",
              "An omitted source should keep its ID without claiming a confirmed incident");

        SnapshotState delivered;
        check(delivered.accept(healthy, 1'000), "Initial delivered snapshot was rejected");
        check(delivered.has_snapshot() && delivered.online() && delivered.age_seconds(1'000) == 0 &&
                  !delivered.stale(1'000),
              "Initial delivery did not establish fresh online state");
        const auto configured = replace(healthy, "\"truncated\": false",
                                        "\"truncated\": false, \"layout\": [\"incidents\", \"delivery\"]");
        check(delivered.accept(configured, 2'000) && delivered.snapshot().home.count == 2 &&
                  delivered.snapshot().home.blocks[0] == opsglyph::HomeBlock::incidents &&
                  delivered.snapshot().home.blocks[1] == opsglyph::HomeBlock::delivery &&
                  delivered.age_seconds(2'000) == 1,
              "A display change should preserve both the chosen order and the age of the same snapshot");
        check(!delivered.accept(replace(configured, "\"delivery\"", "\"incidents\""), 2'000) &&
                  delivered.snapshot().home.blocks[1] == opsglyph::HomeBlock::delivery,
              "A repeated Home block should leave the last valid view intact");
        check(delivered.confirm_not_modified(), "304 rejected an existing cached snapshot");
        check(delivered.online() && delivered.age_seconds(6'999) == 5 && !delivered.stale(6'999),
              "304 incorrectly refreshed the observation age");
        delivered.mark_offline();
        check(!delivered.online() && delivered.has_snapshot() && delivered.age_seconds(31'999) == 30 &&
                  delivered.stale(31'999) && delivered.snapshot().latency_ms == 42,
              "Offline transition erased data or failed to age it monotonically");
        check(delivered.accept(recovered, 40'000) && delivered.online() &&
                  delivered.age_seconds(40'000) == 0 && !delivered.stale(40'000) &&
                  delivered.snapshot().latency_ms == 46,
              "A valid reconnect did not replace and refresh the cached snapshot");

        Snapshot device_observation;
        SnapshotState device_delivery;
        check(parse_snapshot(healthy, device_observation), "Initial device observation was rejected");
        device_delivery.accept_snapshot(device_observation, 1'000);
        check(parse_snapshot(configured, device_observation), "Configured device observation was rejected");
        device_delivery.accept_snapshot(device_observation, 41'000);
        check(device_delivery.online() && device_delivery.stale(41'000) &&
                  device_delivery.age_seconds(41'000) == 40 &&
                  device_delivery.snapshot().home.blocks[0] == opsglyph::HomeBlock::incidents,
              "Layout-only device updates must preserve observation age and apply the new layout");
        check(parse_snapshot(recovered, device_observation), "Next device observation was rejected");
        device_delivery.accept_snapshot(device_observation, 42'001);
        check(device_delivery.age_seconds(42'000) == 0 && !device_delivery.stale(42'000),
              "A network event received after the render tick must not underflow its age");

        SnapshotState empty_delivery;
        check(!empty_delivery.confirm_not_modified() && !empty_delivery.has_snapshot(),
              "304 without a cached snapshot was accepted");

        check(parse_snapshot(incident, state), "Incident fixture was rejected");
        check(state.health == Health::critical && state.open_incidents == 1 && !state.latency_ms &&
                  std::string_view(state.incident_title.data()) == "Web API timed out",
              "Missing latency or the active incident was misrepresented");

        check(parse_snapshot(recovered, state), "Recovery fixture was rejected");
        check(state.health == Health::ok && state.open_incidents == 0 && state.latency_ms == 46 &&
                  state.incident_title.front() == '\0',
              "Recovery retained a resolved incident");

        const auto unknown = replace(healthy, "\"health\": \"ok\"", "\"health\": \"new-status\"");
        check(parse_snapshot(unknown, state) && state.health == Health::unknown,
              "Future health enum should display unknown");
        const auto suffixed = replace(healthy, "\"health\": \"ok\"", "\"health\": \"ok\\u0000new-status\"");
        check(parse_snapshot(suffixed, state) && state.health == Health::unknown,
              "An embedded zero must not make an unknown state appear healthy");

        const std::array malformed{
            replace(incident, "\"schema_version\": 1", "\"schema_version\": 2"),
            replace(incident, "\"fresh\": 2", "\"fresh\": 32"),
            replace(incident, "\"latency_ms\": null", "\"latency_ms\": -1"),
            replace(incident, "\"latency_ms\": null", "\"latency_ms\": \"42\""),
            replace(incident, "\"Web API timed out\"", "\"" + std::string(81, 'x') + "\""),
            replace(incident, "\"truncated\": false",
                    "\"truncated\": false, \"extension\": [[[[[[[[[0]]]]]]]]]"),
            replace(healthy, "[36, 44, 38, 42, 48, 41, 47, 42]",
                    "[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24]"),
            incident + "{}",
            incident.substr(0, incident.size() / 2),
            incident + std::string(opsglyph::max_snapshot_bytes - incident.size() + 1, ' '),
            replace(details, "18.5", "118.5"),
            replace(details, "\"duration_s\":123", "\"duration_s\":-1"),
            replace(details, "\"status\":\"completed\"", "\"status\":\"" + std::string(41, 'x') + "\""),
        };
        check(parse_snapshot(recovered, state), "Cannot seed state for rejection tests");
        for (const auto& candidate : malformed) {
            check(!parse_snapshot(candidate, state), "A malformed payload was accepted");
            check(state.health == Health::ok && state.latency_ms == 46,
                  "A rejection erased the last good state");
        }

        const std::string full_body = replace(
            incident, "\"truncated\": false",
            "\"truncated\": false,\"extension\":\"" +
                std::string(opsglyph::max_snapshot_bytes - incident.size() - 15, 'x') + "\"");
        check(full_body.size() == opsglyph::max_snapshot_bytes, "Expected exactly 12 KiB");
        std::array<double, 120> samples{};
        for (auto& sample : samples) {
            const auto start = std::chrono::steady_clock::now();
            check(parse_snapshot(full_body, state), "12 KiB snapshot was rejected");
            sample = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - start).count();
        }
        std::sort(samples.begin(), samples.end());
        const auto p95 = samples[113];
        std::cout << "snapshot: 3 fixtures, enum fallback, rejection/atomicity, 12 KiB: "
                  << samples.size() << " samples, p95 " << p95 << " ms\n";
        check(p95 <= 5, "Desktop parse exceeded its p95 budget of 5 ms");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
