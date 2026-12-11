#include "overview.hpp"

#include <algorithm>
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

Overview::Overview(lv_obj_t* root, lv_group_t* input_group) {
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

    for (auto& page : pages_) {
        page = rectangle(root, 0, 45, display_width, 218, background);
    }
    create_home(pages_[0]);
    create_infra(pages_[1]);
    create_delivery(pages_[2]);
    create_events(pages_[3]);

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
    if (input_group) {
        lv_group_add_obj(input_group, lv_obj_get_parent(events_title_));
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
    lv_obj_center(scope_label_);

    project_list_ = rectangle(root, 0, 45, display_width, 218, background);
    label(project_list_, margin, 9, "Projects", &lv_font_montserrat_20);
    for (std::size_t index = 0; index < project_rows_.size(); ++index) {
        auto& row = project_rows_[index];
        row.button = add_button(project_list_, margin, 42 + static_cast<int>(index) * 55, 456, 48);
        row.glyph = lv_line_create(row.button);
        lv_obj_set_pos(row.glyph, 13, 12);
        lv_obj_set_style_line_width(row.glyph, 2, 0);
        lv_obj_set_style_line_rounded(row.glyph, true, 0);
        row.name = label(row.button, 53, 12, "", &lv_font_montserrat_20);
        truncate(row.name, 250);
        row.health = label(row.button, 310, 12, "", &lv_font_montserrat_20);
        truncate(row.health, 126);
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
    if (clicked == overview.scope_button_) {
        if (overview.focused_project_) {
            overview.focused_project_.reset();
        } else {
            overview.project_view_ = !overview.project_view_;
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
    const auto tone_for = [&source_current](const ProjectReading& project) -> Tone {
        if (!source_current(project)) return {"Unknown", unknown, "?"};
        switch (project.health) {
            case Health::ok: return {"Healthy", healthy, "+"};
            case Health::warning: return {"Attention", attention, "!"};
            case Health::critical: return {"Incident", incident, "!"};
            case Health::disabled: return {"Paused", sleeping, "II"};
            default: return {"Unknown", unknown, "?"};
        }
    };
    if (focused_project_) {
        const auto& project = snapshot_.projects[*focused_project_];
        const auto tone = tone_for(project);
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
    for (std::size_t index = 0; index < project_rows_.size(); ++index) {
        const auto& row = project_rows_[index];
        const bool available = index < snapshot_.project_count;
        lv_obj_set_hidden(row.button, !available);
        if (!available) continue;
        const auto& project = snapshot_.projects[index];
        const auto tone = tone_for(project);
        switch (project.glyph) {
            case ProjectGlyph::grid: lv_line_set_points(row.glyph, grid_glyph, std::size(grid_glyph)); break;
            case ProjectGlyph::focus: lv_line_set_points(row.glyph, focus_glyph, std::size(focus_glyph)); break;
            default: lv_line_set_points(row.glyph, pulse_glyph, std::size(pulse_glyph)); break;
        }
        lv_obj_set_style_line_color(row.glyph, lv_color_hex(tone.color), 0);
        lv_label_set_text(row.name, project.name.data());
        lv_label_set_text_static(row.health, tone.label);
        lv_obj_set_style_text_color(row.health, lv_color_hex(tone.color), 0);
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
    lv_obj_set_width(infra_name_, 456);
    constexpr std::array names{"CPU", "RAM", "Disk"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        auto* card = panel(page, margin + static_cast<int>(index) * 152, 78, 142, 91);
        label(card, 12, 12, names[index], &lv_font_montserrat_14, muted);
        infra_values_[index] = label(card, 12, 39, "--", &lv_font_montserrat_28);
    }
    label(page, margin, 185, "Uptime", &lv_font_montserrat_14, muted);
    uptime_ = label(page, 87, 185, "--");
}

void Overview::create_delivery(lv_obj_t* page) {
    label(page, margin, 10, "Delivery", &lv_font_montserrat_20);
    delivery_state_ = label(page, 281, 15, "--", &lv_font_montserrat_14, muted);
    delivery_empty_ = label(page, margin, 39, "No GitHub Actions source", &lv_font_montserrat_14, muted);
    truncate(delivery_empty_, 456);
    workflow_updated_ = label(page, margin, 60, "", &lv_font_montserrat_14, muted);
    auto* card = panel(page, margin, 78, 456, 126);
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
    for (std::size_t index = 0; index < pages_.size(); ++index) {
        const auto active = index == static_cast<std::size_t>(view);
        lv_obj_set_hidden(pages_[index], !active);
        lv_obj_set_style_bg_color(nav_[index], lv_color_hex(active ? raised_surface : surface), 0);
        lv_obj_set_style_border_color(nav_[index], lv_color_hex(active ? activity : border), 0);
    }
    show_selected();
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
    const bool can_show_projects = home && snapshot_.project_count > 0;
    const bool show_project_list = can_show_projects && project_view_;
    if (delivery_.local_replay) {
        lv_label_set_text_static(connection_, "Local replay");
    } else if (delivery_.has_snapshot) {
        const char* link = delivery_.online ? "Online" : "Offline";
        const bool stale = !show_project_list && delivery_.stale;
        const char* data = !delivery_.online ? "Cache" : stale ? "Stale" : "Age";
        const auto age = show_project_list ? delivery_.project_age_seconds : delivery_.age_seconds;
        lv_label_set_text_fmt(connection_, "%s  /  %s %llus", link, data, static_cast<unsigned long long>(age));
    }
    lv_obj_set_hidden(scope_button_, !can_show_projects);
    lv_label_set_text_static(scope_label_, show_project_list && !focused_project_ ? "System" : "Projects");
    lv_obj_set_x(connection_, can_show_projects ? 215 : 134);
    lv_obj_set_width(connection_, can_show_projects ? 176 : 257);
    lv_obj_set_hidden(project_list_, !show_project_list || focused_project_.has_value());
    lv_obj_set_hidden(project_detail_, !show_project_list || !focused_project_.has_value());
    lv_obj_set_hidden(pages_[0], !home || show_project_list);
    if (show_project_list) {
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
    lv_label_set_text(infra_name_, snapshot.has_host ? snapshot.host_name.data() :
                      delivery_.has_snapshot ? "No host source" : "Waiting for first snapshot");
    lv_label_set_text_static(infra_state_, snapshot.has_host ? source_status(snapshot.host, delivery_) : "");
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
    } else if (!current && snapshot.has_delivery_target) {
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
    if (snapshot.incident_opened_utc.front()) {
        lv_label_set_text_fmt(events_opened_, "Opened %s UTC", snapshot.incident_opened_utc.data());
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
    } else {
        lv_label_set_text_static(events_source_, "");
    }
}

} // namespace opsglyph
