#pragma once

#include "people_counting/counting_types.hpp"
#include "people_counting/direction_detector.hpp"
#include "people_counting/duplicate_prevention.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace safelens::people_counting {

/**
 * Port of Python counting/line_counter.py (LineCounter).
 *
 * Processes tracked persons for a single camera, detects virtual-line crossings
 * via DirectionDetector, enforces DuplicatePrevention, handles lost_track_frames
 * expiration, and emits validated line-crossing events.
 */
class LineCounter {
public:
    struct LineCrossingCandidate {
        int track_id = -1;
        std::string line_id{};
        CountingEventType event_type = CountingEventType::Entry;
        CrossingDirection direction = CrossingDirection::None;
    };

    static std::pair<Point2f, Point2f> scale_line_for_frame(
        Point2f point_a,
        Point2f point_b,
        int frame_width,
        int frame_height,
        double reference_width = 640.0,
        double reference_height = 720.0) noexcept;

    LineCounter(
        std::string camera_id,
        const LineConfig& line_config,
        const DuplicatePreventionConfig& dup_config = DuplicatePreventionConfig{});

    std::vector<LineCrossingCandidate> process_tracks(
        const std::vector<TrackedPerson>& tracks,
        std::int64_t timestamp_ms = -1,
        int frame_width = 0,
        int frame_height = 0);

    void release_track(int track_id);
    void reset();

    const LineConfig& config() const noexcept { return config_; }

private:
    std::string camera_id_{};
    LineConfig config_{};
    DuplicatePreventionConfig dup_config_{};
    bool scaled_applied_ = false;
    DirectionDetector direction_;
    DuplicatePrevention duplicate_prevention_;
    std::unordered_set<int> active_track_ids_{};
    std::unordered_map<int, int> missing_frames_{};
};

} // namespace safelens::people_counting
