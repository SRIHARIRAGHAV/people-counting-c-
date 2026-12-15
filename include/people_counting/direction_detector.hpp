#pragma once

#include "people_counting/counting_types.hpp"

#include <unordered_map>

namespace safelens::people_counting {

/**
 * Port of Python counting/direction_detector.py (DirectionDetector).
 *
 * Determines which side of a directed virtual line (point_a -> point_b) a
 * tracked person occupies using the 2D cross product and orthogonal dead-zone,
 * and confirms side transitions over confirmation_frames consecutive frames.
 */
class DirectionDetector {
public:
    DirectionDetector(
        Point2f point_a,
        Point2f point_b,
        int confirmation_frames = 2,
        double dead_zone = 0.0);

    int side_of_line(Point2f point) const noexcept;

    CrossingDirection update(int track_id, Point2f point);

    void remove_track(int track_id);
    void reset();

    void set_line(Point2f point_a, Point2f point_b);
    Point2f point_a() const noexcept { return point_a_; }
    Point2f point_b() const noexcept { return point_b_; }
    int confirmation_frames() const noexcept { return confirmation_frames_; }
    double dead_zone() const noexcept { return dead_zone_; }
    bool has_pending_candidate(int track_id) const noexcept;

private:
    struct CrossingCandidate {
        int from_side = 0;
        int to_side = 0;
        CrossingDirection direction = CrossingDirection::None;
        int count = 0;
    };

    Point2f point_a_{};
    Point2f point_b_{};
    int confirmation_frames_ = 2;
    double dead_zone_ = 0.0;

    std::unordered_map<int, int> track_sides_{};
    std::unordered_map<int, Point2f> track_points_{};
    std::unordered_map<int, CrossingCandidate> candidates_{};
};

} // namespace safelens::people_counting
