#pragma once

#include "people_counting/counting_types.hpp"
#include "people_counting/duplicate_prevention.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace safelens::people_counting {

/**
 * Polygon region occupancy engine (Phase 4B).
 *
 * Implements the previously empty Python occupancy/zone_engine.py plus
 * SafeLensAI polygon overlap semantics:
 *  - Ray-casting point-in-polygon with boundary inclusion
 *  - Bounding-box / polygon overlap ratio without requiring cv::Mat masks
 *  - Per-region active occupant tracking (track IDs currently inside)
 *  - Exactly-once entry on region enter, exactly-once exit on departure
 *  - Temporary detection loss tolerance via lost_grace_frames
 *  - Stale track cleanup & duplicate event prevention
 */
class ZoneEngine {
public:
    struct RegionTransition {
        std::string region_id{};
        std::string region_name{};
        int track_id = -1;
        CountingEventType event_type = CountingEventType::RegionEnter;
        bool contributes_to_camera_occupancy = true;
    };

    explicit ZoneEngine(
        std::string camera_id,
        const std::vector<PolygonRegionConfig>& regions = {},
        const DuplicatePreventionConfig& dup_config = DuplicatePreventionConfig{});

    static bool point_in_polygon(
        Point2f point,
        const std::vector<Point2f>& polygon) noexcept;

    static double box_polygon_overlap_ratio(
        const BoundingBox& box,
        const std::vector<Point2f>& polygon) noexcept;

    static bool is_person_in_region(
        const BoundingBox& box,
        const PolygonRegionConfig& region) noexcept;

    void configure_regions(const std::vector<PolygonRegionConfig>& regions);

    std::vector<RegionTransition> process_tracks(
        const std::vector<TrackedPerson>& tracks,
        std::int64_t timestamp_ms = -1);

    std::vector<RegionOccupancyState> get_region_states() const;
    void release_track(int track_id);
    void reset();

private:
    struct RegionState {
        PolygonRegionConfig config{};
        std::unordered_set<int> active_occupants{};
        std::unordered_map<int, int> enter_streaks{};
        std::unordered_map<int, int> exit_streaks{};
        std::unordered_map<int, int> missing_frames{};
        int total_entries = 0;
        int total_exits = 0;
    };

    std::string camera_id_{};
    DuplicatePreventionConfig dup_config_{};
    DuplicatePrevention duplicate_prevention_;
    std::vector<RegionState> regions_{};
};

} // namespace safelens::people_counting
