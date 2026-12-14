#define SDL_MAIN_HANDLED
#include "http_client.hpp"
#include "ui/overview.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using opsglyph::Overview;
using opsglyph::Snapshot;
using opsglyph::SnapshotState;
using opsglyph::View;
using Clock = std::chrono::steady_clock;

constexpr std::array names{"healthy", "incident", "recovered"};
constexpr int button_x(std::size_t index) {
    return 12 + static_cast<int>(index) * 114;
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string read_fixture(const fs::path& path) {
    std::string bytes(opsglyph::max_snapshot_bytes + 1, '\0');
    std::ifstream input(path, std::ios::binary);
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad()) throw std::runtime_error("Cannot read fixture: " + path.filename().string());
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    return bytes;
}

std::array<Snapshot, names.size()> load(const fs::path& directory) {
    std::array<Snapshot, names.size()> snapshots;
    for (std::size_t index = 0; index < names.size(); ++index) {
        const auto path = directory / (std::string(names[index]) + ".json");
        if (!opsglyph::parse_snapshot(read_fixture(path), snapshots[index]) ||
            snapshots[index].mode != opsglyph::Mode::demo) {
            throw std::runtime_error("Invalid DEMO snapshot: " + path.filename().string());
        }
    }
    return snapshots;
}

class Scene {
public:
    Scene(lv_obj_t* root, const std::array<Snapshot, names.size()>& snapshots, lv_group_t* group)
        : overview_(root, group), snapshots_(snapshots) {}

    void select(std::size_t selected) {
        selected_ = selected;
        overview_.show(snapshots_[selected]);
    }

    std::size_t selected() const {
        return selected_;
    }

    void select_view(View view) { overview_.select(view); }
    View selected_view() const { return overview_.selected(); }
    void update_device(opsglyph::DeviceStatus status) { overview_.update_device(status); }
    void update_uptime() {
        const auto elapsed = SDL_GetTicks64() / 1000;
        if (elapsed != uptime_s_) {
            uptime_s_ = elapsed;
            overview_.update_device({elapsed, std::nullopt});
        }
    }
    void show_snapshot(const Snapshot& snapshot, opsglyph::DeliveryStatus delivery = {}) {
        overview_.show(snapshot, delivery);
    }

    void show_delivery(const SnapshotState& state, std::uint64_t now_ms) {
        const Snapshot empty;
        overview_.show(state.has_snapshot() ? state.snapshot() : empty,
                       {state.online(), state.stale(now_ms), state.age_seconds(now_ms), state.has_snapshot(),
                        false, state.projects_age_seconds(now_ms)});
    }

private:
    Overview overview_;
    const std::array<Snapshot, names.size()>& snapshots_;
    std::size_t selected_ = 0;
    std::uint64_t uptime_s_ = 0;
};

void tick_for(std::chrono::milliseconds duration) {
    const auto until = Clock::now() + duration;
    while (Clock::now() < until) {
        lv_timer_handler();
        SDL_Delay(1);
    }
}

void click_at(SDL_Window* window, int x, int y) {
    SDL_Event event{};
    event.button.type = SDL_MOUSEBUTTONDOWN;
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.state = SDL_PRESSED;
    event.button.x = x;
    event.button.y = y;
    require(SDL_PushEvent(&event) == 1, "Could not press navigation button");
    tick_for(std::chrono::milliseconds(45));
    event.button.type = SDL_MOUSEBUTTONUP;
    event.button.state = SDL_RELEASED;
    require(SDL_PushEvent(&event) == 1, "Could not release navigation button");
    tick_for(std::chrono::milliseconds(45));
}

void click(SDL_Window* window, std::size_t index) {
    click_at(window, button_x(index) + 54, 290);
}

void drag_up(SDL_Window* window, const lv_area_t& area) {
    const auto window_id = SDL_GetWindowID(window);
    const auto x = (area.x1 + area.x2) / 2;
    SDL_Event event{};
    event.button.type = SDL_MOUSEBUTTONDOWN;
    event.button.windowID = window_id;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.state = SDL_PRESSED;
    event.button.x = x;
    event.button.y = area.y2 - 4;
    require(SDL_PushEvent(&event) == 1, "Could not press within Events detail");
    tick_for(std::chrono::milliseconds(45));
    event.motion.type = SDL_MOUSEMOTION;
    event.motion.windowID = window_id;
    event.motion.state = SDL_BUTTON_LMASK;
    event.motion.x = x;
    event.motion.y = area.y1 + 4;
    require(SDL_PushEvent(&event) == 1, "Could not drag within Events detail");
    tick_for(std::chrono::milliseconds(45));
    event.button.type = SDL_MOUSEBUTTONUP;
    event.button.windowID = window_id;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.state = SDL_RELEASED;
    require(SDL_PushEvent(&event) == 1, "Could not release Events detail");
    tick_for(std::chrono::milliseconds(45));
}

void press(SDL_Window* window, SDL_Keycode key) {
    SDL_Event event{};
    event.key.type = SDL_KEYDOWN;
    event.key.windowID = SDL_GetWindowID(window);
    event.key.state = SDL_PRESSED;
    event.key.keysym.sym = key;
    require(SDL_PushEvent(&event) == 1, "Could not press navigation key");
    tick_for(std::chrono::milliseconds(45));
    event.key.type = SDL_KEYUP;
    event.key.state = SDL_RELEASED;
    require(SDL_PushEvent(&event) == 1, "Could not release navigation key");
    tick_for(std::chrono::milliseconds(45));
}

lv_obj_t* visible_label(lv_obj_t* object, std::string_view text) {
    if (lv_obj_is_hidden(object)) {
        return nullptr;
    }
    if (lv_obj_check_type(object, &lv_label_class) && lv_label_get_text(object) == text) {
        return object;
    }
    for (std::uint32_t index = 0; index < lv_obj_get_child_count(object); ++index) {
        if (auto* match = visible_label(lv_obj_get_child(object, index), text)) {
            return match;
        }
    }
    return nullptr;
}

void replace_fixture_text(std::string& json, std::string_view from, std::string_view to) {
    const auto position = json.find(from);
    require(position != std::string::npos, "Test mutation did not match the fixture");
    json.replace(position, from.size(), to);
}

void capture(lv_display_t* display, Scene& scene, const fs::path& fixtures, const fs::path& directory) {
    fs::create_directories(directory);
    auto* window = lv_sdl_window_get_window(display);
    lv_mem_monitor_t startup_heap{};
    lv_mem_monitor(&startup_heap);
    std::cerr << "LVGL startup pool: " << startup_heap.free_size << " B free, "
              << startup_heap.free_biggest_size << " B largest block\n";
    press(window, SDLK_RETURN);
    press(window, SDLK_TAB);
    press(window, SDLK_RETURN);
    require(scene.selected_view() == View::infra, "Keyboard could not select the Infra view");
    click(window, 0);
    require(scene.selected_view() == View::overview, "SDL pointer could not return to Pulse");
    auto* root = lv_display_get_screen_active(display);
    require(visible_label(root, "No snapshot") && visible_label(root, "Waiting for first snapshot"),
            "The renderer startup claimed a fixture or a connection");
    Snapshot incomplete;
    incomplete.health = opsglyph::Health::ok;
    incomplete.total_targets = 2;
    incomplete.fresh_targets = 1;
    scene.select_view(View::overview);
    scene.show_snapshot(incomplete);
    require(visible_label(root, "Unknown"), "Incomplete source data must never be shown as Healthy");
    const auto rendered = [root](const char* text) {
        auto* match = visible_label(root, text);
        if (!match) throw std::runtime_error(std::string("Missing visible label: ") + text);
        return match;
    };
    const auto tap_label = [&](const char* text) {
        auto* object = rendered(text);
        if (lv_obj_is_clickable(lv_obj_get_parent(object))) {
            object = lv_obj_get_parent(object);
        }
        lv_obj_update_layout(object);
        lv_area_t bounds{};
        lv_obj_get_coords(object, &bounds);
        click_at(window, (bounds.x1 + bounds.x2) / 2, (bounds.y1 + bounds.y2) / 2);
    };
    unsigned frames = 0;
    const auto save = [&](const char* name) {
        lv_refr_now(display);
        auto* surface = SDL_GetWindowSurface(window);
        require(surface && surface->w == 480 && surface->h == 320, "Expected a 480 by 320 frame");
        const auto artifact = directory / (std::string(name) + ".bmp");
        require(SDL_SaveBMP(surface, artifact.string().c_str()) == 0, SDL_GetError());
        ++frames;
    };

    const auto healthy_json = read_fixture(fixtures / "healthy.json");
    const auto incident_json = read_fixture(fixtures / "incident.json");
    SnapshotState observed;
    for (const auto* health : {"critical", "warning"}) {
        auto inconsistent = healthy_json;
        const auto replacement = std::string("\"kind\": \"http\", \"health\": \"") + health + '"';
        replace_fixture_text(inconsistent, "\"kind\": \"http\", \"health\": \"ok\"", replacement);
        require(observed.accept(inconsistent, 0), "Valid v1 fixture with inconsistent health was rejected");
        scene.show_delivery(observed, 0);
        rendered("Unknown");
        rendered("Source health unverified");
        require(!visible_label(root, "Healthy"), "A non-nominal source was shown as Healthy");
    }

    auto paused = healthy_json;
    replace_fixture_text(paused, "\"summary\": {\"health\": \"ok\"", "\"summary\": {\"health\": \"disabled\"");
    require(observed.accept(paused, 1'000), "Valid v1 paused fixture was rejected");
    scene.show_delivery(observed, 1'000);
    rendered("Paused");
    rendered("Source monitoring paused");
    rendered("Online  /  Age 1s");
    save("paused");
    scene.show_delivery(observed, 31'000);
    rendered("Snapshot is stale");
    require(!visible_label(root, "Paused"), "A stale snapshot claimed a current pause");
    observed.mark_offline();
    scene.show_delivery(observed, 1'000);
    rendered("Connection lost");
    require(!visible_label(root, "Paused"), "An offline snapshot claimed a current pause");

    std::string contradictory;
    std::string missing_incident;
    for (const auto* health : {"disabled", "ok", "warning", "unknown"}) {
        contradictory = incident_json;
        const auto replacement = std::string("\"summary\": {\"health\": \"") + health + '"';
        replace_fixture_text(contradictory, "\"summary\": {\"health\": \"critical\"", replacement);
        require(observed.accept(contradictory, 2'000), "Valid v1 fixture with a confirmed incident was rejected");
        scene.show_delivery(observed, 2'000);
        rendered("Web API timed out");
        rendered("DEMO");
        if (!visible_label(root, "Incident")) {
            missing_incident += std::string(" ") + health;
        }
        save((std::string("incident-summary-") + health).c_str());
    }
    if (!missing_incident.empty()) {
        throw std::runtime_error("Missing Incident Glyph for confirmed critical incident with summary.health:" +
                                 missing_incident);
    }

    observed.mark_offline();
    scene.show_delivery(observed, 2'000);
    rendered("Connection lost");
    rendered("Unknown");
    require(!visible_label(root, "Incident"), "An offline snapshot claimed a current incident");
    require(observed.confirm_not_modified(), "The retained snapshot was lost offline");
    scene.show_delivery(observed, 32'000);
    rendered("Snapshot is stale");
    rendered("Unknown");
    require(!visible_label(root, "Incident"), "An expired snapshot claimed a current incident");

    replace_fixture_text(contradictory, "\"health\": \"critical\", \"freshness\": \"fresh\"",
                         "\"health\": \"critical\", \"freshness\": \"stale\"");
    SnapshotState unconfirmed;
    require(unconfirmed.accept(contradictory, 2'000), "Valid v1 fixture with a stale source was rejected");
    scene.show_delivery(unconfirmed, 2'000);
    rendered("Earlier incident in Events");
    rendered("Unknown");
    require(!visible_label(root, "Incident"), "An earlier incident was presented as current");

    for (std::size_t index = 0; index < names.size(); ++index) {
        scene.select(index);
        scene.select_view(View::overview);
        rendered(index == 1 ? "Incident" : "Healthy");
        rendered(index == 1 ? "Web API timed out" : "No active signals");
        rendered("DEMO");
        rendered("Local replay");
        require(!visible_label(root, "Online  /  Age 0s"), "A fixture replay claimed a network observation");
        save(names[index]);
    }

    click(window, 1);
    require(scene.selected_view() == View::infra, "SDL pointer could not select Infra");
    scene.select(0);
    rendered("Edge node");
    rendered("Source current");
    save("infra");

    constexpr std::string_view probe_only_json = R"({
        "schema_version":1,"generation":"demo-probe-only","sequence":1,"mode":"demo",
        "generated_at":"2026-12-03T12:05:00Z",
        "summary":{"health":"ok","fresh":1,"total":1,"open_incidents":0},
        "targets":[{"id":"demo-http","name":"DEMO Web API","kind":"http","health":"ok",
            "freshness":"fresh","ttl_s":60,"observed_at":"2026-12-03T12:05:00Z",
            "metrics":{"latency_ms":73,"last_success_at":"2026-12-03T12:05:00Z"},"sparkline":[73]}],
        "projects":{"revision":1,"observation":1,"items":[{"id":"demo-project",
            "name":"DEMO Web","glyph":"pulse","health":"ok","required":1,"verified_required":1,
            "total":1,"valid_for_s":60,"coverage_for_s":60,"source":null,"observed_at":null}]},
        "incidents":[],"truncated":false
    })";
    SnapshotState probe_only;
    require(probe_only.accept(probe_only_json, 10'000), "HTTP-only snapshot was rejected");
    scene.show_delivery(probe_only, 10'000);
    rendered("Projects");
    tap_label("System overview");
    scene.select_view(View::infra);
    rendered("DEMO Web API");
    rendered("Responding");
    rendered("73 ms");
    rendered("Last HTTP success 2026-12-03 12:05 UTC");
    require(!visible_label(root, "CPU"), "An HTTP-only project showed host metrics");
    save("infra-http");

    std::string unreadable(probe_only_json);
    replace_fixture_text(unreadable, R"("summary":{"health":"ok")", R"("summary":{"health":"unknown")");
    replace_fixture_text(unreadable, R"("health":"ok","required":1,"verified_required":1)",
                         R"("health":"unknown","required":1,"verified_required":0)");
    replace_fixture_text(unreadable, R"("kind":"http","health":"ok")", R"("kind":"http","health":"unknown")");
    replace_fixture_text(unreadable, R"("latency_ms":73)", R"("latency_ms":null,"reason":"content_unavailable")");
    SnapshotState unreadable_probe;
    require(unreadable_probe.accept(unreadable, 10'000), "Unverified JSON check was rejected");
    scene.show_delivery(unreadable_probe, 10'000);
    const auto check_result_fits = [&](const char* text) {
        auto* result = rendered(text);
        lv_obj_update_layout(root);
        lv_area_t bounds{}, card{};
        lv_obj_get_coords(result, &bounds);
        lv_obj_get_coords(lv_obj_get_parent(result), &card);
        require(bounds.x2 < card.x2, "HTTP reason extends past its card");
    };
    check_result_fits("JSON unavailable");
    save("infra-json-unavailable");
    scene.show_delivery(unreadable_probe, 71'000);
    require(!visible_label(root, "JSON unavailable"), "Expired content failure was still current");

    scene.show_delivery(probe_only, 71'000);
    rendered("Unknown");
    rendered("Last HTTP success 2026-12-03 12:05 UTC");
    require(!visible_label(root, "73 ms"), "Infra treated an expired latency as current");

    scene.select_view(View::events);
    rendered("No incidents in last snapshot");
    rendered("Last HTTP success 2026-12-03 12:05 UTC");
    scene.show_delivery(probe_only, 10'000);
    rendered("No reported incidents");
    rendered("Source: DEMO Web API");
    rendered("Last HTTP success 2026-12-03 12:05 UTC");
    save("events-http-clear");

    scene.select_view(View::overview);
    tap_label("< Projects");
    rendered("Projects");
    tap_label("DEMO Web");
    rendered("Overview");
    rendered("DEMO Web");
    save("pulse-single-project");
    scene.select_view(View::delivery);
    rendered("Details unavailable");
    require(!visible_label(root, "Latest GitHub Actions run"), "An unconfigured Delivery card claimed a run");

    Snapshot delivery;
    delivery.mode = opsglyph::Mode::demo;
    delivery.health = opsglyph::Health::ok;
    delivery.total_targets = delivery.fresh_targets = 1;
    delivery.has_delivery_target = delivery.has_workflow = true;
    delivery.delivery = {opsglyph::Health::ok, opsglyph::Freshness::fresh};
    std::strcpy(delivery.delivery_name.data(), "Build Pipeline");
    std::strcpy(delivery.workflow_status.data(), "completed");
    std::strcpy(delivery.workflow_conclusion.data(), "success");
    std::strcpy(delivery.workflow_branch.data(), "main");
    delivery.workflow_duration_s = 123;
    scene.show_snapshot(delivery);
    click(window, 2);
    require(scene.selected_view() == View::delivery, "SDL pointer could not select Delivery");
    rendered("Build Pipeline");
    rendered("Run passed");
    save("delivery");

    scene.select(1);
    click(window, 3);
    require(scene.selected_view() == View::events, "SDL pointer could not select Events");
    rendered("Web API timed out");
    rendered("Source: Web API");
    rendered("Current critical incident");
    rendered("Opened 2026-12-03 12:00 UTC");
    save("events");

    const auto verify_before = [](lv_obj_t* first, lv_obj_t* second, const char* message) {
        lv_obj_update_layout(first);
        lv_area_t a{}, b{};
        lv_obj_get_coords(first, &a);
        lv_obj_get_coords(second, &b);
        require(a.y1 < b.y1 || (a.y1 == b.y1 && a.x1 < b.x1), message);
    };
    delivery.home.blocks[0] = opsglyph::HomeBlock::delivery;
    delivery.home.blocks[1] = opsglyph::HomeBlock::health;
    delivery.home.count = 2;
    scene.select_view(View::overview);
    scene.show_snapshot(delivery);
    save("configured");
    verify_before(rendered("GitHub Actions"), rendered("System health"), "The selected layout order was lost");
    require(!visible_label(root, "Fresh sources") && !visible_label(root, "HTTP latency") &&
                !visible_label(root, "Reported incidents"), "Excluded blocks must stay hidden");

    scene.show_delivery(SnapshotState{}, 0);
    rendered("Unknown");
    rendered("Offline  /  No snapshot");
    rendered("Waiting for first snapshot");
    tap_label(LV_SYMBOL_SETTINGS);
    rendered("Device");
    rendered("Offline  /  No snapshot");
    rendered("Uptime");
    rendered("LVGL pool free");
    rendered("Version");
    rendered("Unknown");
    require(!visible_label(root, "DEMO") && !visible_label(root, "LIVE"),
            "The device screen invented a mode before receiving a snapshot");
    tap_label("< Back");
    rendered("Waiting for first snapshot");
    scene.update_device({3'723, 52'224, opsglyph::LinkIssue::clock});
    tap_label(LV_SYMBOL_SETTINGS);
    rendered("Internal heap free");
    rendered("51 KiB");
    rendered("1h 02m 03s");
    rendered("Clock not synchronized. Check time service.");
    scene.update_device({3'724, 0, opsglyph::LinkIssue::wifi, true});
    rendered("Wi-Fi unavailable. Check network settings.");
    rendered("0 KiB");
    rendered("Could not save. Settings apply until restart.");
    scene.update_device({259'200, 61'440, opsglyph::LinkIssue::transport});
    rendered("3d 00h 00m");
    rendered("Request failed. Check service, pairing and TLS.");
    tap_label("< Back");
    scene.update_device({});
    require(!visible_label(root, "Healthy") && !visible_label(root, "LIVE"), "Startup claimed live health");
    save("offline-empty");

    auto combined = delivery;
    combined.delivery.health = opsglyph::Health::unknown; // the current Rust v1 mapping for in_progress
    combined.has_host = true;
    combined.host = {opsglyph::Health::ok, opsglyph::Freshness::fresh};
    combined.host_cpu_pct = 21.0F;
    combined.health = opsglyph::Health::critical;
    combined.total_targets = combined.fresh_targets = 3;
    combined.open_incidents = 1;
    combined.incident_current = true;
    combined.incident_severity = opsglyph::Health::critical;
    constexpr char long_title[] = "The public API health check exceeded its timeout from two configured locations";
    std::strcpy(combined.incident_title.data(), long_title);
    std::strcpy(combined.incident_source.data(), "DEMO Regional health check");
    std::strcpy(combined.workflow_status.data(), "in_progress");
    combined.workflow_conclusion.fill('\0');
    combined.home.count = combined.home.blocks.size();
    combined.home.blocks = {opsglyph::HomeBlock::delivery, opsglyph::HomeBlock::health,
                           opsglyph::HomeBlock::latency, opsglyph::HomeBlock::sources, opsglyph::HomeBlock::incidents};
    scene.show_snapshot(combined);
    rendered("Incident");
    rendered("Seen in progress");
    save("configured-five");
    // A verified run is current activity even if it cannot establish healthy delivery.
    combined.github_collection = opsglyph::CollectionStatus::current;
    scene.show_snapshot(combined);
    rendered("Working");
    rendered("Incident");
    combined.github_collection = opsglyph::CollectionStatus::rate_limited;
    scene.show_snapshot(combined);
    rendered("Rate limited");
    require(!visible_label(root, "Working"), "Rate limiting left verified activity on Pulse");
    scene.select_view(View::delivery);
    rendered("Rate limited");
    combined.github_collection = opsglyph::CollectionStatus::legacy;
    scene.select_view(View::overview);
    scene.show_snapshot(combined);
    verify_before(rendered("GitHub Actions"), rendered("System health"), "Five-block layout lost first row order");
    verify_before(rendered("System health"), rendered("Fresh sources"), "Five-block layout lost second row");
    verify_before(rendered("Fresh sources"), rendered("Reported incidents"), "Five-block layout lost final row");
    scene.select_view(View::events);
    save("events-long");
    auto* title = rendered(long_title);
    lv_area_t title_area{}, source_area{};
    lv_obj_get_coords(title, &title_area);
    lv_obj_get_coords(rendered("Source: DEMO Regional health check"), &source_area);
    require(lv_obj_get_height(title) > 25 && title_area.y2 < source_area.y1,
            "Long incident title should wrap without obscuring its source");
    const auto widest_title = std::string(opsglyph::max_incident_title_bytes, 'W');
    auto widest = combined;
    std::strcpy(widest.incident_title.data(), widest_title.c_str());
    scene.show_snapshot(widest);
    lv_refr_now(display);
    lv_obj_get_coords(rendered(widest_title.c_str()), &title_area);
    lv_obj_get_coords(rendered("Source: DEMO Regional health check"), &source_area);
    require(title_area.y2 < source_area.y1, "Maximum-width incident title obscured its source");

    scene.select_view(View::overview);
    scene.show_snapshot(combined, {false, false, 14});
    rendered("Offline  /  Cache 14s");
    rendered("Unknown");
    rendered("Last run in Delivery");
    require(!visible_label(root, long_title) && !visible_label(root, "Seen in progress"), "Cache claimed a current signal or run");
    save("offline-cache");
    scene.select_view(View::infra);
    rendered("Cached observation");
    rendered("21.0%");
    scene.select_view(View::events);
    rendered("Earlier critical report");
    rendered(long_title);

    auto offline_incident = incident_json;
    replace_fixture_text(offline_incident, "Web API timed out", long_title);
    require(observed.accept(offline_incident, 2'000), "Incident fixture was rejected");
    observed.mark_offline();
    scene.show_delivery(observed, 16'000);
    if (visible_label(root, "Projects")) {
        tap_label("System overview");
    }
    scene.select_view(View::events);
    rendered("Offline  /  Cache 14s");
    auto* severity = visible_label(root, "Earlier critical report");
    require(severity, "Offline incident lost the aggregate Events view after a generation boundary");
    auto* opened = rendered("Opened 2026-12-03 12:00 UTC");
    title = rendered(long_title);
    auto* source = rendered("Source: Web API");
    save("events-offline");
    lv_area_t severity_area{}, opened_area{};
    lv_obj_get_coords(severity, &severity_area);
    lv_obj_get_coords(opened, &opened_area);
    require(severity_area.x2 < opened_area.x1 && opened_area.x2 < 468,
            "The historical timestamp overlaps incident severity or overflows its card");
    lv_obj_get_coords(title, &title_area);
    lv_obj_get_coords(source, &source_area);
    require(title_area.y1 > opened_area.y2 && title_area.y2 < source_area.y1,
            "The historical title overlaps its timestamp or source");
    auto* detail = lv_obj_get_parent(title);
    lv_area_t detail_area{};
    lv_obj_get_coords(detail, &detail_area);
    require(source_area.y2 <= detail_area.y2, "Regular Events detail should fit without scrolling");
    drag_up(window, detail_area);
    lv_refr_now(display);
    require(lv_obj_get_scroll_y(detail) == 0, "A pointer drag moved Events content that already fits");

    constexpr char hard_break_title[] = "HTTP timed out\nafter two retries\nfrom Paris\nand London\nat opening\nlast night.";
    constexpr char hard_break_json[] = R"(HTTP timed out\nafter two retries\nfrom Paris\nand London\nat opening\nlast night.)";
    const std::string wide_word(15, 'W');
    const auto wide_words = wide_word + ' ' + wide_word + ' ' + wide_word + ' ' + wide_word + ' ' + wide_word;
    const std::string fallback_target(64, 'W');
    struct OverflowCase {
        std::string title;
        std::string json_title;
        const char* capture_name;
        bool fallback;
    };
    for (const auto& test : {OverflowCase{wide_words, wide_words, "events-wide-words", true},
                             OverflowCase{hard_break_title, hard_break_json, "events-multiline", false}}) {
        auto json = incident_json;
        replace_fixture_text(json, "Web API timed out", test.json_title);
        if (test.fallback) {
            replace_fixture_text(json, R"("target_id": "web-1")", R"("target_id": ")" + fallback_target + '"');
        }
        require(observed.accept(json, 2'000), "Valid v1 Events overflow fixture was rejected");
        observed.mark_offline();
        scene.show_delivery(observed, 16'000);
        lv_refr_now(display);
        title = rendered(test.title.c_str());
        const auto source_text = "Source: " + (test.fallback ? fallback_target : "Web API");
        source = rendered(source_text.c_str());
        lv_obj_get_coords(title, &title_area);
        lv_obj_get_coords(source, &source_area);
        if (title_area.y2 >= source_area.y1) {
            throw std::runtime_error(std::string(test.capture_name) + ": Events title overlaps its source");
        }
        rendered("Offline  /  Cache 14s");
        lv_obj_get_coords(rendered("Opened 2026-12-03 12:00 UTC"), &opened_area);
        rendered("Earlier critical report");
        require(opened_area.y2 < detail_area.y1, "Events timestamp must stay visible above the scrolling detail");
        require(title_area.y1 >= detail_area.y1 && source_area.y2 > detail_area.y2,
                "Overflow reproduction must start at the title with some provenance below the viewport");
        save(test.capture_name);

        drag_up(window, detail_area);
        // Let LVGL settle a swipe that overshoots the end of the content.
        tick_for(std::chrono::milliseconds(450));
        lv_refr_now(display);
        const auto offset = lv_obj_get_scroll_y(detail);
        lv_obj_get_coords(source, &source_area);
        require(offset > 0 && lv_obj_get_scroll_bottom(detail) == 0 &&
                    source_area.y1 >= detail_area.y1 && source_area.y2 <= detail_area.y2,
                "An SDL pointer drag did not expose the end of the incident provenance");
        scene.show_delivery(observed, 17'000);
        lv_refr_now(display);
        rendered("Offline  /  Cache 15s");
        lv_area_t refreshed_opened{};
        lv_obj_get_coords(rendered("Opened 2026-12-03 12:00 UTC"), &refreshed_opened);
        require(lv_obj_get_scroll_y(detail) == offset && refreshed_opened.y1 == opened_area.y1,
                "An age update moved the consulted Events detail or its timestamp");
        const auto scrolled_capture = std::string(test.capture_name) + "-scrolled";
        save(scrolled_capture.c_str());

        if (test.fallback) {
            auto* group = lv_obj_get_group(detail);
            require(group, "Events detail is absent from keyboard navigation");
            lv_group_focus_obj(lv_group_get_obj_by_index(group, 3));
            press(window, SDLK_TAB);
            require(lv_group_get_focused(group) == lv_obj_get_parent(rendered(LV_SYMBOL_SETTINGS)),
                    "Tab could not reach Device settings");
            press(window, SDLK_TAB);
            require(lv_group_get_focused(group) == detail, "Tab could not focus Events detail");
            for (int step = 0; step < 2; ++step) press(window, SDLK_UP);
            require(lv_obj_get_scroll_y(detail) == 0, "Up could not restore the top of Events detail");
            for (int step = 0; step < 2; ++step) press(window, SDLK_DOWN);
            lv_refr_now(display);
            lv_obj_get_coords(source, &source_area);
            require(lv_obj_get_scroll_bottom(detail) == 0 && source_area.y2 <= detail_area.y2,
                    "Down could not expose the end of the source");
            press(window, SDLK_TAB);
            require(lv_group_get_focused(group) != detail, "Tab could not leave Events detail");
        }
    }
    click(window, 0);
    require(scene.selected_view() == View::overview, "SDL pointer could not leave scrolled Events");
    scene.select_view(View::events);

    for (const auto* opened_at : {"", ", \"opened_at\": \"2026-02-31T12:00:42Z\""}) {
        auto no_date = incident_json;
        replace_fixture_text(no_date, ", \"opened_at\": \"2026-12-03T12:00:42Z\"", opened_at);
        require(observed.accept(no_date, 2'000), "Incident without a usable opening date was rejected");
        observed.mark_offline();
        scene.show_delivery(observed, 16'000);
        rendered("Earlier critical report");
        require(!visible_label(root, "Opened 2026-12-03 12:00 UTC") &&
                    !visible_label(root, "Opened 2026-02-31 12:00 UTC"), "An unavailable opening date was displayed");
    }

    auto earlier_warning = incident_json;
    replace_fixture_text(earlier_warning, "\"severity\": \"critical\"", "\"severity\": \"warning\"");
    replace_fixture_text(earlier_warning, "2026-12-03T12:00:42Z\"}", "2026-12-03T12:00:42.123Z\"}");
    require(observed.accept(earlier_warning, 2'000), "Incident warning fixture was rejected");
    scene.show_delivery(observed, 2'000);
    rendered("Current warning");
    scene.select_view(View::overview);
    rendered("Incident");
    rendered("Web API timed out");
    replace_fixture_text(earlier_warning, "\"summary\": {\"health\": \"critical\"",
                         "\"summary\": {\"health\": \"unknown\"");
    require(observed.accept(earlier_warning, 2'000), "Valid v1 fixture with a confirmed warning was rejected");
    scene.show_delivery(observed, 2'000);
    rendered("Attention");
    rendered("Web API timed out");
    scene.select_view(View::events);
    observed.mark_offline();
    scene.show_delivery(observed, 16'000);
    rendered("Earlier warning");
    rendered("Opened 2026-12-03 12:00 UTC");

    scene.select_view(View::overview);
    scene.show_snapshot(combined, {true, true, 30});
    rendered("Online  /  Stale 30s");
    rendered("Unknown");
    rendered("Snapshot is stale");
    save("online-stale");

    combined.delivery = {opsglyph::Health::unknown, opsglyph::Freshness::stale};
    scene.show_snapshot(combined);
    rendered("Incident");
    require(!visible_label(root, "Seen in progress") && !visible_label(root, "Working"),
            "A stale individual source appeared to be active");
    scene.select_view(View::delivery);
    rendered("Source stale");
    rendered("Last seen: in progress");
    combined.delivery = {opsglyph::Health::unknown, opsglyph::Freshness::fresh};
    scene.show_snapshot(combined);
    rendered("Health unverified");
    rendered("Last seen: in progress");
    combined.delivery.freshness = opsglyph::Freshness::unavailable;
    scene.show_snapshot(combined);
    rendered("Source unavailable");
    rendered("Last seen: in progress");
    save("source-unavailable");

    delivery.health = opsglyph::Health::warning;
    delivery.delivery.health = opsglyph::Health::warning;
    std::strcpy(delivery.workflow_conclusion.data(), "failure");
    scene.show_snapshot(delivery);
    rendered("Run failed");
    scene.select_view(View::overview);
    rendered("Attention");
    rendered("Source needs attention");
    require(!visible_label(root, "Incident"), "A failed run was presented as an outage");

    Snapshot grouped;
    require(opsglyph::parse_snapshot(healthy_json, grouped), "Project view base fixture was rejected");
    grouped.projects_available = true;
    grouped.projects_revision = 1;
    grouped.project_count = 3;
    auto& service = grouped.projects[0];
    std::strcpy(service.name.data(), "DEMO Storefront");
    service.health = opsglyph::Health::ok;
    service.total = service.required = service.verified_required = 1;
    service.valid_for_s = service.coverage_for_s = 30;
    auto& infrastructure = grouped.projects[1];
    std::strcpy(infrastructure.name.data(), "DEMO Infrastructure");
    infrastructure.glyph = opsglyph::ProjectGlyph::grid;
    infrastructure.health = opsglyph::Health::critical;
    infrastructure.total = infrastructure.required = infrastructure.verified_required = 2;
    infrastructure.valid_for_s = 90;
    infrastructure.coverage_for_s = 30;
    std::strcpy(infrastructure.source.data(), "Edge node");
    std::strcpy(infrastructure.observed_utc.data(), "2026-12-03 12:00");
    auto& pipeline = grouped.projects[2];
    std::strcpy(pipeline.name.data(), "DEMO Deployment");
    pipeline.glyph = opsglyph::ProjectGlyph::focus;
    scene.show_snapshot(grouped, {false, false, 0, true, true});
    rendered("DEMO");
    rendered("Projects");
    rendered("Healthy");
    rendered("Incident");
    rendered("Unknown");
    save("projects");
    lv_area_t system_entry{}, last_project{}, list_area{};
    lv_obj_get_coords(lv_obj_get_parent(rendered("System overview")), &system_entry);
    lv_obj_get_coords(lv_obj_get_parent(rendered("Projects")), &list_area);
    lv_obj_get_coords(lv_obj_get_parent(rendered("DEMO Storefront")), &last_project);
    require(system_entry.y2 - system_entry.y1 + 1 >= 40 && system_entry.y2 <= list_area.y2 &&
                system_entry.y1 > last_project.y2,
            "System overview needs a separate, fully visible 40 px touch target");
    tap_label("DEMO Infrastructure");
    rendered("DEMO Infrastructure");
    rendered("Overview");
    rendered("Incident");
    rendered("Verified 2/2 / Assigned 2");
    rendered("Observed 2026-12-03 12:00 UTC");
    save("project-focus");
    scene.select_view(View::infra);
    rendered("Details unavailable");
    scene.select_view(View::delivery);
    rendered("Details unavailable");
    scene.select_view(View::overview);
    scene.show_snapshot(grouped, {true, true, 180, true, false, 31});
    rendered("Incident");
    scene.show_snapshot(grouped, {true, true, 240, true, false, 90});
    rendered("Unknown");
    require(!visible_label(root, "Incident"), "An expired project signalled a current incident");
    save("project-stale");
    tap_label("< Projects");
    rendered("DEMO Storefront");
    tap_label("System overview");
    rendered("System health");
    tap_label("< Projects");
    tap_label("DEMO Deployment");
    rendered("DEMO Deployment");

    scene.select(2);
    rendered("Healthy");
    rendered("No active signals");

    Snapshot portfolio;
    require(opsglyph::parse_snapshot(read_fixture(fixtures / "project-views.json"), portfolio),
            "The grouped screen fixture was rejected");
    const opsglyph::DeliveryStatus project_replay{false, false, 0, true, true};
    scene.select_view(View::overview);
    scene.show_snapshot(portfolio, project_replay);
    rendered("Projects");
    rendered("Local replay");
    rendered("2 projects");
    lv_obj_update_layout(root);
    lv_area_t incident_project{}, healthy_project{};
    lv_obj_get_coords(rendered("Harbor Web"), &incident_project);
    lv_obj_get_coords(rendered("Sky API"), &healthy_project);
    require(incident_project.y1 < healthy_project.y1,
            "Projects home did not prioritize the incident over the healthy project");
    scene.show_snapshot(portfolio, {true, false, 0, true, false, opsglyph::unknown_project_age_s});
    rendered("Online  /  Unknown age");
    rendered("Status unverified");
    require(!visible_label(root, "No active signals"), "Unknown project data claimed no active signals");
    scene.show_snapshot(portfolio, project_replay);
    lv_mem_monitor_t before_home_polls{};
    lv_mem_monitor(&before_home_polls);
    for (std::size_t index = 0; index < 32; ++index) scene.show_snapshot(portfolio, project_replay);
    lv_mem_monitor_t after_home_polls{};
    lv_mem_monitor(&after_home_polls);
    require(after_home_polls.free_size == before_home_polls.free_size &&
                after_home_polls.free_biggest_size == before_home_polls.free_biggest_size,
            "Projects home polling reallocated or fragmented the LVGL pool");
    save("multi-pulse");

    auto* sky_row = lv_obj_get_parent(rendered("Sky API"));
    auto* project_group = lv_obj_get_group(sky_row);
    require(project_group, "Project rows are absent from keyboard navigation");
    lv_group_focus_obj(sky_row);
    press(window, SDLK_RETURN);
    rendered("Overview");
    require(!visible_label(root, "Harbor Web"), "Keyboard project activation did not enter project scope");
    tap_label("< Projects");
    rendered("2 projects");

    // Regression: activating Infra after opening a project must keep that project selected.
    tap_label("Sky API");
    click(window, 1);
    rendered("200 / 73 ms");
    rendered("Healthy");
    rendered(LV_SYMBOL_DOWN);
    require(!visible_label(root, "Harbor Web"),
            "Opening Sky API then Infra returned to the all-projects screen");

    auto reordered_portfolio = portfolio;
    std::swap(reordered_portfolio.projects[0], reordered_portfolio.projects[1]);
    scene.show_snapshot(reordered_portfolio, project_replay);
    require(visible_label(root, "Sky API") && visible_label(root, "200 / 73 ms"),
            "Reordering projects without a revision change switched the active project");
    scene.show_snapshot(portfolio, project_replay);
    std::strcpy(reordered_portfolio.generation.data(), "demo-projects-reordered");
    scene.show_snapshot(reordered_portfolio, project_replay);
    rendered("Sky API");
    rendered("200 / 73 ms");
    require(!visible_label(root, "Harbor Web"),
            "A generation boundary rebound project focus to the same array index");

    tap_label("Sky API");
    rendered("Switch project");
    save("project-switcher");
    tap_label("Harbor Web");
    rendered("Infrastructure");
    rendered("Harbor Web check");
    rendered("HTTP 503");
    require(!visible_label(root, "release-demo.yml"), "Focus mixed projects' sources");
    save("multi-focus");
    require(!visible_label(root, "200 / 73 ms"), "Infra mixed two projects");
    save("multi-infra");
    auto recovery = read_fixture(fixtures / "project-views.json");
    replace_fixture_text(recovery, "09:03:00Z", "09:05:00Z");
    replace_fixture_text(recovery, R"("status": 503)",
                         R"("status": 200, "attempts": {"outcomes": "SSFUFFS", "age_s": 4})");
    Snapshot recovering;
    require(opsglyph::parse_snapshot(recovery, recovering), "Recovery attempts were rejected");
    scene.show_snapshot(recovering, project_replay);
    rendered("Incident");
    rendered("HTTP 200");
    const auto* history = "7 checks   3 OK   3 failed   1 unknown   /   Last 4s ago";
    rendered(history);
    save("infra-attempts");
    SnapshotState attempts_clock;
    attempts_clock.accept_snapshot(recovering, 1'000, 2);
    require(attempts_clock.confirm_not_modified(), "Revalidation lost the HTTP snapshot");
    scene.show_delivery(attempts_clock, 44'000);
    rendered("Unknown");
    rendered("7 checks   3 OK   3 failed   1 unknown   /   Last 49s ago");
    require(!visible_label(root, "HTTP 200"), "Expired history restored current health");
    save("infra-attempts-expired");
    attempts_clock.mark_offline();
    scene.show_delivery(attempts_clock, 66'000);
    rendered("7 checks   3 OK   3 failed   1 unknown   /   Last 1m ago");
    require(!visible_label(root, "Incident"), "Offline history restored a cached incident");
    save("infra-attempts-offline");
    scene.show_snapshot(recovering, {true, false, 0, true, false, opsglyph::unknown_project_age_s});
    rendered("7 checks   3 OK   3 failed   1 unknown   /   Age unknown");
    scene.show_snapshot(recovering, {false, false, 86'396, true, false, 86'396});
    rendered("7 checks   3 OK   3 failed   1 unknown   /   Last 1d+ ago");
    scene.show_snapshot(recovering, project_replay);
    tap_label("Harbor Web");
    tap_label("Sky API");
    rendered("Sky API check");
    require(!visible_label(root, history), "HTTP history crossed projects");
    tap_label("Sky API");
    tap_label("Harbor Web");
    rendered(history);
    scene.show_snapshot(portfolio, project_replay);
    require(!visible_label(root, history), "Legacy project retained another snapshot's attempts");
    auto full_history = read_fixture(fixtures / "project-views.json");
    replace_fixture_text(full_history, R"("status": 503)",
                         R"("status": 503, "attempts": {"outcomes": "SSFUFFSSUSSSSSFSSUFSFFFF", "age_s": 6})");
    replace_fixture_text(full_history, R"("total": 1)", R"("total": 2)");
    replace_fixture_text(full_history, R"("fresh": 1)", R"("fresh": 2)");
    replace_fixture_text(full_history, R"("host": null, "delivery": null)",
                         R"("host": {"id":"demo-host","name":"Harbor host","health":"ok","valid_for_s":45,
                            "cpu_pct":17,"ram_pct":42,"disk_pct":35}, "delivery": null)");
    Snapshot full_infra;
    require(opsglyph::parse_snapshot(full_history, full_infra), "Full HTTP and host details were rejected");
    scene.show_snapshot(full_infra, project_replay);
    rendered("24 checks   12 OK   9 failed   3 unknown   /   Last 6s ago");
    rendered("CPU 17% / RAM 42% / Disk 35%");
    rendered("Host online");
    save("infra-attempts-host");
    lv_mem_monitor_t initial_history_pool{};
    lv_mem_monitor(&initial_history_pool);
    std::array<double, 90> history_samples{};
    std::size_t history_floor = initial_history_pool.free_biggest_size;
    for (auto& sample : history_samples) {
        const auto before = Clock::now();
        scene.show_snapshot(full_infra, project_replay);
        lv_refr_now(display);
        sample = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
        lv_mem_monitor_t pool{};
        lv_mem_monitor(&pool);
        history_floor = std::min(history_floor, pool.free_biggest_size);
        require(pool.free_size == initial_history_pool.free_size, "HTTP history leaked LVGL memory");
    }
    std::sort(history_samples.begin(), history_samples.end());
    std::cout << "SDL HTTP: " << history_samples.size() << " Infra redraws with host, p95 " << history_samples[85]
              << " ms, smallest largest LVGL block " << history_floor << " B\n";
    require(history_samples[85] <= 100 && history_floor >= 12'096, "Infra exceeded its redraw or memory budget");
    auto mismatch = read_fixture(fixtures / "project-views.json");
    replace_fixture_text(mismatch, R"("status": 503)", R"("status": 200, "reason": "content_mismatch")");
    Snapshot mismatched;
    require(opsglyph::parse_snapshot(mismatch, mismatched), "Content mismatch was rejected");
    scene.show_snapshot(mismatched, project_replay);
    rendered("Content mismatch");
    require(!visible_label(root, "HTTP 200"), "Infra hid the content failure behind a matching status");
    save("multi-infra-json");
    scene.show_snapshot(mismatched, {true, false, 46, true, false, 46});
    require(!visible_label(root, "Content mismatch"), "An expired mismatch was shown as current");
    scene.show_snapshot(portfolio, project_replay);
    auto* settings = lv_obj_get_parent(rendered(LV_SYMBOL_SETTINGS));
    scene.update_device({65, std::nullopt});
    lv_group_focus_obj(settings);
    press(window, SDLK_RETURN);
    rendered("Device");
    rendered("Local replay");
    rendered("DEMO");
    rendered("Incident");
    tap_label("Quiet off");
    rendered("Quiet on");
    tap_label("Brightness: High");
    rendered("Brightness: Low");
    rendered("Incident");
    save("device-quiet");
    scene.show_snapshot(reordered_portfolio, {false, false, 25, true, false, 26});
    scene.update_device({91, std::nullopt});
    rendered("Offline  /  Cache 26s");
    rendered("Unknown");
    rendered("Quiet on");
    require(!visible_label(root, "Incident"), "Offline diagnostics confirmed a cached incident");
    save("device-offline");
    scene.show_snapshot(reordered_portfolio, project_replay);
    rendered("Incident");
    tap_label("< Back");
    rendered("Harbor Web");
    rendered("Infrastructure");
    rendered("HTTP 503");
    rendered("Quiet");
    tap_label(LV_SYMBOL_SETTINGS);
    tap_label("Quiet on");
    tap_label("Brightness: Low");
    tap_label("Brightness: Medium");
    rendered("Brightness: High");
    tap_label("< Back");
    require(!visible_label(root, "Quiet"), "Disabling Quiet left its indicator active");
    rendered("Harbor Web");
    rendered("Infrastructure");
    scene.select_view(View::delivery);
    rendered("Delivery");
    rendered("No GitHub source");
    require(!visible_label(root, "Run passed"), "Delivery mixed two projects");
    tap_label("Harbor Web");
    rendered("Switch project");
    tap_label("Sky API");
    rendered("Delivery");
    rendered("Run passed");
    rendered("Healthy");
    require(!visible_label(root, "Harbor Web"), "Project switch did not preserve Delivery scope");
    save("multi-delivery");
    scene.select_view(View::events);
    tap_label("Sky API");
    tap_label("Harbor Web");
    rendered("Events");
    rendered("Harbor Web");
    rendered("Incident");
    rendered("Opened 2026-12-11 09:04 UTC");
    require(!visible_label(root, "Sky API check"), "Events attributed Harbor Web's incident to Sky API");
    save("multi-events");
    tap_label("< Projects");
    rendered("Sky API");
    rendered("Harbor Web");
    require(!visible_label(root, "Infra"), "Project section tabs remained on the Projects home");
    tap_label("Harbor Web");
    scene.select_view(View::events);

    scene.show_snapshot(portfolio, {true, false, 46, true, false, 46});
    rendered("Earlier report");
    scene.select_view(View::infra);
    require(!visible_label(root, "HTTP 503"), "An expired HTTP result was shown as current");
    scene.select_view(View::delivery);
    scene.show_snapshot(portfolio, {false, false, 1, true, false, 1});
    require(!visible_label(root, "Run passed"), "An offline run was shown as current");
    rendered("Unknown");

    auto replaced = portfolio;
    std::strcpy(replaced.projects[1].id.data(), "demo-replacement");
    scene.show_snapshot(replaced, project_replay);
    rendered("Projects");
    require(!visible_label(root, "Infra"), "A replacement project inherited the removed project's focus");

    auto no_projects = portfolio;
    no_projects.project_count = 0;
    ++no_projects.projects_revision;
    scene.show_snapshot(no_projects, project_replay);
    rendered("Projects");
    rendered("No projects yet");
    rendered("System overview");
    require(!visible_label(root, "Infra"), "An empty Projects home exposed project section tabs");
    auto legacy = no_projects;
    legacy.projects_available = false;
    scene.show_snapshot(legacy, project_replay);
    rendered("System health");
    require(!visible_label(root, "No projects yet"), "A legacy snapshot was presented as an empty grouped view");

    auto single_project = portfolio;
    single_project.project_count = 1;
    ++single_project.projects_revision;
    scene.select_view(View::overview);
    scene.show_snapshot(single_project, project_replay);
    rendered("Projects");
    rendered("1 project");
    tap_label("Sky API");
    rendered("Overview");
    rendered("2 / 2 sources fresh");
    save("single-pulse");
    scene.select_view(View::infra);
    rendered("Infrastructure");
    rendered("200 / 73 ms");
    save("single-infra");
    scene.select_view(View::delivery);
    rendered("Delivery");
    rendered("Updated 2026-12-11 09:00 UTC");
    save("single-delivery");
    scene.select_view(View::events);
    rendered("No open incidents");
    require(!visible_label(root, "Harbor Web check"), "Single Events used aggregate incidents");
    save("single-events");

    auto long_name = single_project;
    ++long_name.projects_revision;
    constexpr char long_project_name[] = "DEMO Observatory API with long project name";
    std::strcpy(long_name.projects[0].name.data(), long_project_name);
    scene.show_snapshot(long_name, project_replay);
    tap_label("< Projects");
    click_at(window, 250, 83);
    rendered("Overview");
    auto* selector_chevron = rendered(LV_SYMBOL_DOWN);
    auto* selector_button = lv_obj_get_parent(selector_chevron);
    lv_obj_t* selector_name = nullptr;
    for (std::uint32_t index = 0; index < lv_obj_get_child_count(selector_button); ++index) {
        auto* child = lv_obj_get_child(selector_button, index);
        if (lv_obj_check_type(child, &lv_label_class) && child != selector_chevron) {
            selector_name = child;
            break;
        }
    }
    require(selector_name, "Long project name is absent from the selector");
    lv_obj_t* selector_status = nullptr;
    for (std::uint32_t index = 0; index < lv_obj_get_child_count(root); ++index) {
        auto* child = lv_obj_get_child(root, index);
        if (lv_obj_check_type(child, &lv_label_class) && std::string_view(lv_label_get_text(child)) == "Healthy") {
            selector_status = child;
            break;
        }
    }
    require(selector_status, "Project active status is not visible beside the selector");
    lv_area_t name_area{}, chevron_area{}, status_area{};
    lv_obj_get_coords(selector_name, &name_area);
    lv_obj_get_coords(selector_chevron, &chevron_area);
    lv_obj_get_coords(selector_status, &status_area);
    require(name_area.x2 < chevron_area.x1 && chevron_area.x2 < status_area.x1,
            "A long project name obscured the selector chevron or active status");

    auto host_only = single_project;
    auto& owner = host_only.projects[0];
    owner.total = 1;
    owner.health = opsglyph::Health::critical;
    auto& details = owner.details;
    details.http = {};
    details.delivery = {};
    details.fresh = 1;
    details.host.health = opsglyph::Health::critical;
    details.host.source.valid_for_s = 60;
    std::strcpy(details.host.source.name.data(), "DEMO host");
    scene.select_view(View::infra);
    scene.show_snapshot(host_only, project_replay);
    auto* disk_incident = rendered("High disk usage");
    require(lv_color_eq(lv_obj_get_style_text_color(disk_incident, LV_PART_MAIN), lv_color_hex(0xEB767B)),
            "A critical disk must use the incident color");
    save("critical-host");

    scene.select_view(View::events);
    scene.show_snapshot(single_project, project_replay);
    auto partial = single_project;
    --partial.projects[0].details.fresh;
    scene.show_snapshot(partial, project_replay);
    rendered("No incidents in last snapshot");
    auto empty = single_project;
    empty.projects[0] = {};
    empty.projects[0].id = single_project.projects[0].id;
    empty.projects[0].details.available = true;
    std::strcpy(empty.projects[0].name.data(), "DEMO unconfigured");
    scene.show_snapshot(empty, project_replay);
    rendered("No sources assigned");
    save("unconfigured-events");

    tap_label("< Projects");
    scene.show_snapshot(portfolio, project_replay);
    tap_label("Sky API");
    scene.select_view(View::infra);
    lv_refr_now(display);
    lv_mem_monitor_t before_project_polls{};
    lv_mem_monitor(&before_project_polls);
    for (std::size_t index = 0; index < 32; ++index) {
        scene.show_snapshot(portfolio, project_replay);
        lv_refr_now(display);
    }
    lv_mem_monitor_t after_project_polls{};
    lv_mem_monitor(&after_project_polls);
    require(after_project_polls.free_size == before_project_polls.free_size &&
                after_project_polls.free_biggest_size == before_project_polls.free_biggest_size,
            "Project polling reallocated or fragmented the LVGL pool");

    std::array<double, 90> samples{};
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const auto before = Clock::now();
        if (index % 5 == 4) {
            scene.show_snapshot(grouped, {false, false, 0, true, true});
            scene.select_view(View::overview);
        } else {
            scene.select(index % names.size());
            scene.select_view(static_cast<View>(index % 4));
        }
        lv_refr_now(display);
        samples[index] = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
    }
    std::sort(samples.begin(), samples.end());
    const auto p95 = samples[85];
    std::cout << "SDL: keyboard/pointer navigation, " << frames << " authentic 480x320 frames, " << samples.size()
              << " shared view updates, p95 " << p95 << " ms\n";
    require(p95 <= 100, "Desktop redraw exceeded its p95 budget of 100 ms");

    scene.show_snapshot(portfolio, project_replay);
    tap_label("Sky API");
    rendered("Overview");
    rendered("Sky API");
    std::size_t largest_floor = startup_heap.free_biggest_size;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const auto before = Clock::now();
        scene.show_snapshot(index % 2 == 0 ? portfolio : single_project, project_replay);
        scene.select_view(static_cast<View>((index / 2) % 4));
        lv_refr_now(display);
        samples[index] = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
        lv_mem_monitor_t pool{};
        lv_mem_monitor(&pool);
        largest_floor = std::min(largest_floor, pool.free_biggest_size);
    }
    std::sort(samples.begin(), samples.end());
    std::cout << "SDL projects: " << samples.size() << " single and multi-project redraws, p95 "
              << samples[85] << " ms, smallest largest LVGL block " << largest_floor << " B\n";
    require(samples[85] <= 100, "Project redraw exceeded its p95 budget of 100 ms");
    require(largest_floor >= 12'096, "Project navigation reduced the largest LVGL block below baseline");

    // Include allocation, actual draw and teardown, without SDL's deliberate input delays.
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const auto before = Clock::now();
        lv_obj_send_event(settings, LV_EVENT_CLICKED, nullptr);
        lv_refr_now(display);
        samples[index] = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
        require((visible_label(root, "Device") != nullptr) == (index % 2 == 0),
                "Device settings failed to open or close");
        lv_mem_monitor_t pool{};
        lv_mem_monitor(&pool);
        largest_floor = std::min(largest_floor, pool.free_biggest_size);
    }
    std::sort(samples.begin(), samples.end());
    std::cout << "SDL device: " << samples.size() << " open/close redraws, p95 " << samples[85]
              << " ms, smallest largest LVGL block " << largest_floor << " B\n";
    require(samples[85] <= 100, "Device redraw exceeded its p95 budget of 100 ms");
    require(largest_floor >= 12'096, "Device navigation reduced the largest LVGL block below baseline");
}

struct Options {
    fs::path fixtures;
    std::optional<fs::path> capture;
    std::string endpoint;
    fs::path ca;
    std::uint64_t poll_ms = 5'000;
    std::uint64_t run_for_ms = 0;
};

std::uint64_t number(const char* value, const char* name) {
    const std::string_view text(value);
    if (text.empty() || text.find_first_not_of("0123456789") != text.npos) {
        throw std::invalid_argument(std::string(name) + " must be a positive integer");
    }
    std::size_t used = 0;
    const auto parsed = std::stoull(value, &used);
    if (used != text.size() || parsed == 0 ||
        parsed > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument(std::string(name) + " must be a positive integer");
    }
    return parsed;
}

Options options(int argc, char** argv) {
    if (argc < 2) {
        throw std::invalid_argument("missing fixture directory");
    }
    Options result;
    result.fixtures = argv[1];
    for (int index = 2; index < argc; ++index) {
        const std::string_view flag = argv[index];
        if (index + 1 >= argc) {
            throw std::invalid_argument("missing value for " + std::string(flag));
        }
        const char* value = argv[++index];
        if (flag == "--capture") result.capture = value;
        else if (flag == "--endpoint") result.endpoint = value;
        else if (flag == "--ca") result.ca = value;
        else if (flag == "--poll-ms") result.poll_ms = number(value, "poll-ms");
        else if (flag == "--run-for-ms") result.run_for_ms = number(value, "run-for-ms");
        else throw std::invalid_argument("unknown option " + std::string(flag));
    }
    if (result.endpoint.empty() != result.ca.empty()) {
        throw std::invalid_argument("--endpoint and --ca must be provided together");
    }
    if (result.capture && !result.endpoint.empty()) {
        throw std::invalid_argument("--capture and --endpoint cannot be combined");
    }
    return result;
}

std::uint64_t monotonic_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now().time_since_epoch()).count());
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto config = options(argc, argv);
        const auto snapshots = load(config.fixtures);
        SDL_SetMainReady();
        lv_init();
        auto* display = lv_sdl_window_create(opsglyph::display_width, opsglyph::display_height);
        require(display != nullptr, SDL_GetError());
        lv_sdl_window_set_title(display, "OpsGlyph | DEMO");
        lv_sdl_window_set_resizeable(display, false);
        lv_sdl_mouse_create();
        auto* group = lv_group_create();
        lv_indev_set_group(lv_sdl_keyboard_create(), group);
        Scene scene(lv_display_get_screen_active(display), snapshots, group);
        if (config.capture) {
            capture(display, scene, config.fixtures, *config.capture);
            lv_display_delete(display);
        } else if (!config.endpoint.empty()) {
            SnapshotState state;
            scene.show_delivery(state, monotonic_ms());
            std::cout << "network: offline\n" << std::flush;
            opsglyph::SnapshotPoller poller(
                {config.endpoint, config.ca.string(), 1'500, 3'000},
                std::chrono::milliseconds(config.poll_ms));
            poller.start();
            const auto started = Clock::now();
            auto next_age_render = started;
            bool ever_connected = false;
            while (lv_is_initialized() && lv_display_get_default() &&
                   (config.run_for_ms == 0 || Clock::now() - started <
                    std::chrono::milliseconds(config.run_for_ms))) {
                const auto now = monotonic_ms();
                if (auto result = poller.take_latest()) {
                    const bool was_online = state.online();
                    if (result->kind == opsglyph::HttpResultKind::updated &&
                        state.accept(result->body, result->received_ms, result->project_age_s)) {
                        poller.acknowledge(result->etag);
                        std::cout << "network: " << (ever_connected && !was_online ? "reconnected" : "connected")
                                  << " snapshot sequence " << state.snapshot().sequence << '\n';
                        ever_connected = true;
                    } else if (result->kind == opsglyph::HttpResultKind::not_modified &&
                               state.confirm_not_modified()) {
                        std::cout << "network: not modified, age " << state.age_seconds(now) << "s\n";
                    } else {
                        state.mark_offline();
                        if (was_online && state.has_snapshot()) {
                            std::cout << "network: offline, retaining sequence "
                                      << state.snapshot().sequence << '\n';
                        }
                    }
                    scene.show_delivery(state, now);
                    std::cout << std::flush;
                }
                if (Clock::now() >= next_age_render) {
                    scene.show_delivery(state, now);
                    next_age_render = Clock::now() + std::chrono::seconds(1);
                }
                scene.update_uptime();
                lv_timer_handler();
                SDL_Delay(5);
            }
            poller.stop();
            lv_display_delete(display);
        } else {
            scene.select(0);
            const auto started = Clock::now();
            while (lv_is_initialized() && lv_display_get_default()) {
                const auto elapsed = Clock::now() - started;
                scene.update_uptime();
                const std::size_t scenario = elapsed >= std::chrono::seconds(10) ? 2
                                             : elapsed >= std::chrono::seconds(5) ? 1 : 0;
                if (scenario != scene.selected()) {
                    scene.select(scenario);
                }
                lv_timer_handler();
                SDL_Delay(5);
            }
        }
        lv_sdl_quit();
        if (lv_is_initialized()) {
            lv_deinit();
        }
    } catch (const std::exception& error) {
        std::cerr << "Usage: opsglyph-simulator FIXTURES [--capture OUTPUT_DIR | "
                     "--endpoint HTTPS_URL --ca CA [--poll-ms N] [--run-for-ms N]]\n"
                  << error.what() << '\n';
        return argc < 2 ? 2 : 1;
    }
}
