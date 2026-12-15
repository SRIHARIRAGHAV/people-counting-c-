#include "people_counting/line_counter.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace safelens::people_counting {

std::pair<Point2f, Point2f> LineCounter::scale_line_for_frame(
    Point2f point_a,
    Point2f point_b,
    int frame_width,
    int frame_height,
    double reference_width,
    double reference_height) noexcept {
    const int fw = std::max(1, frame_width);
    const int fh = std::max(1, frame_height);
    const double rw = std::max(1.0, reference_width);
    const double rh = std::max(1.0, reference_height);
    const double sx = static_cast<double>(fw) / rw;
    const double sy = static_cast<double>(fh) / rh;

    Point2f scaled_a{
        std::clamp(point_a.x * sx, 0.0, static_cast<double>(fw - 1)),
        std::clamp(point_a.y * sy, 0.0, static_cast<double>(fh - 1)),
    };
    Point2f scaled_b{
        std::clamp(point_b.x * sx, 0.0, static_cast<double>(fw - 1)),
        std::clamp(point_b.y * sy, 0.0, static_cast<double>(fh - 1)),
    };
    return {scaled_a, scaled_b};
}

LineCounter::LineCounter(
    std::string camera_id,
    const LineConfig& line_config,
    const DuplicatePreventionConfig& dup_config)
    : camera_id_(std::move(camera_id)),
      config_(line_config),
      dup_config_(dup_config),
      direction_(
          line_config.point_a,
          line_config.point_b,
          line_config.confirmation_frames,
          line_config.dead_zone),
      duplicate_prevention_(dup_config.cooldown_seconds) {
    if (camera_id_.empty()) {
        throw std::invalid_argument("Line counter camera_id must not be empty.");
    }
    if (config_.line_id.empty()) {
        throw std::invalid_argument("Line ID must not be empty.");
    }
    if (!std::isfinite(config_.point_a.x) || !std::isfinite(config_.point_a.y) ||
        !std::isfinite(config_.point_b.x) || !std::isfinite(config_.point_b.y)) {
        throw std::invalid_argument("Counting line coordinates must be finite.");
    }
    config_.confirmation_frames = std::max(1, config_.confirmation_frames);
    config_.lost_track_frames = std::max(1, config_.lost_track_frames);
    config_.dead_zone = std::max(0.0, config_.dead_zone);

    if (config_.entry_direction != CrossingDirection::AtoB &&
        config_.entry_direction != CrossingDirection::BtoA) {
        throw std::invalid_argument("entry_direction must be 'a_to_b' or 'b_to_a'.");
    }
    if (config_.exit_direction != CrossingDirection::AtoB &&
        config_.exit_direction != CrossingDirection::BtoA) {
        throw std::invalid_argument("exit_direction must be 'a_to_b' or 'b_to_a'.");
    }
    if (config_.entry_direction == config_.exit_direction) {
        throw std::invalid_argument("entry_direction and exit_direction must be different.");
    }
    if (!std::isfinite(config_.reference_width) ||
        !std::isfinite(config_.reference_height) ||
        config_.reference_width <= 0.0 ||
        config_.reference_height <= 0.0) {
        throw std::invalid_argument("Counting line reference dimensions must be positive.");
    }
}

std::vector<LineCounter::LineCrossingCandidate> LineCounter::process_tracks(
    const std::vector<TrackedPerson>& tracks,
    std::int64_t timestamp_ms,
    int frame_width,
    int frame_height) {
    if (!config_.enabled) {
        return {};
    }

    if (config_.scale_to_frame && !scaled_applied_ && frame_width > 0 && frame_height > 0) {
        const auto [sa, sb] = scale_line_for_frame(
            config_.point_a,
            config_.point_b,
            frame_width,
            frame_height,
            config_.reference_width,
            config_.reference_height);
        config_.point_a = sa;
        config_.point_b = sb;
        direction_.set_line(sa, sb);
        scaled_applied_ = true;
    }

    const double now_sec = timestamp_ms >= 0 ? (static_cast<double>(timestamp_ms) / 1000.0) : -1.0;

    std::unordered_set<int> active_ids;
    std::vector<int> active_vec;
    active_vec.reserve(tracks.size());
    std::vector<LineCrossingCandidate> crossings;

    for (const auto& track : tracks) {
        if (track.track_id < 0 || !track.box.is_valid()) {
            continue;
        }
        active_ids.insert(track.track_id);
        active_vec.push_back(track.track_id);
        missing_frames_.erase(track.track_id);

        const Point2f ref_point = track.box.bottom_center();
        const CrossingDirection dir = direction_.update(track.track_id, ref_point);
        if (dir == CrossingDirection::None) {
            continue;
        }

        CountingEventType event_type{};
        std::string event_name;
        if (dir == config_.entry_direction) {
            event_type = CountingEventType::Entry;
            event_name = "entry";
        } else if (dir == config_.exit_direction) {
            event_type = CountingEventType::Exit;
            event_name = "exit";
        } else {
            continue;
        }

        if (dup_config_.enabled &&
            !duplicate_prevention_.allow_crossing(track.track_id, event_name, now_sec, "line")) {
            continue;
        }

        crossings.push_back(
            LineCrossingCandidate{track.track_id, config_.line_id, event_type, dir});
    }

    // Increment missing counts for previously active tracks absent in this frame
    std::unordered_set<int> newly_missing;
    for (int prev_id : active_track_ids_) {
        if (active_ids.find(prev_id) == active_ids.end()) {
            newly_missing.insert(prev_id);
        }
    }
    for (auto& [tid, missing] : missing_frames_) {
        if (active_ids.find(tid) == active_ids.end() &&
            newly_missing.find(tid) == newly_missing.end()) {
            missing += 1;
        }
    }
    for (int tid : newly_missing) {
        missing_frames_[tid] = 1;
    }
    for (int tid : active_ids) {
        missing_frames_.erase(tid);
    }

    for (auto it = missing_frames_.begin(); it != missing_frames_.end();) {
        if (it->second >= config_.lost_track_frames) {
            const int expired_id = it->first;
            direction_.remove_track(expired_id);
            duplicate_prevention_.mark_missing(expired_id, now_sec);
            duplicate_prevention_.prune_missing(0.0, now_sec);
            it = missing_frames_.erase(it);
        } else {
            ++it;
        }
    }

    active_track_ids_ = std::move(active_ids);
    duplicate_prevention_.mark_seen(active_vec);
    return crossings;
}

void LineCounter::release_track(int track_id) {
    direction_.remove_track(track_id);
    duplicate_prevention_.release_track(track_id);
    missing_frames_.erase(track_id);
    active_track_ids_.erase(track_id);
}

void LineCounter::reset() {
    active_track_ids_.clear();
    missing_frames_.clear();
    direction_.reset();
    duplicate_prevention_.reset();
}

} // namespace safelens::people_counting
