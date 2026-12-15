#include "people_counting/direction_detector.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace safelens::people_counting {

DirectionDetector::DirectionDetector(
    Point2f point_a,
    Point2f point_b,
    int confirmation_frames,
    double dead_zone)
    : point_a_(point_a),
      point_b_(point_b),
      confirmation_frames_(std::max(1, confirmation_frames)),
      dead_zone_(std::max(0.0, dead_zone)) {
    if (!std::isfinite(point_a_.x) || !std::isfinite(point_a_.y) ||
        !std::isfinite(point_b_.x) || !std::isfinite(point_b_.y)) {
        throw std::invalid_argument("Counting line coordinates must be finite.");
    }
    if (point_a_ == point_b_) {
        throw std::invalid_argument("Counting line point_a and point_b must be different.");
    }
}

void DirectionDetector::set_line(Point2f point_a, Point2f point_b) {
    if (!std::isfinite(point_a.x) || !std::isfinite(point_a.y) ||
        !std::isfinite(point_b.x) || !std::isfinite(point_b.y)) {
        throw std::invalid_argument("Counting line coordinates must be finite.");
    }
    if (point_a == point_b) {
        throw std::invalid_argument("Counting line point_a and point_b must be different.");
    }
    point_a_ = point_a;
    point_b_ = point_b;
    reset();
}

int DirectionDetector::side_of_line(Point2f point) const noexcept {
    const double dx = point_b_.x - point_a_.x;
    const double dy = point_b_.y - point_a_.y;
    const double cross = dx * (point.y - point_a_.y) - dy * (point.x - point_a_.x);
    const double line_length = std::sqrt(dx * dx + dy * dy);
    const double distance = line_length > 0.0 ? std::abs(cross) / line_length : std::abs(cross);
    if (distance <= dead_zone_) {
        return 0;
    }
    constexpr double kTolerance = 1e-6;
    if (cross > kTolerance) {
        return 1;
    }
    if (cross < -kTolerance) {
        return -1;
    }
    return 0;
}

CrossingDirection DirectionDetector::update(int track_id, Point2f point) {
    const int side = side_of_line(point);
    if (side == 0) {
        track_points_[track_id] = point;
        candidates_.erase(track_id);
        return CrossingDirection::None;
    }

    auto side_it = track_sides_.find(track_id);
    track_points_[track_id] = point;
    if (side_it == track_sides_.end()) {
        track_sides_[track_id] = side;
        return CrossingDirection::None;
    }

    const int previous_side = side_it->second;

    auto cand_it = candidates_.find(track_id);
    if (cand_it != candidates_.end()) {
        if (side == cand_it->second.to_side) {
            cand_it->second.count += 1;
            if (cand_it->second.count >= confirmation_frames_) {
                const CrossingDirection dir = cand_it->second.direction;
                track_sides_[track_id] = side;
                candidates_.erase(cand_it);
                return dir;
            }
            return CrossingDirection::None;
        }
        if (side == cand_it->second.from_side) {
            candidates_.erase(cand_it);
            track_sides_[track_id] = side;
            return CrossingDirection::None;
        }
        candidates_.erase(cand_it);
    }

    if (side != previous_side) {
        const CrossingDirection dir =
            (previous_side < 0 && side > 0) ? CrossingDirection::AtoB : CrossingDirection::BtoA;
        if (confirmation_frames_ <= 1) {
            track_sides_[track_id] = side;
            return dir;
        }
        candidates_[track_id] = CrossingCandidate{previous_side, side, dir, 1};
    } else {
        track_sides_[track_id] = side;
    }

    return CrossingDirection::None;
}

void DirectionDetector::remove_track(int track_id) {
    track_sides_.erase(track_id);
    track_points_.erase(track_id);
    candidates_.erase(track_id);
}

void DirectionDetector::reset() {
    track_sides_.clear();
    track_points_.clear();
    candidates_.clear();
}

bool DirectionDetector::has_pending_candidate(int track_id) const noexcept {
    return candidates_.find(track_id) != candidates_.end();
}

} // namespace safelens::people_counting
