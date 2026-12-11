#pragma once

#include "model/snapshot.hpp"

#include <lvgl.h>

namespace opsglyph {

inline constexpr int display_width = 480;
inline constexpr int display_height = 320;

struct DeliveryStatus {
    bool online = true;
    bool stale = false;
    std::uint64_t age_seconds = 0;
    bool has_snapshot = true;
    bool local_replay = false;
    std::uint64_t project_age_seconds = 0;
};

enum class View : std::uint8_t { overview, infra, delivery, events };

class Overview {
public:
    explicit Overview(lv_obj_t* root, lv_group_t* input_group = nullptr);
    // Replay the recorded observation without implying a live link or a receive time.
    void show(const Snapshot& snapshot);
    void show(const Snapshot& snapshot, DeliveryStatus delivery);
    void select(View view);
    View selected() const;
    Overview(const Overview&) = delete;
    Overview& operator=(const Overview&) = delete;

private:
    static void navigate(lv_event_t* event);
    static void open_project_view(lv_event_t* event);
    void create_project_views(lv_obj_t* root, lv_group_t* input_group);
    void show_projects();
    void show_project_screen();
    void create_home(lv_obj_t* page);
    void create_infra(lv_obj_t* page);
    void create_delivery(lv_obj_t* page);
    void create_events(lv_obj_t* page);
    void sync_system_page(bool visible);
    void arrange_home(const HomeLayout& layout);
    void show_selected();
    void show_home(const Snapshot& snapshot, DeliveryStatus delivery);
    void show_infra(const Snapshot& snapshot);
    void show_delivery(const Snapshot& snapshot);
    void show_events(const Snapshot& snapshot);

    struct ProjectRow {
        lv_obj_t* button;
        lv_obj_t* glyph;
        lv_obj_t* name;
        lv_obj_t* detail;
        lv_obj_t* health;
        lv_obj_t* time;
        std::size_t project_index = max_projects;
    };

    lv_obj_t* root_;
    lv_group_t* input_group_;
    lv_obj_t* scope_button_;
    lv_obj_t* scope_label_;
    lv_obj_t* project_list_;
    lv_obj_t* project_detail_;
    lv_obj_t* project_heading_;
    lv_obj_t* project_context_;
    lv_obj_t* project_footer_;
    std::array<ProjectRow, max_projects> project_rows_{};
    std::optional<std::size_t> focused_project_;
    bool project_list_selected_ = true;
    bool system_view_selected_ = false;
    lv_obj_t* project_name_;
    lv_obj_t* project_health_;
    lv_obj_t* project_coverage_;
    lv_obj_t* project_source_;
    lv_obj_t* project_observed_;
    lv_obj_t* mode_;
    lv_obj_t* connection_;
    lv_obj_t* system_page_ = nullptr;
    View system_page_view_ = View::overview;
    std::array<lv_obj_t*, 4> nav_{};
    View selected_ = View::overview;
    Snapshot snapshot_;
    DeliveryStatus delivery_{false, false, 0, false};
    std::array<lv_obj_t*, home_blocks.size()> cards_{};
    std::optional<HomeLayout> home_layout_;
    lv_obj_t* indicator_;
    lv_obj_t* glyph_;
    lv_obj_t* glyph_mark_;
    lv_obj_t* health_;
    lv_obj_t* signal_;
    lv_obj_t* sources_label_;
    lv_obj_t* sources_;
    lv_obj_t* latency_label_;
    lv_obj_t* latency_;
    lv_obj_t* trend_;
    lv_obj_t* incident_count_;
    lv_obj_t* incident_label_;
    lv_obj_t* home_workflow_;
    std::array<lv_point_precise_t, max_history_points> trend_points_{};
    lv_obj_t* infra_name_;
    lv_obj_t* infra_state_;
    std::array<lv_obj_t*, 2> infra_metric_labels_{};
    std::array<lv_obj_t*, 3> infra_values_{};
    lv_obj_t* infra_footer_;
    lv_obj_t* uptime_;
    bool infra_shows_http_ = false;
    lv_obj_t* delivery_empty_;
    lv_obj_t* delivery_state_;
    lv_obj_t* delivery_details_;
    lv_obj_t* workflow_state_;
    lv_obj_t* workflow_updated_;
    lv_obj_t* workflow_branch_;
    lv_obj_t* workflow_duration_;
    lv_obj_t* events_count_;
    lv_obj_t* events_severity_;
    lv_obj_t* events_opened_;
    lv_obj_t* events_title_;
    lv_obj_t* events_source_;
};

} // namespace opsglyph
