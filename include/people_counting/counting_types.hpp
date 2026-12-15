#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace safelens::people_counting {

struct Point2f {
    double x = 0.0;
    double y = 0.0;

    bool operator==(const Point2f& other) const noexcept {
        return std::abs(x - other.x) <= 1e-9 && std::abs(y - other.y) <= 1e-9;
    }

    bool operator!=(const Point2f& other) const noexcept {
        return !(*this == other);
    }
};

struct BoundingBox {
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;

    double width() const noexcept { return std::max(0.0, x2 - x1); }
    double height() const noexcept { return std::max(0.0, y2 - y1); }
    double area() const noexcept { return width() * height(); }

    bool is_valid() const noexcept {
        return std::isfinite(x1) && std::isfinite(y1) &&
               std::isfinite(x2) && std::isfinite(y2) &&
               width() > 0.0 && height() > 0.0;
    }

    Point2f center() const noexcept {
        return {(x1 + x2) * 0.5, (y1 + y2) * 0.5};
    }

    Point2f bottom_center() const noexcept {
        return {(x1 + x2) * 0.5, y2};
    }

    Point2f left_foot() const noexcept {
        return {x1 + width() * 0.25, y2};
    }

    Point2f right_foot() const noexcept {
        return {x1 + width() * 0.75, y2};
    }

    double iou(const BoundingBox& other) const noexcept {
        const double ix1 = std::max(x1, other.x1);
        const double iy1 = std::max(y1, other.y1);
        const double ix2 = std::min(x2, other.x2);
        const double iy2 = std::min(y2, other.y2);
        const double inter = std::max(0.0, ix2 - ix1) * std::max(0.0, iy2 - iy1);
        if (inter <= 0.0) {
            return 0.0;
        }
        const double union_area = area() + other.area() - inter;
        return union_area > 0.0 ? (inter / union_area) : 0.0;
    }
};

struct Detection {
    BoundingBox box{};
    double confidence = 0.0;
    int class_id = 0;
    int track_id = -1; // >= 0 when SafeLensAI already provides a track ID; < 0 otherwise
    int hit_count = 1;
};

struct TrackedPerson {
    int track_id = -1;
    BoundingBox box{};
    double confidence = 0.0;
    int hit_count = 1;
    double vx = 0.0;
    double vy = 0.0;
};

enum class CrossingDirection {
    None = 0,
    AtoB = 1,
    BtoA = 2
};

inline std::string to_string(CrossingDirection dir) {
    switch (dir) {
        case CrossingDirection::AtoB:
            return "a_to_b";
        case CrossingDirection::BtoA:
            return "b_to_a";
        case CrossingDirection::None:
        default:
            return "none";
    }
}

inline CrossingDirection parse_crossing_direction(const std::string& raw) {
    if (raw == "a_to_b" || raw == "A_TO_B" || raw == "positive_to_negative") {
        return CrossingDirection::AtoB;
    }
    if (raw == "b_to_a" || raw == "B_TO_A" || raw == "negative_to_positive") {
        return CrossingDirection::BtoA;
    }
    return CrossingDirection::None;
}

enum class CountingEventType {
    Entry = 0,
    Exit = 1,
    RegionEnter = 2,
    RegionExit = 3
};

inline std::string to_string(CountingEventType type) {
    switch (type) {
        case CountingEventType::Entry:
            return "ENTRY";
        case CountingEventType::Exit:
            return "EXIT";
        case CountingEventType::RegionEnter:
            return "REGION_ENTER";
        case CountingEventType::RegionExit:
            return "REGION_EXIT";
        default:
            return "UNKNOWN";
    }
}

enum class EventSource {
    Line = 0,
    Polygon = 1
};

inline std::string to_string(EventSource src) {
    return src == EventSource::Polygon ? "polygon" : "line";
}

enum class ZoneEvaluationMode {
    BottomCenter = 0,
    DualFoot = 1,
    BBoxOverlap = 2,
    Hybrid = 3 // Matches SafeLensAI overlap >= threshold OR bottom-center inside polygon
};

enum class CountingWorkflowMode {
    LineOnly = 0,              // Only virtual line updates camera occupancy
    PolygonOnly = 1,           // Only polygon transitions update camera occupancy
    LinePrimaryWithZones = 2,  // Line updates camera occupancy; polygons track region occupancy separately (no double count)
    UnifiedAuthoritative = 3   // Arbitrates line + polygon per track so a single movement counts once
};

struct GeometricFilterConfig {
    bool enabled = false;
    double max_aspect_ratio = 6.0;
    double min_height_ratio = 0.0;
    double min_width_ratio = 0.0;
    double min_area_ratio = 0.0;
};

struct TrackerConfig {
    bool enabled = true;
    double track_high_thresh = 0.25;
    double track_low_thresh = 0.10;
    double new_track_thresh = 0.25;
    double match_thresh = 0.80;
    double conf_thresh = 0.35;
    double iou_thresh = 0.45;
    int track_buffer = 30;
    int min_track_hits = 1;
    int person_class_id = 0;
    GeometricFilterConfig geometric_filter{};
};

struct LineConfig {
    std::string line_id = "line_01";
    bool enabled = true;
    Point2f point_a{320.0, 360.0};
    Point2f point_b{320.0, 720.0};
    double reference_width = 640.0;
    double reference_height = 720.0;
    bool scale_to_frame = false;
    CrossingDirection entry_direction = CrossingDirection::AtoB;
    CrossingDirection exit_direction = CrossingDirection::BtoA;
    double dead_zone = 8.0;
    int confirmation_frames = 2;
    int lost_track_frames = 30;
};

struct PolygonRegionConfig {
    std::string region_id = "zone_01";
    std::string name = "Entry Zone";
    bool enabled = true;
    std::vector<Point2f> vertices{};
    double overlap_threshold = 0.20;
    ZoneEvaluationMode evaluation_mode = ZoneEvaluationMode::Hybrid;
    int enter_confirmation_frames = 1;
    int exit_confirmation_frames = 2;
    int lost_grace_frames = 30;
    bool contributes_to_camera_occupancy = true;
};

struct DuplicatePreventionConfig {
    bool enabled = true;
    double cooldown_seconds = 3.0;
};

struct DailyReportingConfig {
    bool enabled = true;
    std::string timezone = "Asia/Kolkata";
    std::string reset_time = "00:00";
};

struct CameraCountingConfig {
    std::string camera_id = "camera_01";
    int opening_occupancy = 0;
    bool allow_negative_occupancy = false;
    bool session_only = false;
    CountingWorkflowMode workflow_mode = CountingWorkflowMode::LinePrimaryWithZones;
    LineConfig line{};
    std::vector<LineConfig> lines{};
    std::vector<PolygonRegionConfig> polygons{};
    TrackerConfig tracking{};
    DuplicatePreventionConfig duplicate_prevention{};
    DailyReportingConfig daily_reporting{};
};

struct PeopleCountingConfig {
    std::string persistence_path = ""; // Optional SQLite path if built with PEOPLE_COUNTING_WITH_SQLITE
    std::vector<CameraCountingConfig> cameras{};
};

struct CountingEvent {
    std::string event_id{};
    std::string camera_id{};
    std::string region_id{};
    std::string line_id{};
    int track_id = -1;
    CountingEventType event_type = CountingEventType::Entry;
    EventSource source = EventSource::Line;
    CrossingDirection direction = CrossingDirection::None;
    std::int64_t timestamp_ms = 0;
    std::string timestamp_iso{};
    int occupancy_after = 0;
    std::string dedup_key{};
};

struct RegionOccupancyState {
    std::string region_id{};
    std::string name{};
    int total_entries = 0;
    int total_exits = 0;
    int current_occupancy = 0;
    std::vector<int> active_occupant_ids{};
};

struct OccupancySnapshot {
    std::string camera_id{};
    int opening_occupancy = 0;
    int total_entries = 0;
    int total_exits = 0;
    int current_occupancy = 0;
    int session_entries = 0;
    int session_exits = 0;
    int active_tracks = 0;
    std::vector<int> active_track_ids{};
    int unique_people_count = 0;
    std::vector<RegionOccupancyState> regions{};
};

struct AggregatedOccupancy {
    int total_opening_occupancy = 0;
    int total_entries = 0;
    int total_exits = 0;
    int total_current_occupancy = 0;
    int active_cameras = 0;
    int total_active_tracks = 0;
};

struct DailyOccupancySummary {
    std::string reporting_date{};
    int entries = 0;
    int exits = 0;
    int net_occupancy_change = 0;
    std::string timezone{};
    std::string reset_time{};
};

struct AggregatedDailyOccupancySummary {
    std::string reporting_date{};
    int entries = 0;
    int exits = 0;
    int net_occupancy_change = 0;
    int camera_count = 0;
    std::vector<DailyOccupancySummary> cameras{};
};

struct CountingResult {
    std::string camera_id{};
    std::uint64_t frame_id = 0;
    std::int64_t timestamp_ms = 0;
    std::vector<TrackedPerson> tracked_persons{};
    std::vector<CountingEvent> events{};
    OccupancySnapshot occupancy{};
    AggregatedOccupancy aggregated_occupancy{};
    bool valid = true;
    std::string error_message{};
};

inline std::int64_t current_utc_ms() {
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

inline std::string format_utc_iso8601(std::int64_t timestamp_ms) {
    if (timestamp_ms <= 0) {
        timestamp_ms = current_utc_ms();
    }
    const std::time_t secs = static_cast<std::time_t>(timestamp_ms / 1000);
    std::tm tm_utc{};
#if defined(_WIN32)
    gmtime_s(&tm_utc, &secs);
#else
    gmtime_r(&secs, &tm_utc);
#endif
    const std::int64_t milliseconds = timestamp_ms % 1000;
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S.")
        << std::setfill('0') << std::setw(3) << milliseconds << 'Z';
    return oss.str();
}

} // namespace safelens::people_counting
