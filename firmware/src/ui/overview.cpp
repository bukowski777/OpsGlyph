#include "overview.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace opsglyph {
namespace {

constexpr std::uint32_t background = 0x111820;
constexpr std::uint32_t surface = 0x1C2934;
constexpr std::uint32_t raised_surface = 0x243442;
constexpr std::uint32_t border = 0x3B4E5C;
constexpr std::uint32_t text = 0xEDF3F7;
constexpr std::uint32_t muted = 0xA2B3C2;
constexpr std::uint32_t healthy = 0x72E2B2;
constexpr std::uint32_t activity = 0x78B7EF;
constexpr std::uint32_t attention = 0xF2BB72;
constexpr std::uint32_t incident = 0xEB767B;
constexpr std::uint32_t sleeping = 0x8293A5;
constexpr std::uint32_t unknown = 0xAC9EBD;
constexpr int margin = 12;
constexpr int card_width = 222;
constexpr int row_height = 70;
constexpr int event_text_width = 428;
constexpr lv_point_precise_t pulse_glyph[] = {{0, 10}, {6, 10}, {11, 3}, {17, 18}, {23, 8}, {29, 8}};
constexpr lv_point_precise_t grid_glyph[] = {
    {0, 2}, {29, 2}, {29, 19}, {0, 19}, {0, 2}, {14, 2}, {14, 19},
};
constexpr lv_point_precise_t focus_glyph[] = {{0, 10}, {14, 0}, {29, 10}, {14, 20}, {0, 10}};

lv_obj_t* rectangle(lv_obj_t* parent, int x, int y, int width, int height, std::uint32_t color) {
    auto* object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_scrollable(object, false);
    lv_obj_set_clickable(object, false);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    return object;
}

lv_obj_t* panel(lv_obj_t* parent, int x, int y, int width, int height) {
    auto* object = rectangle(parent, x, y, width, height, surface);
    lv_obj_set_style_radius(object, 10, 0);
    return object;
}

lv_obj_t* label(lv_obj_t* parent, int x, int y, const char* value,
                const lv_font_t* font = &lv_font_montserrat_14, std::uint32_t color = text) {
    auto* object = lv_label_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(object, font, 0);
    lv_label_set_text_static(object, value);
    return object;
}

void truncate(lv_obj_t* object, int width) {
    lv_obj_set_width(object, width);
    lv_obj_set_height(object, lv_font_get_line_height(lv_obj_get_style_text_font(object, LV_PART_MAIN)));
    lv_label_set_long_mode(object, LV_LABEL_LONG_MODE_DOTS);
}

struct Tone {
    const char* label;
    std::uint32_t color;
    const char* mark;
};

bool current_snapshot(DeliveryStatus delivery) {
    return delivery.has_snapshot && (delivery.local_replay || (delivery.online && !delivery.stale));
}

const char* http_reason(HttpReason reason, Health health) {
    if (reason == HttpReason::content_mismatch && (health == Health::critical || health == Health::warning)) {
        return "Content mismatch";
    }
    if (reason == HttpReason::content_unavailable && health == Health::unknown) return "JSON unavailable";
    return nullptr;
}

bool current_project_data(DeliveryStatus delivery, std::uint32_t valid_for_s) {
    return delivery.has_snapshot && (delivery.online || delivery.local_replay) &&
           delivery.project_age_seconds < valid_for_s;
}

void show_attempt_summary(lv_obj_t* label, const ProjectHttp& http, std::uint64_t project_age) {
    const std::string_view outcomes(http.attempts.data());
    const auto count = static_cast<unsigned>(outcomes.size());
    const auto successes = static_cast<unsigned>(std::count(outcomes.begin(), outcomes.end(), 'S'));
    const auto failures = static_cast<unsigned>(std::count(outcomes.begin(), outcomes.end(), 'F'));
    char age[24] = "Age unknown";
    if (project_age < unknown_project_age_s) {
        const auto seconds = static_cast<unsigned>(project_age + http.latest_attempt_age_s);
        if (seconds >= 86'400) {
            std::snprintf(age, sizeof(age), "Last 1d+ ago");
        } else {
            const auto unit = seconds >= 3600 ? 3600U : seconds >= 60 ? 60U : 1U;
            const char suffix = unit == 3600 ? 'h' : unit == 60 ? 'm' : 's';
            std::snprintf(age, sizeof(age), "Last %u%c ago", seconds / unit, suffix);
        }
    }
    char summary[112];
    std::snprintf(summary, sizeof(summary), "%u check%s   %u OK   %u failed   %u unknown   /   %s",
                  count, count == 1 ? "" : "s", successes, failures, count - successes - failures, age);
    if (std::strcmp(lv_label_get_text(label), summary) != 0) lv_label_set_text(label, summary);
}

Tone project_tone(const ProjectReading& project, DeliveryStatus delivery) {
    if (current_project_data(delivery, project.valid_for_s)) {
        switch (project.health) {
            case Health::ok: return {"Healthy", healthy, "+"};
            case Health::warning: return {"Attention", attention, "!"};
            case Health::critical: return {"Incident", incident, "!"};
            case Health::disabled: return {"Paused", sleeping, "II"};
            default: break;
        }
    }
    return {"Unknown", unknown, "?"};
}

void set_project_glyph(lv_obj_t* line, ProjectGlyph glyph) {
    switch (glyph) {
        case ProjectGlyph::grid: lv_line_set_points(line, grid_glyph, std::size(grid_glyph)); break;
        case ProjectGlyph::focus: lv_line_set_points(line, focus_glyph, std::size(focus_glyph)); break;
        default: lv_line_set_points(line, pulse_glyph, std::size(pulse_glyph)); break;
    }
}

Tone system_status(const Snapshot& snapshot, DeliveryStatus delivery) {
    if (!current_snapshot(delivery)) return {"Unknown", unknown, "?"};
    if (snapshot.total_targets == 0) return {"No sources", unknown, "?"};
    auto health = snapshot.health;
    // A confirmed incident is warning or critical. Only a critical summary can outrank it.
    if (snapshot.incident_current && health != Health::critical) {
        health = snapshot.incident_severity;
    }
    switch (health) {
        case Health::ok:
            if (snapshot.fresh_targets == snapshot.total_targets && snapshot.visible_sources_nominal) {
                return {"Healthy", healthy, "+"};
            }
            break;
        case Health::warning: return {"Attention", attention, "!"};
        case Health::critical: return {"Incident", incident, "!"};
        case Health::disabled: return {"Paused", sleeping, "II"};
        case Health::unknown: break;
    }
    return {"Unknown", unknown, "?"};
}

const char* source_status(SourceState source, DeliveryStatus delivery) {
    if (!current_snapshot(delivery)) return "Cached observation";
    if (source.freshness == Freshness::stale) return "Source stale";
    if (source.freshness == Freshness::fresh && source.health == Health::unknown) return "Health unverified";
    if (!source.current()) return "Source unavailable";
    return "Source current";
}

void set_percent(lv_obj_t* object, const std::optional<float>& value) {
    if (!value) {
        lv_label_set_text_static(object, "--");
        return;
    }
    const auto tenths = static_cast<unsigned>(*value * 10.0F + 0.5F);
    lv_label_set_text_fmt(object, "%u.%u%%", tenths / 10, tenths % 10);
}

void set_duration(lv_obj_t* object, const std::optional<std::uint64_t>& value) {
    if (!value) {
        lv_label_set_text_static(object, "--");
        return;
    }
    const auto seconds = static_cast<unsigned long long>(*value);
    if (seconds < 60) {
        lv_label_set_text_fmt(object, "%llus", seconds);
    } else {
        lv_label_set_text_fmt(object, "%llum%02llus", seconds / 60, seconds % 60);
    }
}

const char* workflow_result(const Snapshot& snapshot) {
    if (!snapshot.has_workflow) {
        return snapshot.has_delivery_target ? "No run reported" : "--";
    }
    const std::string_view status(snapshot.workflow_status.data());
    if (status == "in_progress") return "Working";
    if (status == "queued") return "Queued";
    const std::string_view conclusion(snapshot.workflow_conclusion.data());
    if (conclusion == "success") return "Run passed";
    if (conclusion == "failure") return "Run failed";
    if (conclusion == "cancelled") return "Cancelled";
    return conclusion.empty() ? snapshot.workflow_status.data() : snapshot.workflow_conclusion.data();
}

const char* github_collection_message(CollectionStatus status) {
    switch (status) {
        case CollectionStatus::pending: return "Checking GitHub";
        case CollectionStatus::unavailable: return "GitHub unavailable";
        case CollectionStatus::rate_limited: return "Rate limited";
        default: return nullptr;
    }
}

const char* run_label(RunResult result) {
    switch (result) {
        case RunResult::passed: return "Run passed";
        case RunResult::failed: return "Run failed";
        case RunResult::cancelled: return "Cancelled";
        case RunResult::timed_out: return "Timed out";
        case RunResult::working: return "In progress";
        case RunResult::queued: return "Queued";
        case RunResult::reported: return "Run reported";
        default: return "No run reported";
    }
}

std::uint32_t run_color(RunResult result) {
    switch (result) {
        case RunResult::passed: return healthy;
        case RunResult::failed:
        case RunResult::timed_out: return attention;
        case RunResult::working:
        case RunResult::queued: return activity;
        default: return muted;
    }
}

const char* missing_source(const ProjectDetails& details, const char* absent) {
    return !details.available || details.missing ? "Details unavailable" : absent;
}

const char* incident_cause(const ProjectIncident& report) {
    return report.is_host ? "High disk usage" : "HTTP check failed";
}

const char* pulse_workflow(const Snapshot& snapshot, DeliveryStatus delivery) {
    if (current_snapshot(delivery)) {
        if (const auto* message = github_collection_message(snapshot.github_collection)) return message;
        if (snapshot.github_collection == CollectionStatus::current &&
            snapshot.delivery.freshness == Freshness::fresh) {
            return workflow_result(snapshot);
        }
    }
    if (!snapshot.has_workflow) {
        return current_snapshot(delivery) && snapshot.github_collection == CollectionStatus::legacy
            ? workflow_result(snapshot) : "--";
    }
    if (current_snapshot(delivery)) {
        if (snapshot.delivery.current()) return workflow_result(snapshot);
        // v1 can report unknown health for a real run in progress or after a collector error.
        if (snapshot.delivery.freshness == Freshness::fresh) {
            const std::string_view status(snapshot.workflow_status.data());
            if (status == "in_progress") return "Seen in progress";
            if (status == "queued") return "Seen queued";
        }
    }
    return "Last run in Delivery";
}

const char* signal_text(const Snapshot& snapshot, DeliveryStatus delivery) {
    if (!delivery.has_snapshot) return "Waiting for first snapshot";
    if (!delivery.local_replay && !delivery.online) return "Connection lost";
    if (delivery.stale) return "Snapshot is stale";
    if (snapshot.incident_current) return snapshot.incident_title.data();
    if (snapshot.health == Health::critical) return "Critical source report";
    if (snapshot.health == Health::warning) return "Source needs attention";
    if (snapshot.total_targets && snapshot.health == Health::disabled) return "Source monitoring paused";
    if (snapshot.open_incidents) return "Earlier incident in Events";
    if (!snapshot.total_targets) return "No sources configured";
    if (snapshot.health != Health::ok || snapshot.fresh_targets < snapshot.total_targets ||
        !snapshot.visible_sources_nominal) return "Source health unverified";
    return "No active signals";
}

} // namespace

Overview::Overview(lv_obj_t* root, lv_group_t* input_group, DisplaySettings settings)
    : root_(root), input_group_(input_group), settings_(settings) {
    lv_obj_remove_style_all(root);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(root, lv_color_hex(background), 0);

    brand_ = label(root, margin, 11, settings_.quiet() ? "Quiet" : "OpsGlyph", &lv_font_montserrat_20);
    connection_ = label(root, 120, 15, "No snapshot", &lv_font_montserrat_14, muted);
    truncate(connection_, 258);
    lv_obj_set_style_text_align(connection_, LV_TEXT_ALIGN_RIGHT, 0);
    rectangle(root, margin, 43, 456, 1, border);

    constexpr std::array names{"Overview", "Infra", "Delivery", "Events"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        auto* button = nav_[index] = lv_button_create(root);
        lv_obj_set_pos(button, margin + static_cast<int>(index) * 114, 268);
        lv_obj_set_size(button, 108, 44);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(raised_surface), LV_STATE_PRESSED);
        lv_obj_set_style_radius(button, 10, 0);
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_outline_color(button, lv_color_hex(activity), LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(button, navigate, LV_EVENT_CLICKED, this);
        if (input_group) {
            lv_group_add_obj(input_group, button);
        }
        lv_obj_center(label(button, 0, 0, names[index]));
    }
    create_project_views(root);
    device_button_ = button(root, 386, 2, 82, 40, device_action);
    mode_ = label(device_button_, 0, 0, "--", &lv_font_montserrat_14, muted);
    lv_obj_align(mode_, LV_ALIGN_CENTER, -11, 0);
    lv_obj_align(label(device_button_, 0, 0, LV_SYMBOL_SETTINGS, &lv_font_montserrat_14, activity),
                 LV_ALIGN_RIGHT_MID, -8, 0);
    select(View::overview);
}

lv_obj_t* Overview::button(lv_obj_t* parent, int x, int y, int width, int height, lv_event_cb_t handler) {
    auto* button = lv_button_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(surface), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(raised_surface), LV_STATE_PRESSED);
    lv_obj_set_style_radius(button, 10, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(border), 0);
    lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_color(button, lv_color_hex(activity), LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(button, handler, LV_EVENT_CLICKED, this);
    if (input_group_) lv_group_add_obj(input_group_, button);
    return button;
}

void Overview::create_project_views(lv_obj_t* root) {
    scope_button_ = button(root, margin, 47, 96, 40, open_project_view);
    scope_label_ = label(scope_button_, 0, 0, "< Projects");
    truncate(scope_label_, 82);
    lv_obj_set_style_text_align(scope_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(scope_label_);

    project_selector_button_ = button(root, 116, 47, 250, 40, open_project_view);
    project_selector_label_ = label(project_selector_button_, 12, 12, "Project");
    truncate(project_selector_label_, 190);
    label(project_selector_button_, 222, 12, LV_SYMBOL_DOWN, &lv_font_montserrat_14, muted);

    project_list_ = rectangle(root, 0, 45, display_width, 218, background);
    project_heading_ = label(project_list_, margin, 9, "Projects", &lv_font_montserrat_20);
    project_context_ = label(root, 256, 57, "", &lv_font_montserrat_14, muted);
    truncate(project_context_, 212);
    lv_obj_set_style_text_align(project_context_, LV_TEXT_ALIGN_RIGHT, 0);
    project_footer_ = label(project_list_, margin, 196, "", &lv_font_montserrat_14, muted);
    truncate(project_footer_, 456);
    for (std::size_t index = 0; index < project_rows_.size(); ++index) {
        auto& row = project_rows_[index];
        row.button = button(project_list_, margin, 42 + static_cast<int>(index) * 55, 456, 48, open_project_view);
        row.glyph = lv_line_create(row.button);
        lv_obj_set_pos(row.glyph, 13, 12);
        lv_obj_set_style_line_width(row.glyph, 2, 0);
        lv_obj_set_style_line_rounded(row.glyph, true, 0);
        row.name = label(row.button, 53, 12, "", &lv_font_montserrat_20);
        truncate(row.name, 250);
        row.detail = label(row.button, 53, 30, "", &lv_font_montserrat_14, muted);
        row.health = label(row.button, 310, 12, "", &lv_font_montserrat_20);
        truncate(row.health, 126);
    }

    lv_obj_add_event_cb(project_rows_[0].button, draw_http_attempts, LV_EVENT_DRAW_MAIN, this);
    system_entry_ = button(project_list_, margin, 174, 456, 44, open_project_view);
    lv_obj_set_style_bg_color(system_entry_, lv_color_hex(background), 0);
    label(system_entry_, 14, 12, "System overview", &lv_font_montserrat_14, activity);
}

void Overview::open_project_view(lv_event_t* event) {
    auto& overview = *static_cast<Overview*>(lv_event_get_user_data(event));
    const auto* clicked = lv_event_get_target_obj(event);
    if (clicked == overview.scope_button_) {
        overview.focused_project_.reset();
        overview.project_selector_open_ = false;
        overview.system_view_selected_ = false;
        overview.select(View::overview);
        return;
    } else if (clicked == overview.project_selector_button_) {
        overview.project_selector_open_ = !overview.project_selector_open_;
    } else if (clicked == overview.system_entry_) {
        overview.focused_project_.reset();
        overview.project_selector_open_ = false;
        overview.system_view_selected_ = true;
        overview.select(View::overview);
        return;
    } else {
        for (const auto& row : overview.project_rows_) {
            if (clicked == row.button && row.project_index < overview.snapshot_.project_count) {
                const bool preserve_section = overview.project_selector_open_;
                overview.focused_project_ = row.project_index;
                overview.project_selector_open_ = false;
                overview.system_view_selected_ = false;
                if (!preserve_section) {
                    overview.select(View::overview);
                    return;
                }
                break;
            }
        }
    }
    overview.show_selected();
}

void Overview::show_projects() {
    lv_label_set_text_static(project_heading_, project_selector_open_ ? "Switch project" : "Projects");
    if (project_selector_open_) {
        const auto tone = project_tone(snapshot_.projects[*focused_project_], delivery_);
        lv_label_set_text_static(project_context_, tone.label);
        lv_obj_set_style_text_color(project_context_, lv_color_hex(tone.color), 0);
    } else if (snapshot_.project_count == 0) {
        lv_label_set_text_static(project_context_, "No projects yet");
        lv_obj_set_style_text_color(project_context_, lv_color_hex(muted), 0);
    } else {
        lv_label_set_text_fmt(project_context_, "%u project%s", static_cast<unsigned>(snapshot_.project_count),
                              snapshot_.project_count == 1 ? "" : "s");
        lv_obj_set_style_text_color(project_context_, lv_color_hex(muted), 0);
    }
    lv_label_set_text_static(project_footer_, "");
    std::array<std::size_t, max_projects> ordered{};
    for (std::size_t index = 0; index < snapshot_.project_count; ++index) ordered[index] = index;
    const auto rank = [this](std::size_t index) {
        switch (project_tone(snapshot_.projects[index], delivery_).color) {
            case incident: return 4;
            case attention: return 3;
            case unknown: return 2;
            case healthy: return 1;
            default: return 2;
        }
    };
    // Stable insertion sort keeps this bounded three-row path allocation-free on every poll.
    for (std::size_t index = 1; index < snapshot_.project_count; ++index) {
        const auto project_index = ordered[index];
        auto slot = index;
        while (slot > 0 && rank(project_index) > rank(ordered[slot - 1])) {
            ordered[slot] = ordered[slot - 1];
            --slot;
        }
        ordered[slot] = project_index;
    }
    for (std::size_t slot = 0; slot < project_rows_.size(); ++slot) {
        auto& row = project_rows_[slot];
        const bool available = slot < snapshot_.project_count;
        lv_obj_set_hidden(row.button, !available);
        if (!available) {
            row.project_index = max_projects;
            continue;
        }
        const auto project_index = ordered[slot];
        const auto& project = snapshot_.projects[project_index];
        const auto tone = project_tone(project, delivery_);
        row.project_index = project_index;
        const bool spacious = snapshot_.project_count <= 2;
        const int row_height = spacious ? 60 : 40;
        const int row_step = row_height + 4;
        lv_obj_set_y(row.button, 38 + static_cast<int>(slot) * row_step);
        lv_obj_set_height(row.button, row_height);
        lv_obj_set_clickable(row.button, true);
        lv_obj_remove_state(row.button, LV_STATE_DISABLED);
        lv_obj_set_style_border_width(row.button, 1, 0);
        lv_obj_set_y(row.glyph, spacious ? 19 : 9);
        lv_obj_set_pos(row.name, 53, spacious ? 8 : 4);
        lv_obj_set_style_text_font(row.name, spacious ? &lv_font_montserrat_20 : &lv_font_montserrat_14, 0);
        truncate(row.name, 250);
        lv_obj_set_pos(row.detail, 53, spacious ? 35 : 21);
        truncate(row.detail, 250);
        lv_obj_set_style_text_align(row.detail, LV_TEXT_ALIGN_LEFT, 0);
        const auto* detail = project.source.front() ? project.source.data() :
                             tone.color == healthy ? "No active signals" : "Status unverified";
        lv_label_set_text(row.detail, detail);
        lv_obj_set_pos(row.health, 310, spacious ? 21 : 11);
        lv_obj_set_style_text_font(row.health, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(row.health, LV_TEXT_ALIGN_RIGHT, 0);
        truncate(row.health, 126);
        set_project_glyph(row.glyph, project.glyph);
        lv_obj_set_style_line_color(row.glyph, lv_color_hex(tone.color), 0);
        lv_label_set_text(row.name, project.name.data());
        lv_label_set_text_static(row.health, tone.label);
        lv_obj_set_style_text_color(row.health, lv_color_hex(tone.color), 0);
    }
    lv_obj_set_hidden(system_entry_, project_selector_open_);
    if (!project_selector_open_) {
        const int row_step = snapshot_.project_count <= 2 ? 64 : 44;
        lv_obj_set_y(system_entry_, 38 + static_cast<int>(snapshot_.project_count) * row_step + 4);
    }
}

void Overview::draw_http_attempts(lv_event_t* event) {
    const auto& ui = *static_cast<Overview*>(lv_event_get_user_data(event));
    if (!ui.focused_project_ || ui.project_selector_open_ || ui.selected_ != View::infra) return;
    const auto& details = ui.snapshot_.projects[*ui.focused_project_].details;
    const std::string_view outcomes(details.http.attempts.data());
    if (outcomes.empty()) return;

    // Draw in the existing HTTP row. Empty slots on the left are not unknown checks.
    lv_area_t row;
    lv_obj_get_coords(lv_event_get_target_obj(event), &row);
    const bool compact = details.host.source.present();
    const auto middle = row.y2 - (compact ? 12 : 19);
    auto* layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = current_project_data(ui.delivery_, details.http.source.valid_for_s) ? LV_OPA_COVER : LV_OPA_70;
    constexpr int pitch = 18;
    const auto left = row.x1 + (lv_area_get_width(&row) - static_cast<int>(max_history_points) * pitch) / 2;
    const auto padding = max_history_points - outcomes.size();
    for (std::size_t i = 0; i < max_history_points; ++i) {
        const auto x = left + static_cast<int>(i) * pitch + pitch / 2;
        const auto draw = [&](int width, int height, std::uint32_t color, int radius = 2) {
            rect.radius = radius;
            rect.bg_color = lv_color_hex(color);
            const lv_area_t slot{x - width / 2, middle - height / 2, x + width / 2 - 1, middle + height / 2 - 1};
            lv_draw_rect(layer, &rect, &slot);
        };
        switch (i < padding ? ' ' : outcomes[i - padding]) {
            case 'S': draw(10, compact ? 12 : 20, healthy); break;
            case 'F': draw(14, 6, incident); break;
            case 'U': draw(8, 8, unknown, LV_RADIUS_CIRCLE); break;
            default: draw(14, 2, border); break;
        }
    }
}

void Overview::show_project_screen() {
    const auto& project = snapshot_.projects[*focused_project_];
    const bool history = selected_ == View::infra && project.details.http.attempts.front();
    const bool compact = history && project.details.host.source.present();
    std::size_t count = 0;
    int next_y = compact ? 34 : 40;
    lv_obj_set_y(project_footer_, history ? (compact ? 101 : 134) : 148);
    if (history) show_attempt_summary(project_footer_, project.details.http, delivery_.project_age_seconds);
    else lv_label_set_text_static(project_footer_, "");
    const auto add_row = [&](const char* name, const char* detail, const char* result, std::uint32_t color,
                             ProjectGlyph glyph, bool hero = false, std::size_t index = max_projects) {
        if (count == project_rows_.size()) return;
        const bool strip = history && count == 0;
        auto& row = project_rows_[count++];
        const auto height = strip ? (compact ? 65 : 86) : (hero ? 76 : 52);
        row.project_index = index;
        lv_obj_set_hidden(row.button, false);
        lv_obj_set_y(row.button, next_y);
        lv_obj_set_height(row.button, height);
        next_y += height + (strip ? 21 : 8);
        lv_obj_set_clickable(row.button, index != max_projects);
        lv_obj_set_style_border_width(row.button, index == max_projects ? 0 : 1, 0);
        if (index == max_projects) lv_obj_add_state(row.button, LV_STATE_DISABLED);
        else lv_obj_remove_state(row.button, LV_STATE_DISABLED);
        lv_obj_set_y(row.glyph, hero ? 28 : 15);
        set_project_glyph(row.glyph, glyph);
        lv_obj_set_style_line_color(row.glyph, lv_color_hex(color), 0);

        lv_obj_set_pos(row.name, 53, hero ? 8 : (compact && strip ? 3 : 5));
        lv_obj_set_style_text_font(row.name, hero ? &lv_font_montserrat_14 : &lv_font_montserrat_20, 0);
        truncate(row.name, hero ? 184 : 231);
        lv_label_set_text(row.name, name);

        lv_obj_set_pos(row.detail, hero ? 235 : 53, hero ? 8 : (compact && strip ? 26 : 31));
        lv_obj_set_style_text_align(row.detail, hero ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        truncate(row.detail, hero ? 207 : 233);
        lv_label_set_text(row.detail, detail);

        lv_obj_set_pos(row.health, hero ? 53 : 287, hero ? 29 : 18);
        lv_obj_set_style_text_font(row.health, hero ? &lv_font_montserrat_28 : &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(row.health, hero ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(row.health, lv_color_hex(color), 0);
        truncate(row.health, hero ? 388 : 155);
        lv_label_set_text(row.health, result);
    };

    const auto coverage = [&](const ProjectReading& project, char* output, std::size_t size) {
        const auto& details = project.details;
        if (!details.available) {
            const bool current = delivery_.has_snapshot && (delivery_.online || delivery_.local_replay) &&
                                 delivery_.project_age_seconds < project.coverage_for_s;
            std::snprintf(output, size, current ? "Verified %u/%u / Assigned %u" :
                                               "Last verified %u/%u / Assigned %u",
                          static_cast<unsigned>(project.verified_required), static_cast<unsigned>(project.required),
                          static_cast<unsigned>(project.total));
            return;
        }
        if (current_project_data(delivery_, details.fresh_for_s)) {
            std::snprintf(output, size, "%u / %u sources fresh", static_cast<unsigned>(details.fresh),
                          static_cast<unsigned>(project.total));
        } else {
            std::snprintf(output, size, "%s", project.total ? "Sources unverified" : "No sources assigned");
        }
    };
    const auto add_http = [&](const ProjectReading& project) {
        const auto& http = project.details.http;
        if (!http.source.present()) {
            add_row(project.name.data(), "", missing_source(project.details, "No HTTP check"), muted, project.glyph);
            return;
        }
        const bool fresh = current_project_data(delivery_, http.source.valid_for_s);
        const bool current = fresh && http.health != Health::unknown;
        const bool responding = current && http.health == Health::ok;
        const auto color = responding ? healthy : !current ? muted
                           : http.health == Health::critical ? incident : attention;
        char status[32] = "Unknown";
        char last_success[40] = "";
        if (http.last_success_utc.front()) {
            std::snprintf(last_success, sizeof(last_success), "Last success %s UTC", http.last_success_utc.data() + 5);
        }
        if (const auto* reason = http_reason(http.reason, http.health); fresh && reason) {
            std::snprintf(status, sizeof(status), "%s", reason);
        } else if (current && responding && http.status && http.latency_ms) {
            std::snprintf(status, sizeof(status), "%u / %u ms", static_cast<unsigned>(*http.status),
                          static_cast<unsigned>(*http.latency_ms));
        } else if (current && http.status) {
            std::snprintf(status, sizeof(status), "HTTP %u", static_cast<unsigned>(*http.status));
        } else if (current) {
            std::snprintf(status, sizeof(status), "%s", responding ? "Responding" : "Check failed");
        }
        add_row(http.source.name.data(), last_success, status, color, project.glyph);
    };
    const auto add_host = [&](const ProjectReading& project) {
        const auto& host = project.details.host;
        const auto active = current_project_data(delivery_, host.source.valid_for_s);
        const char* state = "Unknown";
        auto color = muted;
        if (active) {
            switch (host.health) {
                case Health::ok: state = "Host online"; color = healthy; break;
                case Health::warning: state = "Disk needs attention"; color = attention; break;
                case Health::critical: state = "High disk usage"; color = incident; break;
                case Health::disabled: state = "Paused"; color = sleeping; break;
                case Health::unknown: break;
            }
        }
        char metrics[50] = "";
        if (active && host.health != Health::unknown && host.health != Health::disabled &&
            host.cpu_pct && host.ram_pct && host.disk_pct) {
            std::snprintf(metrics, sizeof(metrics), "CPU %.0f%% / RAM %.0f%% / Disk %.0f%%",
                          static_cast<double>(*host.cpu_pct), static_cast<double>(*host.ram_pct),
                          static_cast<double>(*host.disk_pct));
        }
        add_row(host.source.name.data(), metrics, state, color, project.glyph);
    };
    const auto add_delivery = [&](const ProjectReading& project) {
        const auto& delivery = project.details.delivery;
        if (!delivery.source.present()) {
            add_row(project.name.data(), "", missing_source(project.details, "No GitHub source"),
                    muted, project.glyph);
            return;
        }
        const auto active = current_project_data(delivery_, delivery.source.valid_for_s) &&
                            delivery.collection == CollectionStatus::current;
        const auto link_up = delivery_.has_snapshot && (delivery_.online || delivery_.local_replay);
        char status[40] = "";
        const auto* collection = link_up ? github_collection_message(delivery.collection) : nullptr;
        auto color = muted;
        if (collection) {
            std::snprintf(status, sizeof(status), "%s", collection);
        } else if (active) {
            std::snprintf(status, sizeof(status), "%s", run_label(delivery.result));
            color = run_color(delivery.result);
        } else if (delivery.result != RunResult::none) {
            std::snprintf(status, sizeof(status), "Last seen: %s", run_label(delivery.result));
        } else {
            std::snprintf(status, sizeof(status), "No current result");
        }
        add_row(delivery.source.name.data(), delivery.branch.data(), status, color, project.glyph);
        if (delivery.updated_utc.front()) {
            lv_label_set_text_fmt(project_footer_, "Updated %s UTC", delivery.updated_utc.data());
        }
    };

    switch (selected_) {
            case View::overview: {
                lv_label_set_text_static(project_heading_, "Overview");
                char source_count[40]{};
                coverage(project, source_count, sizeof(source_count));
                const auto tone = project_tone(project, delivery_);
                add_row(project.name.data(), source_count, tone.label, tone.color, project.glyph, true);
                if (project.observed_utc.front()) {
                    lv_label_set_text_fmt(project_footer_, "Observed %s UTC", project.observed_utc.data());
                }
                break;
            }
            case View::infra:
                lv_label_set_text_static(project_heading_, "Infrastructure");
                if (project.details.http.source.present()) add_http(project);
                if (project.details.host.source.present()) add_host(project);
                if (!count) add_row(project.name.data(), "", missing_source(project.details, "No infrastructure source"),
                                    muted, project.glyph);
                break;
            case View::delivery:
                lv_label_set_text_static(project_heading_, "Delivery");
                add_delivery(project);
                break;
            case View::events: {
                lv_label_set_text_static(project_heading_, "Events");
                const auto& details = project.details;
                const auto& report = details.incident;
                const auto active = current_project_data(delivery_, report.source.valid_for_s);
                if (details.open_incidents) {
                    char date[40]{};
                    std::snprintf(date, sizeof(date), "Opened %s UTC", report.opened_utc.data());
                    add_row(report.source.name.data(), date, active ? incident_cause(report) : "Earlier report",
                            active ? incident : muted, project.glyph);
                } else {
                    const bool observed = project.total && details.fresh == project.total && !details.missing &&
                                          current_project_data(delivery_, details.fresh_for_s);
                    add_row(project.name.data(), "", project.total == 0 ? "No sources assigned" :
                            observed ? "No open incidents" : "No incidents in last snapshot",
                            observed ? healthy : muted, project.glyph, true);
                }
                break;
            }
        }
    for (; count < project_rows_.size(); ++count) {
        project_rows_[count].project_index = max_projects;
        lv_obj_set_hidden(project_rows_[count].button, true);
    }
}

void Overview::create_home(lv_obj_t* page) {
    auto* signal_panel = panel(page, margin, 5, 456, 54);
    lv_obj_set_style_bg_color(signal_panel, lv_color_hex(raised_surface), 0);
    label(signal_panel, 12, 5, "SIGNAL", &lv_font_montserrat_14, muted);
    signal_ = label(signal_panel, 12, 20, "--");
    truncate(signal_, 432);
    lv_obj_set_height(signal_, 2 * lv_font_get_line_height(&lv_font_montserrat_14));

    for (std::size_t index = 0; index < cards_.size(); ++index) {
        cards_[index] = panel(page, 0, 0, card_width, row_height);
    }
    auto* health = cards_[static_cast<std::size_t>(HomeBlock::health)];
    indicator_ = panel(health, 12, 8, 41, 32);
    lv_obj_set_style_bg_color(indicator_, lv_color_hex(background), 0);
    lv_obj_set_style_border_width(indicator_, 1, 0);
    glyph_ = lv_line_create(indicator_);
    lv_obj_set_pos(glyph_, 5, 5);
    lv_obj_set_style_line_width(glyph_, 2, 0);
    lv_obj_set_style_line_rounded(glyph_, true, 0);
    lv_line_set_points(glyph_, pulse_glyph, std::size(pulse_glyph));
    glyph_mark_ = label(health, 58, 19, "?", &lv_font_montserrat_20, unknown);
    label(health, 76, 5, "System health", &lv_font_montserrat_14, muted);
    health_ = label(health, 76, 19, "Unknown", &lv_font_montserrat_20, unknown);
    truncate(health_, 142);

    auto* sources = cards_[static_cast<std::size_t>(HomeBlock::sources)];
    sources_label_ = label(sources, 12, 5, "Fresh sources", &lv_font_montserrat_14, muted);
    sources_ = label(sources, 12, 19, "--", &lv_font_montserrat_20);

    auto* latency = cards_[static_cast<std::size_t>(HomeBlock::latency)];
    latency_label_ = label(latency, 12, 5, "HTTP latency", &lv_font_montserrat_14, muted);
    latency_ = label(latency, 12, 19, "--", &lv_font_montserrat_20);
    trend_ = lv_line_create(latency);
    lv_obj_set_pos(trend_, 120, 8);
    lv_obj_set_style_line_width(trend_, 2, 0);
    lv_obj_set_style_line_color(trend_, lv_color_hex(activity), 0);
    lv_obj_set_style_line_rounded(trend_, true, 0);

    auto* incidents = cards_[static_cast<std::size_t>(HomeBlock::incidents)];
    incident_label_ = label(incidents, 12, 5, "Open incidents", &lv_font_montserrat_14, muted);
    incident_count_ = label(incidents, 12, 19, "--", &lv_font_montserrat_20);

    auto* delivery = cards_[static_cast<std::size_t>(HomeBlock::delivery)];
    label(delivery, 12, 5, "GitHub Actions", &lv_font_montserrat_14, muted);
    home_workflow_ = label(delivery, 12, 19, "--", &lv_font_montserrat_20);
    truncate(home_workflow_, 198);
}

void Overview::create_infra(lv_obj_t* page) {
    label(page, margin, 10, "Infra", &lv_font_montserrat_20);
    infra_state_ = label(page, 281, 15, "--", &lv_font_montserrat_14, muted);
    infra_name_ = label(page, margin, 39, "No host source", &lv_font_montserrat_14, muted);
    truncate(infra_name_, 456);
    constexpr std::array names{"CPU", "RAM", "Disk"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        auto* card = panel(page, margin + static_cast<int>(index) * 152, 78, 142, 91);
        auto* title = label(card, 12, 12, names[index], &lv_font_montserrat_14, muted);
        if (index < infra_metric_labels_.size()) infra_metric_labels_[index] = title;
        infra_values_[index] = label(card, 12, 39, "--", &lv_font_montserrat_28);
    }
    infra_footer_ = label(page, margin, 185, "Uptime", &lv_font_montserrat_14, muted);
    uptime_ = label(page, 87, 185, "--");
}

void Overview::create_delivery(lv_obj_t* page) {
    label(page, margin, 10, "Delivery", &lv_font_montserrat_20);
    delivery_state_ = label(page, 281, 15, "--", &lv_font_montserrat_14, muted);
    delivery_empty_ = label(page, margin, 39, "No GitHub Actions source", &lv_font_montserrat_14, muted);
    truncate(delivery_empty_, 456);
    workflow_updated_ = label(page, margin, 60, "", &lv_font_montserrat_14, muted);
    auto* card = delivery_details_ = panel(page, margin, 78, 456, 126);
    label(card, 14, 12, "Latest GitHub Actions run", &lv_font_montserrat_14, muted);
    workflow_state_ = label(card, 14, 39, "--", &lv_font_montserrat_28);
    truncate(workflow_state_, 425);
    label(card, 14, 89, "Branch", &lv_font_montserrat_14, muted);
    workflow_branch_ = label(card, 76, 89, "--");
    truncate(workflow_branch_, 207);
    label(card, 296, 89, "Duration", &lv_font_montserrat_14, muted);
    workflow_duration_ = label(card, 370, 89, "--");
    truncate(workflow_duration_, 73);
}

void Overview::create_events(lv_obj_t* page) {
    label(page, margin, 10, "Events", &lv_font_montserrat_20);
    events_count_ = label(page, 281, 15, "--", &lv_font_montserrat_14, muted);
    auto* card = panel(page, margin, 48, 456, 165);
    events_severity_ = label(card, 14, 12, "--");
    events_opened_ = label(card, 0, 0, "", &lv_font_montserrat_14, muted);
    lv_obj_align(events_opened_, LV_ALIGN_TOP_RIGHT, -14, 12);

    auto* detail = rectangle(card, 14, 42, 440, 113, surface);
    lv_obj_set_clickable(detail, true);
    lv_obj_set_click_focusable(detail, false);
    lv_obj_set_scrollable(detail, true);
    lv_obj_set_scroll_with_arrow(detail, true);
    lv_obj_set_scroll_dir(detail, LV_DIR_VER);
    lv_obj_set_scroll_elastic(detail, false);
    lv_obj_set_scroll_momentum(detail, false);
    lv_obj_set_scrollbar_mode(detail, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_opa(detail, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(detail, lv_color_hex(muted), LV_PART_SCROLLBAR);
    lv_obj_set_style_width(detail, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(detail, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_outline_width(detail, 2, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_color(detail, lv_color_hex(activity), LV_STATE_FOCUS_KEY);
    lv_obj_set_flex_flow(detail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(detail, 8, 0);

    events_title_ = label(detail, 0, 0, "--", &lv_font_montserrat_20);
    events_source_ = label(detail, 0, 0, "--", &lv_font_montserrat_14, muted);
    for (auto* object : {events_title_, events_source_}) {
        lv_obj_set_size(object, event_text_width, LV_SIZE_CONTENT);
        lv_label_set_long_mode(object, LV_LABEL_LONG_MODE_WRAP);
    }
}

void Overview::navigate(lv_event_t* event) {
    auto& overview = *static_cast<Overview*>(lv_event_get_user_data(event));
    const auto match = std::find(overview.nav_.begin(), overview.nav_.end(), lv_event_get_target_obj(event));
    if (match != overview.nav_.end()) {
        overview.select(static_cast<View>(match - overview.nav_.begin()));
    }
}

void Overview::device_action(lv_event_t* event) {
    auto& ui = *static_cast<Overview*>(lv_event_get_user_data(event));
    const auto* clicked = lv_event_get_target_obj(event);
    if (!ui.device_page_) {
        ui.sync_system_page(false);
        ui.device_page_ = rectangle(ui.root_, 0, 45, display_width, 275, background);
        auto* page = ui.device_page_;
        auto* back = ui.button(page, margin, 5, 96, 40, device_action);
        lv_obj_center(label(back, 0, 0, "< Back"));
        label(page, 122, 13, "Device", &lv_font_montserrat_20);
        lv_obj_align(label(page, 0, 0, ui.device_.internal_heap_bytes ? "ESP32" : "Simulator",
                           &lv_font_montserrat_14, muted), LV_ALIGN_TOP_RIGHT, -margin, 17);
        auto* link = panel(page, margin, 54, 456, 68);
        ui.device_scope_ = label(link, 12, 9, "", &lv_font_montserrat_20);
        truncate(ui.device_scope_, 290);
        ui.device_health_ = label(link, 0, 0, "", &lv_font_montserrat_20);
        lv_obj_align(ui.device_health_, LV_ALIGN_TOP_RIGHT, -12, 9);
        ui.device_link_ = label(link, 12, 41, "", &lv_font_montserrat_14, muted);
        label(page, margin, 134, "Version", &lv_font_montserrat_14, muted);
        label(page, margin, 156, terminal_version, &lv_font_montserrat_20);
        label(page, 166, 134, "Uptime", &lv_font_montserrat_14, muted);
        ui.device_uptime_ = label(page, 166, 156, "", &lv_font_montserrat_20);
        label(page, 320, 134, ui.device_.internal_heap_bytes ? "Internal heap free" : "LVGL pool free",
              &lv_font_montserrat_14, muted);
        ui.device_memory_ = label(page, 320, 156, "", &lv_font_montserrat_20);
        ui.device_note_ = label(page, margin, 193, "", &lv_font_montserrat_14, muted);
        ui.quiet_label_ = label(ui.button(page, margin, 223, 180, 44, device_action), 0, 0, "");
        ui.brightness_label_ = label(ui.button(page, 200, 223, 268, 44, device_action), 0, 0, "");
        lv_obj_center(ui.quiet_label_);
        lv_obj_center(ui.brightness_label_);
        if (ui.input_group_) lv_group_focus_obj(back);
    } else if (clicked == lv_obj_get_parent(ui.quiet_label_)) {
        ui.settings_.toggle_quiet();
        lv_label_set_text_static(ui.brand_, ui.settings_.quiet() ? "Quiet" : "OpsGlyph");
    } else if (clicked == lv_obj_get_parent(ui.brightness_label_)) {
        ui.settings_.cycle_brightness();
    } else {
        if (ui.input_group_) lv_group_focus_obj(ui.device_button_);
        lv_obj_delete(ui.device_page_);
        ui.device_page_ = nullptr;
    }
    ui.show_selected();
}

void Overview::update_device(DeviceStatus status) {
    device_ = status;
    if (device_page_) show_device();
}

void Overview::show_device() {
    const auto* project = focused_project_ ? &snapshot_.projects[*focused_project_] : nullptr;
    const auto tone = project ? project_tone(*project, delivery_) : system_status(snapshot_, delivery_);
    lv_label_set_text(device_scope_, project ? project->name.data() : "System health");
    lv_label_set_text_static(device_health_, tone.label);
    lv_obj_set_style_text_color(device_health_, lv_color_hex(tone.color), 0);
    const char* message = "Check the connection and the service.";
    if (delivery_.local_replay) {
        message = "Local demo. No network checks.";
    } else if (delivery_.online) {
        message = "Service reachable. Check source status in Overview.";
    } else {
        switch (device_.issue) {
            case LinkIssue::unconfigured: message = "No configuration. Set up this device over USB."; break;
            case LinkIssue::starting: message = "Connecting to the service..."; break;
            case LinkIssue::worker: message = "Network task failed to start. Check memory."; break;
            case LinkIssue::wifi: message = "Wi-Fi unavailable. Check network settings."; break;
            case LinkIssue::clock: message = "Clock not synchronized. Check time service."; break;
            case LinkIssue::body: message = "Snapshot incomplete or too large."; break;
            case LinkIssue::response: message = "Snapshot rejected. Check server compatibility."; break;
            case LinkIssue::transport: message = "Request failed. Check service, pairing and TLS."; break;
            case LinkIssue::none: break;
        }
    }
    lv_label_set_text_static(device_link_, message);
    const auto seconds = device_.uptime_s;
    if (seconds < 86'400) {
        lv_label_set_text_fmt(device_uptime_, "%uh %02um %02us", static_cast<unsigned>(seconds / 3600),
                              static_cast<unsigned>(seconds / 60 % 60), static_cast<unsigned>(seconds % 60));
    } else {
        lv_label_set_text_fmt(device_uptime_, "%llud %02uh %02um", static_cast<unsigned long long>(seconds / 86'400),
                              static_cast<unsigned>(seconds / 3600 % 24), static_cast<unsigned>(seconds / 60 % 60));
    }
    if (device_.internal_heap_bytes) {
        lv_label_set_text_fmt(device_memory_, "%u KiB", static_cast<unsigned>(*device_.internal_heap_bytes / 1024));
    } else {
        lv_mem_monitor_t pool{};
        lv_mem_monitor(&pool);
        lv_label_set_text_fmt(device_memory_, "%u KiB", static_cast<unsigned>(pool.free_size / 1024));
    }
    lv_label_set_text_static(device_note_, device_.save_failed ? "Could not save. Settings apply until restart." :
                             device_.internal_heap_bytes ? "Quiet halves the backlight. Alerts stay on screen." :
                                                           "Preview only. This simulator has no backlight.");
    lv_obj_set_style_text_color(device_note_, lv_color_hex(device_.save_failed ? attention : muted), 0);
    lv_label_set_text_static(quiet_label_, settings_.quiet() ? "Quiet on" : "Quiet off");
    lv_obj_set_style_text_color(quiet_label_, lv_color_hex(settings_.quiet() ? activity : text), 0);
    constexpr std::array levels{"Brightness: Low", "Brightness: Medium", "Brightness: High"};
    lv_label_set_text_static(brightness_label_, levels[settings_.level()]);
}

void Overview::select(View view) {
    selected_ = view;
    project_selector_open_ = false;
    for (std::size_t index = 0; index < nav_.size(); ++index) {
        const auto active = index == static_cast<std::size_t>(view);
        lv_obj_set_style_bg_color(nav_[index], lv_color_hex(active ? raised_surface : background), 0);
        lv_obj_set_style_border_width(nav_[index], active ? 2 : 1, 0);
        lv_obj_set_style_border_color(nav_[index], lv_color_hex(active ? activity : border), 0);
    }
    show_selected();
}

void Overview::sync_system_page(bool visible) {
    // Keep enough LVGL pool space for drawing by allocating only the active System page.
    if (system_page_ && (!visible || system_page_view_ != selected_)) {
        lv_obj_delete(system_page_);
        system_page_ = nullptr;
    }
    if (!visible || system_page_) return;
    system_page_view_ = selected_;
    system_page_ = rectangle(root_, 0, 45, display_width, 218, background);
    switch (selected_) {
        case View::overview:
            home_layout_.reset();
            create_home(system_page_);
            break;
        case View::infra:
            infra_shows_http_ = false;
            create_infra(system_page_);
            break;
        case View::delivery:
            create_delivery(system_page_);
            break;
        case View::events:
            create_events(system_page_);
            if (input_group_) lv_group_add_obj(input_group_, lv_obj_get_parent(events_title_));
            break;
    }
}

View Overview::selected() const {
    return selected_;
}

void Overview::arrange_home(const HomeLayout& layout) {
    if (home_layout_ && home_layout_->blocks == layout.blocks && home_layout_->count == layout.count) {
        return;
    }
    home_layout_ = layout;
    const bool three_rows = layout.count > 4;
    const int height = three_rows ? 45 : row_height;
    for (auto* card : cards_) {
        lv_obj_set_hidden(card, true);
    }
    for (std::size_t index = 0; index < layout.count; ++index) {
        auto* card = cards_[static_cast<std::size_t>(layout.blocks[index])];
        const int x = margin + static_cast<int>(index % 2) * (card_width + margin);
        const int y = 63 + static_cast<int>(index / 2) * (height + 8);
        lv_obj_set_pos(card, x, y);
        lv_obj_set_height(card, height);
        lv_obj_set_style_pad_top(card, three_rows ? 0 : 12, 0);
        lv_obj_set_hidden(card, false);
    }
}

void Overview::show(const Snapshot& snapshot) {
    DeliveryStatus replay;
    replay.online = false;
    replay.local_replay = true;
    show(snapshot, replay);
}

void Overview::show(const Snapshot& snapshot, DeliveryStatus delivery) {
    const bool demo = snapshot.mode == Mode::demo;
    lv_label_set_text_static(mode_, !delivery.has_snapshot ? "--" : demo ? "DEMO" : "LIVE");
    lv_obj_set_style_text_color(mode_, lv_color_hex(delivery.has_snapshot && demo ? attention : muted), 0);

    const bool project_identity_boundary = snapshot.generation != snapshot_.generation ||
                                           snapshot.projects_available != snapshot_.projects_available ||
                                           snapshot.projects_revision != snapshot_.projects_revision ||
                                           snapshot.project_count != snapshot_.project_count ||
                                           (focused_project_ && snapshot.projects[*focused_project_].id !=
                                                                    snapshot_.projects[*focused_project_].id);
    bool retained_focus = false;
    if (project_identity_boundary) {
        std::optional<std::size_t> next_focus;
        if (focused_project_ && snapshot_.projects[*focused_project_].id.front()) {
            const std::string_view focused_id(snapshot_.projects[*focused_project_].id.data());
            for (std::size_t index = 0; index < snapshot.project_count; ++index) {
                if (focused_id == snapshot.projects[index].id.data()) {
                    next_focus = index;
                    break;
                }
            }
        }
        focused_project_ = next_focus;
        retained_focus = next_focus.has_value();
        project_selector_open_ = false;
        if (!retained_focus) system_view_selected_ = false;
    }
    // The custom strip has no child widgets to invalidate when its data changes.
    if (focused_project_ && selected_ == View::infra) {
        const auto& before = snapshot_.projects[*focused_project_].details.http;
        const auto& after = snapshot.projects[*focused_project_].details.http;
        if (project_identity_boundary || before.attempts != after.attempts ||
            current_project_data(delivery_, before.source.valid_for_s) !=
                current_project_data(delivery, after.source.valid_for_s)) {
            lv_obj_invalidate(project_rows_[0].button);
        }
    }
    snapshot_ = snapshot;
    delivery_ = delivery;
    if (!delivery.has_snapshot) {
        lv_label_set_text_static(connection_, "Offline  /  No snapshot");
    }
    if (project_identity_boundary && !retained_focus) {
        select(View::overview);
        return;
    }
    show_selected();
}

void Overview::show_selected() {
    const bool can_show_projects = snapshot_.projects_available;
    const bool focused = focused_project_.has_value();
    const bool home = can_show_projects && !focused && !system_view_selected_;
    const bool selector = focused && project_selector_open_;
    const bool project_visible = focused && !selector;
    const bool projects_visible = home || selector || project_visible;
    const bool system_visible = !can_show_projects || system_view_selected_;
    if (delivery_.local_replay) {
        lv_label_set_text_static(connection_, "Local replay");
    } else if (delivery_.has_snapshot) {
        const char* link = delivery_.online ? "Online" : "Offline";
        const bool project_age = device_page_ ? focused : projects_visible;
        const bool stale = !project_age && delivery_.stale;
        const char* data = !delivery_.online ? "Cache" : stale ? "Stale" : "Age";
        const auto age = project_age ? delivery_.project_age_seconds : delivery_.age_seconds;
        if (project_age && age >= unknown_project_age_s) {
            lv_label_set_text_fmt(connection_, "%s  /  Unknown age", link);
        } else {
            lv_label_set_text_fmt(connection_, "%s  /  %s %llus", link, data, static_cast<unsigned long long>(age));
        }
    }
    const bool header_back = !device_page_ && system_visible && can_show_projects;
    lv_obj_set_x(connection_, header_back ? 217 : 120);
    lv_obj_set_width(connection_, header_back ? 161 : 258);
    if (device_page_) {
        for (auto* object : {scope_button_, project_selector_button_, project_context_, project_list_}) {
            lv_obj_set_hidden(object, true);
        }
        for (auto* item : nav_) lv_obj_set_hidden(item, true);
        show_device();
        return;
    }
    lv_obj_set_hidden(scope_button_, home || !can_show_projects);
    lv_label_set_text_static(scope_label_, "< Projects");
    lv_obj_set_pos(scope_button_, system_visible ? 119 : margin, system_visible ? 2 : 47);
    lv_obj_set_hidden(project_selector_button_, !focused);
    if (focused) {
        lv_label_set_text(project_selector_label_, snapshot_.projects[*focused_project_].name.data());
        const auto tone = project_tone(snapshot_.projects[*focused_project_], delivery_);
        lv_label_set_text_static(project_context_, tone.label);
        lv_obj_set_style_text_color(project_context_, lv_color_hex(tone.color), 0);
    }
    lv_obj_set_pos(project_list_, 0, home ? 45 : 91);
    lv_obj_set_height(project_list_, home ? 218 : 172);
    if (home || selector) lv_obj_set_y(project_footer_, home ? 196 : 148);
    lv_obj_set_hidden(project_list_, !(home || selector || project_visible));
    lv_obj_set_hidden(project_context_, !(home || selector || project_visible));
    lv_obj_set_pos(project_context_, focused ? 374 : 256, focused ? 60 : 57);
    lv_obj_set_width(project_context_, focused ? 94 : 212);
    lv_obj_set_hidden(system_entry_, !home);
    for (auto* item : nav_) lv_obj_set_hidden(item, home || selector);
    sync_system_page(system_visible);
    if (home || selector) {
        show_projects();
        return;
    }
    if (project_visible) {
        show_project_screen();
        return;
    }
    switch (selected_) {
        case View::overview:
            arrange_home(snapshot_.home);
            show_home(snapshot_, delivery_);
            break;
        case View::infra:
            show_infra(snapshot_);
            break;
        case View::delivery:
            show_delivery(snapshot_);
            break;
        case View::events:
            show_events(snapshot_);
            break;
    }
}

void Overview::show_home(const Snapshot& snapshot, DeliveryStatus delivery) {
    const bool current = current_snapshot(delivery);
    const auto status = system_status(snapshot, delivery);
    lv_label_set_text_static(health_, status.label);
    lv_label_set_text_static(glyph_mark_, status.mark);
    lv_obj_set_style_text_color(glyph_mark_, lv_color_hex(status.color), 0);
    lv_obj_set_style_text_color(health_, lv_color_hex(status.color), 0);
    lv_obj_set_style_border_color(indicator_, lv_color_hex(status.color), 0);
    lv_obj_set_style_line_color(glyph_, lv_color_hex(status.color), 0);
    lv_label_set_text(signal_, signal_text(snapshot, delivery));

    lv_label_set_text_static(sources_label_, !delivery.has_snapshot || current ? "Fresh sources" : "Last fresh count");
    if (delivery.has_snapshot) {
        lv_label_set_text_fmt(sources_, "%u / %u", static_cast<unsigned>(snapshot.fresh_targets),
                              static_cast<unsigned>(snapshot.total_targets));
    } else {
        lv_label_set_text_static(sources_, "--");
    }

    const bool http_current = current && snapshot.http.current();
    lv_label_set_text_static(latency_label_, (!http_current && (snapshot.latency_ms || snapshot.history_count))
                                                ? "Last HTTP latency" : "HTTP latency");
    if (snapshot.latency_ms) {
        const auto ms = static_cast<unsigned>(*snapshot.latency_ms);
        if (ms < 1000) {
            lv_label_set_text_fmt(latency_, "%u ms", ms);
        } else {
            lv_label_set_text_fmt(latency_, "%u.%u s", ms / 1000, (ms % 1000) / 100);
        }
    } else {
        lv_label_set_text_static(latency_, "--");
    }

    const auto count = std::min(snapshot.history_count, trend_points_.size());
    lv_obj_set_hidden(trend_, count < 2);
    if (count > 1) {
        lv_obj_set_style_line_color(trend_, lv_color_hex(http_current ? activity : muted), 0);
        const auto end = snapshot.latency_history.begin() + static_cast<std::ptrdiff_t>(count);
        const auto [low, high] = std::minmax_element(snapshot.latency_history.begin(), end);
        const auto range = std::max<unsigned>(20, *high - *low);
        for (std::size_t index = 0; index < count; ++index) {
            trend_points_[index].x = static_cast<lv_value_precise_t>(86 * index / (count - 1));
            const auto offset = static_cast<unsigned>(snapshot.latency_history[index] - *low);
            trend_points_[index].y = static_cast<lv_value_precise_t>(31 - 28 * offset / range);
        }
        lv_line_set_points(trend_, trend_points_.data(), static_cast<std::uint32_t>(count));
    }

    lv_label_set_text_static(incident_label_, !delivery.has_snapshot || current ? "Reported incidents" : "Last incident count");
    if (delivery.has_snapshot) {
        lv_label_set_text_fmt(incident_count_, "%u", static_cast<unsigned>(snapshot.open_incidents));
    } else {
        lv_label_set_text_static(incident_count_, "--");
    }
    lv_obj_set_style_text_color(incident_count_, lv_color_hex(current && snapshot.incident_current ? incident : text), 0);

    const bool ci_current = current && snapshot.delivery.current();
    lv_label_set_text(home_workflow_, pulse_workflow(snapshot, delivery));
    lv_obj_set_style_text_color(home_workflow_, lv_color_hex(ci_current ? activity : muted), 0);
}

void Overview::show_infra(const Snapshot& snapshot) {
    const bool show_http = !snapshot.has_host && snapshot.has_http;
    const bool has_metrics = snapshot.has_host || show_http;
    lv_obj_set_hidden(lv_obj_get_parent(infra_values_[0]), !has_metrics);
    lv_obj_set_hidden(lv_obj_get_parent(infra_values_[1]), !has_metrics);
    lv_obj_set_hidden(lv_obj_get_parent(infra_values_[2]), !snapshot.has_host);
    lv_obj_set_hidden(infra_footer_, !has_metrics);
    lv_obj_set_hidden(uptime_, !snapshot.has_host);
    if (show_http != infra_shows_http_) {
        // Both views share the same LVGL objects and draw memory.
        infra_shows_http_ = show_http;
        lv_obj_set_width(lv_obj_get_parent(infra_values_[0]), show_http ? card_width : 142);
        auto* second = lv_obj_get_parent(infra_values_[1]);
        lv_obj_set_x(second, margin + (show_http ? card_width + margin : 152));
        lv_obj_set_width(second, show_http ? card_width : 142);
        lv_label_set_text_static(infra_metric_labels_[0], show_http ? "HTTP check" : "CPU");
        lv_label_set_text_static(infra_metric_labels_[1], show_http ? "Latency" : "RAM");
        lv_obj_set_style_text_font(infra_values_[0], show_http ? &lv_font_montserrat_20 : &lv_font_montserrat_28, 0);
    }
    if (show_http) {
        lv_label_set_text(infra_name_, snapshot.http_name.front() ? snapshot.http_name.data() : "HTTP source");
        lv_label_set_text_static(infra_state_, source_status(snapshot.http, delivery_));
        const bool fresh = current_snapshot(delivery_) && snapshot.http.freshness == Freshness::fresh;
        const bool current = fresh && snapshot.http.current();
        const char* status = "Unknown";
        if (const auto* reason = http_reason(snapshot.http_reason, snapshot.http.health); fresh && reason) {
            status = reason;
        } else if (current) {
            status = snapshot.http.health == Health::ok ? "Responding" : "Check failed";
        }
        lv_label_set_text_static(infra_values_[0], status);
        if (current && snapshot.latency_ms) {
            lv_label_set_text_fmt(infra_values_[1], "%u ms", static_cast<unsigned>(*snapshot.latency_ms));
        } else {
            lv_label_set_text_static(infra_values_[1], "--");
        }
        if (snapshot.http_last_success_utc.front()) {
            lv_label_set_text_fmt(infra_footer_, "Last HTTP success %s UTC", snapshot.http_last_success_utc.data());
        } else {
            lv_label_set_text_static(infra_footer_, "No successful HTTP check reported");
        }
        return;
    }
    lv_label_set_text_static(infra_footer_, "Uptime");
    lv_label_set_text(infra_name_, snapshot.has_host ? snapshot.host_name.data() :
                      delivery_.has_snapshot ? "No host source" : "Waiting for first snapshot");
    lv_label_set_text_static(infra_state_, snapshot.has_host ? source_status(snapshot.host, delivery_) : "");
    if (!snapshot.has_host) return;
    set_percent(infra_values_[0], snapshot.host_cpu_pct);
    set_percent(infra_values_[1], snapshot.host_ram_pct);
    set_percent(infra_values_[2], snapshot.host_disk_pct);
    if (!snapshot.host_uptime_s) {
        lv_label_set_text_static(uptime_, "--");
        return;
    }
    const auto seconds = static_cast<unsigned long long>(*snapshot.host_uptime_s);
    lv_label_set_text_fmt(uptime_, "%llud %02lluh %02llum", seconds / 86400, (seconds / 3600) % 24,
                          (seconds / 60) % 60);
}

void Overview::show_delivery(const Snapshot& snapshot) {
    const char* source = snapshot.has_delivery_target ? snapshot.delivery_name.data() :
                         delivery_.has_snapshot ? "No GitHub Actions source" : "Waiting for first snapshot";
    lv_label_set_text(delivery_empty_, source);
    lv_label_set_text_static(delivery_state_, snapshot.has_delivery_target ? source_status(snapshot.delivery, delivery_) : "");
    lv_obj_set_hidden(delivery_details_, !snapshot.has_delivery_target);
    if (!snapshot.has_delivery_target) {
        lv_label_set_text_static(workflow_updated_, "");
        return;
    }
    const bool verified = current_snapshot(delivery_);
    const bool current = verified && (snapshot.github_collection == CollectionStatus::legacy
        ? snapshot.delivery.current()
        : snapshot.github_collection == CollectionStatus::current && snapshot.delivery.freshness == Freshness::fresh);
    const auto* collection = verified ? github_collection_message(snapshot.github_collection) : nullptr;
    const std::string_view result(workflow_result(snapshot));
    if (snapshot.workflow_updated_utc[0] != '\0') {
        lv_label_set_text_fmt(workflow_updated_, "Updated %s UTC", snapshot.workflow_updated_utc.data());
    } else {
        lv_label_set_text_static(workflow_updated_, "");
    }
    if (collection) {
        lv_label_set_text_static(workflow_state_, collection);
    } else if (!current) {
        if (snapshot.has_workflow) {
            // A former in-progress run does not establish current activity.
            lv_label_set_text_fmt(workflow_state_, "Last seen: %s", result == "Working" ? "in progress" : result.data());
        } else {
            lv_label_set_text_static(workflow_state_, "No current result");
        }
    } else {
        lv_label_set_text(workflow_state_, result.data());
    }
    const auto color = !current || !snapshot.has_workflow ? muted : result == "Run failed" ? attention : activity;
    lv_obj_set_style_text_color(workflow_state_, lv_color_hex(color), 0);
    lv_label_set_text(workflow_branch_, snapshot.has_workflow ? snapshot.workflow_branch.data() : "--");
    set_duration(workflow_duration_, snapshot.workflow_duration_s);
}

void Overview::show_events(const Snapshot& snapshot) {
    const bool current = current_snapshot(delivery_);
    if (delivery_.has_snapshot) {
        const char* count = current ? "Reported: %u" : "Last count: %u";
        lv_label_set_text_fmt(events_count_, count, static_cast<unsigned>(snapshot.open_incidents));
    } else {
        lv_label_set_text_static(events_count_, "");
    }
    const bool confirmed = current && snapshot.incident_current;
    const bool critical = snapshot.incident_severity == Health::critical;
    const bool warning = snapshot.incident_severity == Health::warning;
    const char* severity = "";
    if (confirmed) {
        severity = critical ? "Current critical incident" : "Current warning";
    } else if (snapshot.open_incidents) {
        severity = critical ? "Earlier critical report" : warning ? "Earlier warning" : "Earlier report";
    }
    lv_label_set_text_static(events_severity_, severity);
    lv_obj_set_style_text_color(events_severity_, lv_color_hex(confirmed ? critical ? incident : attention : muted), 0);
    const bool show_http_success = !snapshot.open_incidents && snapshot.http_last_success_utc.front();
    if (snapshot.incident_opened_utc.front()) {
        lv_label_set_text_fmt(events_opened_, "Opened %s UTC", snapshot.incident_opened_utc.data());
    } else if (show_http_success) {
        lv_label_set_text_fmt(events_opened_, "Last HTTP success %s UTC", snapshot.http_last_success_utc.data());
    } else {
        lv_label_set_text_static(events_opened_, "");
    }
    const char* title = snapshot.incident_title.front() ? snapshot.incident_title.data()
                        : !delivery_.has_snapshot ? "Waiting for first snapshot"
                        : snapshot.open_incidents ? "Incident details unavailable"
                        : current ? "No reported incidents" : "No incidents in last snapshot";
    if (std::strcmp(lv_label_get_text(events_title_), title) != 0) {
        lv_point_t size{};
        lv_text_get_size(&size, title, &lv_font_montserrat_20, 0, 0, event_text_width, LV_TEXT_FLAG_NONE);
        lv_obj_set_style_text_font(events_title_, size.y <= 66 ? &lv_font_montserrat_20 : &lv_font_montserrat_14, 0);
        lv_label_set_text(events_title_, title);
        lv_obj_scroll_to_y(lv_obj_get_parent(events_title_), 0, LV_ANIM_OFF);
    }
    if (snapshot.open_incidents) {
        lv_label_set_text_fmt(events_source_, "Source: %s", snapshot.incident_source.front()
                              ? snapshot.incident_source.data() : "unknown");
    } else if (show_http_success && snapshot.http_name.front()) {
        lv_label_set_text_fmt(events_source_, "Source: %s", snapshot.http_name.data());
    } else {
        lv_label_set_text_static(events_source_, "");
    }
}

} // namespace opsglyph
