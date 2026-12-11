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

bool current_project_data(DeliveryStatus delivery, std::uint32_t valid_for_s) {
    return delivery.has_snapshot && (delivery.online || delivery.local_replay) &&
           delivery.project_age_seconds < valid_for_s;
}

bool has_project_details(const Snapshot& snapshot) {
    return snapshot.project_count != 0 &&
           std::all_of(snapshot.projects.begin(), snapshot.projects.begin() + snapshot.project_count,
                       [](const ProjectReading& project) { return project.details.available; });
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
    return details.missing ? "Details unavailable" : absent;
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

Overview::Overview(lv_obj_t* root, lv_group_t* input_group) : root_(root), input_group_(input_group) {
    lv_obj_remove_style_all(root);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(root, lv_color_hex(background), 0);

    label(root, margin, 11, "OpsGlyph", &lv_font_montserrat_20);
    connection_ = label(root, 134, 15, "No snapshot", &lv_font_montserrat_14, muted);
    truncate(connection_, 257);
    lv_obj_set_style_text_align(connection_, LV_TEXT_ALIGN_RIGHT, 0);
    auto* badge = panel(root, 403, 10, 65, 27);
    lv_obj_set_style_border_width(badge, 1, 0);
    lv_obj_set_style_border_color(badge, lv_color_hex(border), 0);
    mode_ = label(badge, 0, 0, "--", &lv_font_montserrat_14, muted);
    lv_obj_center(mode_);
    rectangle(root, margin, 43, 456, 1, border);

    constexpr std::array names{"Pulse", "Infra", "Delivery", "Events"};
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
    create_project_views(root, input_group);
    select(View::overview);
}

void Overview::create_project_views(lv_obj_t* root, lv_group_t* input_group) {
    auto add_button = [this, input_group](lv_obj_t* parent, int x, int y, int width, int height) {
        auto* button = lv_button_create(parent);
        lv_obj_set_pos(button, x, y);
        lv_obj_set_size(button, width, height);
        lv_obj_set_style_bg_color(button, lv_color_hex(surface), 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(raised_surface), LV_STATE_PRESSED);
        lv_obj_set_style_radius(button, 10, 0);
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_set_style_border_color(button, lv_color_hex(border), 0);
        lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_outline_color(button, lv_color_hex(activity), LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(button, open_project_view, LV_EVENT_CLICKED, this);
        if (input_group) lv_group_add_obj(input_group, button);
        return button;
    };

    scope_button_ = add_button(root, 119, 2, 92, 40);
    scope_label_ = label(scope_button_, 0, 0, "System");
    truncate(scope_label_, 78);
    lv_obj_set_style_text_align(scope_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(scope_label_);

    project_list_ = rectangle(root, 0, 45, display_width, 218, background);
    project_heading_ = label(project_list_, margin, 9, "Projects", &lv_font_montserrat_20);
    project_context_ = label(project_list_, 256, 12, "", &lv_font_montserrat_14, muted);
    truncate(project_context_, 212);
    lv_obj_set_style_text_align(project_context_, LV_TEXT_ALIGN_RIGHT, 0);
    project_footer_ = label(project_list_, margin, 196, "", &lv_font_montserrat_14, muted);
    truncate(project_footer_, 456);
    for (std::size_t index = 0; index < project_rows_.size(); ++index) {
        auto& row = project_rows_[index];
        row.button = add_button(project_list_, margin, 42 + static_cast<int>(index) * 55, 456, 48);
        row.glyph = lv_line_create(row.button);
        lv_obj_set_pos(row.glyph, 13, 12);
        lv_obj_set_style_line_width(row.glyph, 2, 0);
        lv_obj_set_style_line_rounded(row.glyph, true, 0);
        row.name = label(row.button, 53, 12, "", &lv_font_montserrat_20);
        truncate(row.name, 250);
        row.detail = label(row.button, 53, 30, "", &lv_font_montserrat_14, muted);
        row.health = label(row.button, 310, 12, "", &lv_font_montserrat_20);
        truncate(row.health, 126);
        row.time = label(row.button, 287, 31, "", &lv_font_montserrat_14, muted);
        truncate(row.time, 155);
        lv_obj_set_style_text_align(row.time, LV_TEXT_ALIGN_RIGHT, 0);
    }

    project_detail_ = panel(root, margin, 50, 456, 206);
    project_name_ = label(project_detail_, 14, 12, "", &lv_font_montserrat_20);
    truncate(project_name_, 428);
    project_health_ = label(project_detail_, 14, 44, "", &lv_font_montserrat_28);
    project_coverage_ = label(project_detail_, 14, 89, "", &lv_font_montserrat_14, muted);
    project_source_ = label(project_detail_, 14, 126, "");
    truncate(project_source_, 428);
    project_observed_ = label(project_detail_, 14, 158, "", &lv_font_montserrat_14, muted);
}

void Overview::open_project_view(lv_event_t* event) {
    auto& overview = *static_cast<Overview*>(lv_event_get_user_data(event));
    const auto* clicked = lv_event_get_target_obj(event);
    if (has_project_details(overview.snapshot_)) {
        if (clicked == overview.scope_button_) {
            if (overview.focused_project_) {
                overview.focused_project_.reset();
            } else {
                overview.system_view_selected_ = !overview.system_view_selected_;
            }
        } else {
            for (const auto& row : overview.project_rows_) {
                if (clicked == row.button && row.project_index < overview.snapshot_.project_count) {
                    overview.focused_project_ = row.project_index;
                    break;
                }
            }
        }
        overview.show_selected();
        return;
    }
    if (clicked == overview.scope_button_) {
        if (overview.focused_project_) {
            overview.focused_project_.reset();
        } else if (overview.snapshot_.project_count == 1) {
            overview.focused_project_ = 0;
        } else {
            overview.project_list_selected_ = !overview.project_list_selected_;
        }
    } else {
        for (std::size_t index = 0; index < overview.snapshot_.project_count; ++index) {
            if (clicked == overview.project_rows_[index].button) {
                overview.focused_project_ = index;
                break;
            }
        }
    }
    overview.show_selected();
}

void Overview::show_projects() {
    const bool current = delivery_.has_snapshot && (delivery_.online || delivery_.local_replay);
    const auto source_current = [this, current](const ProjectReading& project) {
        return current && delivery_.project_age_seconds < project.valid_for_s;
    };
    if (focused_project_) {
        const auto& project = snapshot_.projects[*focused_project_];
        const auto tone = project_tone(project, delivery_);
        lv_label_set_text(project_name_, project.name.data());
        lv_label_set_text_static(project_health_, tone.label);
        lv_obj_set_style_text_color(project_health_, lv_color_hex(tone.color), 0);
        const bool current_coverage = current &&
            (project.verified_required == 0 || delivery_.project_age_seconds < project.coverage_for_s);
        lv_label_set_text_fmt(project_coverage_, current_coverage ? "Required verified  %u / %u   |   Assigned  %u"
                                                                 : "Last required coverage  %u / %u   |   Assigned  %u",
                              static_cast<unsigned>(project.verified_required), static_cast<unsigned>(project.required),
                              static_cast<unsigned>(project.total));
        if (project.source[0] != '\0') {
            const bool current_signal = source_current(project) ||
                (current && project.valid_for_s == 0 && current_coverage);
            lv_label_set_text_fmt(project_source_, current_signal ? "Signal source: %s" : "Last reported source: %s",
                                  project.source.data());
        } else {
            const char* message = current && project.required == 0 ? "No required sources" :
                source_current(project) && project.health == Health::ok ? "No active signals" :
                "Current status unavailable";
            lv_label_set_text_static(project_source_, message);
        }
        if (project.observed_utc[0] != '\0') {
            lv_label_set_text_fmt(project_observed_, "Last observation %s UTC", project.observed_utc.data());
        } else {
            lv_label_set_text_static(project_observed_, "");
        }
        return;
    }
    lv_label_set_text_static(project_heading_, "Projects");
    lv_label_set_text_static(project_context_, "");
    lv_label_set_text_static(project_footer_, "");
    for (std::size_t index = 0; index < project_rows_.size(); ++index) {
        const auto& row = project_rows_[index];
        const bool available = index < snapshot_.project_count;
        lv_obj_set_hidden(row.button, !available);
        if (!available) continue;
        const auto& project = snapshot_.projects[index];
        const auto tone = project_tone(project, delivery_);
        lv_obj_set_y(row.button, 42 + static_cast<int>(index) * 55);
        lv_obj_set_height(row.button, 48);
        lv_obj_set_clickable(row.button, true);
        lv_obj_remove_state(row.button, LV_STATE_DISABLED);
        lv_obj_set_y(row.glyph, 12);
        lv_obj_set_pos(row.name, 53, 12);
        lv_obj_set_style_text_font(row.name, &lv_font_montserrat_20, 0);
        truncate(row.name, 250);
        lv_label_set_text_static(row.detail, "");
        lv_label_set_text_static(row.time, "");
        lv_obj_set_pos(row.health, 310, 12);
        lv_obj_set_style_text_font(row.health, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_align(row.health, LV_TEXT_ALIGN_LEFT, 0);
        truncate(row.health, 126);
        set_project_glyph(row.glyph, project.glyph);
        lv_obj_set_style_line_color(row.glyph, lv_color_hex(tone.color), 0);
        lv_label_set_text(row.name, project.name.data());
        lv_label_set_text_static(row.health, tone.label);
        lv_obj_set_style_text_color(row.health, lv_color_hex(tone.color), 0);
    }
}

void Overview::show_project_screen() {
    std::size_t count = 0;
    int next_y = 40;
    lv_label_set_text_static(project_context_, "");
    lv_label_set_text_static(project_footer_, "");
    const auto add_row = [&](const char* name, const char* detail, const char* result, std::uint32_t color,
                             ProjectGlyph glyph, bool hero = false, std::size_t index = max_projects,
                             const char* time = "") {
        if (count == project_rows_.size()) return;
        auto& row = project_rows_[count++];
        const auto height = hero ? 76 : 52;
        row.project_index = index;
        lv_obj_set_hidden(row.button, false);
        lv_obj_set_y(row.button, next_y);
        lv_obj_set_height(row.button, height);
        next_y += height + 8;
        lv_obj_set_clickable(row.button, index != max_projects);
        if (index == max_projects) lv_obj_add_state(row.button, LV_STATE_DISABLED);
        else lv_obj_remove_state(row.button, LV_STATE_DISABLED);
        lv_obj_set_y(row.glyph, hero ? 28 : 15);
        set_project_glyph(row.glyph, glyph);
        lv_obj_set_style_line_color(row.glyph, lv_color_hex(color), 0);

        lv_obj_set_pos(row.name, 53, hero ? 8 : 5);
        lv_obj_set_style_text_font(row.name, hero ? &lv_font_montserrat_14 : &lv_font_montserrat_20, 0);
        truncate(row.name, hero ? 184 : 231);
        lv_label_set_text(row.name, name);

        lv_obj_set_pos(row.detail, hero ? 235 : 53, hero ? 8 : 31);
        lv_obj_set_style_text_align(row.detail, hero ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        truncate(row.detail, hero ? 207 : 233);
        lv_label_set_text(row.detail, detail);

        lv_obj_set_pos(row.health, hero ? 53 : 287, hero ? 29 : *time ? 7 : 18);
        lv_obj_set_style_text_font(row.health, hero ? &lv_font_montserrat_28 : &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(row.health, hero ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(row.health, lv_color_hex(color), 0);
        truncate(row.health, hero ? 388 : 155);
        lv_label_set_text(row.health, result);
        lv_label_set_text(row.time, time);
    };

    const auto set_success = [&](const ProjectHttp& http) {
        if (http.last_success_utc.front()) {
            lv_label_set_text_fmt(project_footer_, "Last HTTP success %s UTC", http.last_success_utc.data());
        }
    };
    const auto coverage = [&](const ProjectReading& project, char* output, std::size_t size) {
        const auto& details = project.details;
        if (current_project_data(delivery_, details.fresh_for_s)) {
            std::snprintf(output, size, "%u / %u sources fresh", static_cast<unsigned>(details.fresh),
                          static_cast<unsigned>(project.total));
        } else {
            std::snprintf(output, size, "%s", project.total ? "Sources unverified" : "No sources assigned");
        }
    };
    const auto add_http = [&](const ProjectReading& project, bool hero) {
        const auto& http = project.details.http;
        if (!http.source.present()) {
            add_row(project.name.data(), "", missing_source(project.details, "No HTTP check"), muted, project.glyph, hero);
            return;
        }
        const bool current = current_project_data(delivery_, http.source.valid_for_s) && http.health != Health::unknown;
        const bool responding = current && http.health == Health::ok;
        const auto color = responding ? healthy : !current ? muted
                           : http.health == Health::critical ? incident : attention;
        char status[32] = "Unknown";
        char last_success[40] = "";
        if (http.last_success_utc.front()) {
            std::snprintf(last_success, sizeof(last_success), "Last success %s UTC", http.last_success_utc.data() + 5);
        }
        if (current && responding && http.status && http.latency_ms && !hero) {
            std::snprintf(status, sizeof(status), "%u / %u ms", static_cast<unsigned>(*http.status),
                          static_cast<unsigned>(*http.latency_ms));
        } else if (current && http.status) {
            std::snprintf(status, sizeof(status), "HTTP %u", static_cast<unsigned>(*http.status));
        } else if (current) {
            std::snprintf(status, sizeof(status), "%s", responding ? "Responding" : "Check failed");
        }
        if (hero) {
            add_row(http.source.name.data(), status, !current ? "Unknown" : responding ? "Responding" : "Check failed",
                    color, project.glyph, true);
            char latency[16] = "--";
            if (responding && http.latency_ms) {
                std::snprintf(latency, sizeof(latency), "%u ms", static_cast<unsigned>(*http.latency_ms));
            }
            add_row("Latency", "", latency, responding ? text : muted, project.glyph);
            set_success(http);
        } else {
            add_row(focused_project_ ? http.source.name.data() : project.name.data(),
                    last_success, status, color, project.glyph);
        }
    };
    const auto add_host = [&](const ProjectReading& project, bool hero) {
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
        add_row(hero || focused_project_ ? host.source.name.data() : project.name.data(), hero ? "" : metrics,
                state, color, project.glyph, hero);
        if (hero) lv_label_set_text(project_footer_, metrics);
    };
    const auto add_delivery = [&](const ProjectReading& project, bool hero) {
        const auto& delivery = project.details.delivery;
        if (!delivery.source.present()) {
            add_row(project.name.data(), "", missing_source(project.details, "No GitHub source"),
                    muted, project.glyph, hero);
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
        const auto* branch = delivery.branch.data();
        if (hero || focused_project_) {
            add_row(delivery.source.name.data(), branch, status, color, project.glyph, hero);
            if (hero && delivery.updated_utc.front()) {
                lv_label_set_text_fmt(project_footer_, "Updated %s UTC", delivery.updated_utc.data());
            }
        } else {
            char source[104]{};
            char updated[24]{};
            std::snprintf(source, sizeof(source), "%s%s%s", delivery.source.name.data(), *branch ? " / " : "", branch);
            if (delivery.updated_utc.front()) {
                std::snprintf(updated, sizeof(updated), "%s UTC", delivery.updated_utc.data() + 5);
            }
            add_row(project.name.data(), source, status, color, project.glyph, false, max_projects, updated);
        }
    };

    const auto& project = snapshot_.projects[focused_project_.value_or(0)];
    const auto single = snapshot_.project_count == 1;
    std::array<std::size_t, max_projects> ordered{};
    for (std::size_t index = 0; index < snapshot_.project_count; ++index) ordered[index] = index;
    const auto priority = [&](std::size_t index) {
        const auto& item = snapshot_.projects[index];
        if (selected_ == View::events) {
            if (current_project_data(delivery_, item.details.incident.source.valid_for_s)) return 3;
            return item.details.open_incidents ? 1 : 0;
        }
        if (selected_ == View::delivery) {
            const auto& delivery = item.details.delivery;
            if (!delivery.source.present()) return 0;
            if (delivery.collection == CollectionStatus::current &&
                current_project_data(delivery_, delivery.source.valid_for_s)) {
                if (run_color(delivery.result) == attention) return 4;
                if (run_color(delivery.result) == activity) return 3;
                return 2;
            }
            return 1;
        }
        switch (project_tone(item, delivery_).color) {
            case incident: return 3;
            case attention: return 2;
            case unknown: return 1;
            default: return 0;
        }
    };
    const auto end = ordered.begin() + snapshot_.project_count;
    std::sort(ordered.begin(), end, [&](std::size_t first, std::size_t second) {
        const auto rank_first = priority(first);
        const auto rank_second = priority(second);
        return rank_first == rank_second ? first < second : rank_first > rank_second;
    });

    if (focused_project_) {
        lv_label_set_text_static(project_heading_, "Project sources");
        lv_label_set_text(project_context_, project.name.data());
        if (project.details.http.source.present()) add_http(project, false);
        if (project.details.host.source.present()) add_host(project, false);
        if (project.details.delivery.source.present()) add_delivery(project, false);
        if (!count) {
            add_row(project.name.data(), "", missing_source(project.details, "No sources assigned"), muted, project.glyph);
        } else if (count < project.total) {
            lv_label_set_text_fmt(project_context_, "%u / %u sources shown", static_cast<unsigned>(count),
                                  static_cast<unsigned>(project.total));
        } else if (count < project_rows_.size()) {
            set_success(project.details.http);
        }
    } else {
        switch (selected_) {
            case View::overview:
                lv_label_set_text_static(project_heading_, single ? "Project health" : "Projects");
                if (single) {
                    char source_count[40]{};
                    coverage(project, source_count, sizeof(source_count));
                    const auto tone = project_tone(project, delivery_);
                    add_row(project.name.data(), source_count, tone.label, tone.color, project.glyph, true);
                    add_row("Project details", project.source.front() ? project.source.data() : "",
                            tone.color == healthy ? "No active signals" : "Open", activity, project.glyph, false, 0);
                } else {
                    unsigned needs_attention = 0;
                    for (auto item = ordered.begin(); item != end; ++item) {
                        const auto& reading = snapshot_.projects[*item];
                        const auto tone = project_tone(reading, delivery_);
                        const auto signal = tone.color == incident || tone.color == attention;
                        if (signal) ++needs_attention;
                        char detail[96]{};
                        if (signal && current_project_data(delivery_, reading.details.incident.source.valid_for_s)) {
                            std::snprintf(detail, sizeof(detail), "%s", incident_cause(reading.details.incident));
                        } else if (signal && reading.source.front()) {
                            std::snprintf(detail, sizeof(detail), "%s", reading.source.data());
                        } else {
                            coverage(reading, detail, sizeof(detail));
                        }
                        add_row(reading.name.data(), detail, tone.label, tone.color, reading.glyph, false, *item);
                    }
                    if (needs_attention) lv_label_set_text_fmt(project_context_, "%u needs attention", needs_attention);
                }
                break;
            case View::infra:
                lv_label_set_text_static(project_heading_, single && !project.details.http.source.present() &&
                                          project.details.host.source.present() ? "Host metrics" : "HTTP checks");
                for (auto item = ordered.begin(); item != end; ++item) {
                    const auto& reading = snapshot_.projects[*item];
                    if (!reading.details.http.source.present() && reading.details.host.source.present()) {
                        add_host(reading, single);
                    } else {
                        add_http(reading, single);
                    }
                }
                break;
            case View::delivery:
                lv_label_set_text_static(project_heading_, single ? "Latest deployment" : "Latest deployments");
                lv_label_set_text_static(project_context_, "GitHub Actions");
                for (auto item = ordered.begin(); item != end; ++item) {
                    add_delivery(snapshot_.projects[*item], single);
                }
                break;
            case View::events: {
                lv_label_set_text_static(project_heading_, "Open incidents");
                unsigned opened = 0;
                bool observed = true;
                bool any_sources = false;
                for (auto item = ordered.begin(); item != end; ++item) {
                    const auto& reading = snapshot_.projects[*item];
                    const auto& details = reading.details;
                    if (reading.total) {
                        any_sources = true;
                        observed = observed && details.fresh == reading.total && !details.missing &&
                                   current_project_data(delivery_, details.fresh_for_s);
                    }
                    if (!details.open_incidents) continue;
                    opened += details.open_incidents;
                    const auto& report = details.incident;
                    const auto active = current_project_data(delivery_, report.source.valid_for_s);
                    char date[40]{};
                    std::snprintf(date, sizeof(date), "Opened %s UTC", report.opened_utc.data());
                    add_row(single ? report.source.name.data() : reading.name.data(), date,
                            active ? incident_cause(report) : "Earlier report", active ? incident : muted,
                            reading.glyph, single);
                }
                if (opened) {
                    lv_label_set_text_fmt(project_context_, observed ? "%u open" : "Last open: %u", opened);
                    if (!single && count == 1) {
                        lv_label_set_text_fmt(project_footer_, "Source: %s",
                            snapshot_.projects[ordered[0]].details.incident.source.name.data());
                    }
                } else if (!any_sources) {
                    add_row(single ? project.name.data() : "Projects", "", "No sources assigned", muted, project.glyph, true);
                } else {
                    add_row(single ? project.name.data() : "Projects", "",
                            observed ? "No open incidents" : "No incidents in last snapshot",
                            observed ? healthy : muted, project.glyph, true);
                    if (single) set_success(project.details.http);
                }
                if (!single && snapshot_.open_incidents > opened && count < project_rows_.size()) {
                    lv_label_set_text_fmt(project_footer_, "Other open reports in System: %u",
                                          static_cast<unsigned>(snapshot_.open_incidents) - opened);
                }
                break;
            }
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

void Overview::select(View view) {
    selected_ = view;
    if (has_project_details(snapshot_)) {
        focused_project_.reset();
    }
    for (std::size_t index = 0; index < nav_.size(); ++index) {
        const auto active = index == static_cast<std::size_t>(view);
        lv_obj_set_style_bg_color(nav_[index], lv_color_hex(active ? raised_surface : surface), 0);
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

    if (snapshot.projects_revision != snapshot_.projects_revision || snapshot.generation != snapshot_.generation ||
        snapshot.project_count != snapshot_.project_count) {
        focused_project_.reset();
    }
    snapshot_ = snapshot;
    delivery_ = delivery;
    if (!delivery.has_snapshot) {
        lv_label_set_text_static(connection_, "Offline  /  No snapshot");
    }
    show_selected();
}

void Overview::show_selected() {
    const bool home = selected_ == View::overview;
    const bool detailed = has_project_details(snapshot_);
    const bool can_show_projects = (home || detailed) && snapshot_.project_count > 0;
    const bool single_project = snapshot_.project_count == 1;
    const bool focused = focused_project_.has_value();
    const bool detailed_visible = detailed && !system_view_selected_;
    const bool legacy_visible = !detailed && can_show_projects && (focused || (!single_project && project_list_selected_));
    const bool projects_visible = detailed_visible || legacy_visible;
    if (delivery_.local_replay) {
        lv_label_set_text_static(connection_, "Local replay");
    } else if (delivery_.has_snapshot) {
        const char* link = delivery_.online ? "Online" : "Offline";
        const bool stale = !projects_visible && delivery_.stale;
        const char* data = !delivery_.online ? "Cache" : stale ? "Stale" : "Age";
        const auto age = projects_visible ? delivery_.project_age_seconds : delivery_.age_seconds;
        if (detailed_visible && age >= unknown_project_age_s) {
            lv_label_set_text_fmt(connection_, "%s  /  Unknown age", link);
        } else {
            lv_label_set_text_fmt(connection_, "%s  /  %s %llus", link, data, static_cast<unsigned long long>(age));
        }
    }
    lv_obj_set_hidden(scope_button_, !can_show_projects);
    if (can_show_projects) {
        if (detailed) {
            const auto* label = detailed_visible ? (focused ? (single_project ? "Pulse" : "Projects") : "System")
                                : single_project ? snapshot_.projects[0].name.data() : "Projects";
            lv_label_set_text(scope_label_, label);
        } else if (single_project && !focused) {
            lv_label_set_text(scope_label_, snapshot_.projects[0].name.data());
        } else {
            const bool back_to_system = projects_visible && (single_project || !focused);
            lv_label_set_text_static(scope_label_, back_to_system ? "System" : "Projects");
        }
    }
    lv_obj_set_x(connection_, can_show_projects ? 215 : 134);
    lv_obj_set_width(connection_, can_show_projects ? 176 : 257);
    lv_obj_set_hidden(project_list_, !(detailed_visible || (legacy_visible && !focused)));
    lv_obj_set_hidden(project_detail_, !(legacy_visible && focused));
    sync_system_page(!projects_visible);
    if (detailed_visible) {
        show_project_screen();
        return;
    }
    if (legacy_visible) {
        show_projects();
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
    }
    if (show_http) {
        lv_label_set_text(infra_name_, snapshot.http_name.front() ? snapshot.http_name.data() : "HTTP source");
        lv_label_set_text_static(infra_state_, source_status(snapshot.http, delivery_));
        const bool current = current_snapshot(delivery_) && snapshot.http.current();
        const char* status = "Unknown";
        if (current) status = snapshot.http.health == Health::ok ? "Responding" : "Check failed";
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
