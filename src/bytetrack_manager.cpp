#include "people_counting/bytetrack_manager.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace safelens::people_counting {

namespace {

bool has_external_track_ids(
    const std::vector<Detection>& detections,
    int person_class_id) noexcept {
    for (const auto& det : detections) {
        if (det.class_id == person_class_id && det.track_id >= 0) {
            return true;
        }
    }
    return false;
}

bool has_missing_track_ids(
    const std::vector<Detection>& detections,
    int person_class_id) noexcept {
    for (const auto& det : detections) {
        if (det.class_id == person_class_id && det.track_id < 0) {
            return true;
        }
    }
    return false;
}

std::vector<std::pair<std::size_t, std::size_t>> greedy_iou_match(
    const std::vector<BoundingBox>& track_boxes,
    const std::vector<BoundingBox>& det_boxes,
    double min_iou,
    std::vector<bool>& matched_tracks,
    std::vector<bool>& matched_dets) {
    struct Candidate {
        double iou;
        std::size_t t_idx;
        std::size_t d_idx;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(track_boxes.size() * det_boxes.size());
    for (std::size_t t = 0; t < track_boxes.size(); ++t) {
        if (matched_tracks[t]) {
            continue;
        }
        for (std::size_t d = 0; d < det_boxes.size(); ++d) {
            if (matched_dets[d]) {
                continue;
            }
            const double iou = track_boxes[t].iou(det_boxes[d]);
            if (iou >= min_iou) {
                candidates.push_back({iou, t, d});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.iou > b.iou;
    });

    std::vector<std::pair<std::size_t, std::size_t>> matches;
    for (const auto& cand : candidates) {
        if (matched_tracks[cand.t_idx] || matched_dets[cand.d_idx]) {
            continue;
        }
        matched_tracks[cand.t_idx] = true;
        matched_dets[cand.d_idx] = true;
        matches.emplace_back(cand.t_idx, cand.d_idx);
    }
    return matches;
}

} // namespace

ByteTrackManager::ByteTrackManager(const TrackerConfig& config)
    : config_(config) {
    if (!std::isfinite(config_.track_high_thresh) ||
        !std::isfinite(config_.track_low_thresh) ||
        !std::isfinite(config_.new_track_thresh) ||
        !std::isfinite(config_.match_thresh) ||
        !std::isfinite(config_.conf_thresh) ||
        !std::isfinite(config_.iou_thresh) ||
        config_.track_high_thresh < 0.0 || config_.track_high_thresh > 1.0 ||
        config_.track_low_thresh < 0.0 || config_.track_low_thresh > 1.0 ||
        config_.new_track_thresh < 0.0 || config_.new_track_thresh > 1.0 ||
        config_.match_thresh < 0.0 || config_.match_thresh > 1.0 ||
        config_.conf_thresh < 0.0 || config_.conf_thresh > 1.0 ||
        config_.iou_thresh < 0.0 || config_.iou_thresh > 1.0) {
        throw std::invalid_argument("Tracker thresholds must be finite values between 0 and 1.");
    }
    if (config_.track_buffer < 1 || config_.min_track_hits < 1) {
        throw std::invalid_argument("Tracker track_buffer and min_track_hits must be positive.");
    }
    if (config_.person_class_id < 0) {
        throw std::invalid_argument("Tracker person_class_id must not be negative.");
    }
    if (!std::isfinite(config_.geometric_filter.max_aspect_ratio) ||
        config_.geometric_filter.max_aspect_ratio <= 0.0 ||
        config_.geometric_filter.min_height_ratio < 0.0 ||
        config_.geometric_filter.min_height_ratio > 1.0 ||
        config_.geometric_filter.min_width_ratio < 0.0 ||
        config_.geometric_filter.min_width_ratio > 1.0 ||
        config_.geometric_filter.min_area_ratio < 0.0 ||
        config_.geometric_filter.min_area_ratio > 1.0) {
        throw std::invalid_argument("Tracker geometric_filter values are invalid.");
    }
    config_.track_buffer = std::max(1, config_.track_buffer);
    config_.min_track_hits = std::max(1, config_.min_track_hits);
}

bool ByteTrackManager::passes_geometric_filter(
    const BoundingBox& box,
    int frame_width,
    int frame_height) const noexcept {
    if (!box.is_valid()) {
        return false;
    }
    if (!config_.geometric_filter.enabled) {
        return true;
    }
    const double w = box.width();
    const double h = box.height();
    if (w <= 0.0 || h <= 0.0) {
        return false;
    }
    if (h / w > config_.geometric_filter.max_aspect_ratio) {
        return false;
    }
    if (frame_width <= 0 || frame_height <= 0) {
        return true;
    }
    const double fw = static_cast<double>(frame_width);
    const double fh = static_cast<double>(frame_height);
    if (h / fh < config_.geometric_filter.min_height_ratio) {
        return false;
    }
    if (w / fw < config_.geometric_filter.min_width_ratio) {
        return false;
    }
    if ((w * h) / (fw * fh) < config_.geometric_filter.min_area_ratio) {
        return false;
    }
    return true;
}

std::vector<TrackedPerson> ByteTrackManager::update(
    const std::vector<Detection>& detections,
    int frame_width,
    int frame_height) {
    const bool external_ids =
        has_external_track_ids(detections, config_.person_class_id);
    const bool missing_ids =
        has_missing_track_ids(detections, config_.person_class_id);
    if (external_ids && missing_ids) {
        throw std::invalid_argument(
            "Person detections in a frame must consistently provide track_id values.");
    }
    if (external_ids) {
        validate_external_tracking_ids(detections);
        last_tracks_ = passthrough_tracks(detections, frame_width, frame_height);
    } else {
        last_tracks_ = run_bytetrack(detections, frame_width, frame_height);
    }
    return last_tracks_;
}

void ByteTrackManager::validate_external_tracking_ids(
    const std::vector<Detection>& detections) const {
    std::unordered_set<int> seen_ids;
    for (const auto& det : detections) {
        if (det.class_id != config_.person_class_id) {
            continue;
        }
        if (det.track_id < 0) {
            throw std::invalid_argument(
                "External tracking IDs are required for every person detection.");
        }
        if (!seen_ids.insert(det.track_id).second) {
            throw std::invalid_argument(
                "Duplicate external tracking ID " + std::to_string(det.track_id) +
                " in one frame.");
        }
    }
}

std::vector<TrackedPerson> ByteTrackManager::passthrough_tracks(
    const std::vector<Detection>& detections,
    int,
    int) {
    std::vector<TrackedPerson> result;
    std::unordered_set<int> seen_ids;
    std::unordered_set<int> emitted_ids;

    for (const auto& det : detections) {
        if (det.class_id != config_.person_class_id) {
            continue;
        }
        // Python update_tracks() passes externally supplied detections through
        // as tracking results. It does not apply detector/geometric or
        // confidence filters in this ownership mode.
        if (det.track_id < 0 || !det.box.is_valid()) {
            continue;
        }
        seen_ids.insert(det.track_id);
        int hits = 0;
        if (det.hit_count > 1) {
            hits = det.hit_count;
            passthrough_hits_[det.track_id] = hits;
        } else {
            hits = ++passthrough_hits_[det.track_id];
        }
        if (hits < config_.min_track_hits) {
            continue;
        }
        if (emitted_ids.insert(det.track_id).second) {
            TrackedPerson person;
            person.track_id = det.track_id;
            person.box = det.box;
            person.confidence = det.confidence;
            person.hit_count = hits;
            result.push_back(person);
        }
    }

    for (auto it = passthrough_hits_.begin(); it != passthrough_hits_.end();) {
        if (seen_ids.find(it->first) == seen_ids.end()) {
            it = passthrough_hits_.erase(it);
        } else {
            ++it;
        }
    }
    return result;
}

void ByteTrackManager::predict_track(KalmanBoxTrack& track) const noexcept {
    // Simple constant-velocity prediction with gentle damping during occlusion
    const double damping = track.frames_since_update > 0 ? 0.85 : 1.0;
    const double dx = track.vx * damping;
    const double dy = track.vy * damping;
    track.box.x1 += dx;
    track.box.x2 += dx;
    track.box.y1 += dy;
    track.box.y2 += dy;
    track.age += 1;
    track.frames_since_update += 1;
}

void ByteTrackManager::update_track_state(KalmanBoxTrack& track, const Detection& det) noexcept {
    const Point2f prev_c = track.box.center();
    const Point2f new_c = det.box.center();
    const double alpha = 0.6;
    track.vx = alpha * (new_c.x - prev_c.x) + (1.0 - alpha) * track.vx;
    track.vy = alpha * (new_c.y - prev_c.y) + (1.0 - alpha) * track.vy;
    track.vw = det.box.width() - track.box.width();
    track.vh = det.box.height() - track.box.height();
    track.box = det.box;
    track.confidence = det.confidence;
    track.hit_count += 1;
    track.frames_since_update = 0;
    track.state = InternalTrackState::Tracked;
}

std::vector<TrackedPerson> ByteTrackManager::run_bytetrack(
    const std::vector<Detection>& detections,
    int frame_width,
    int frame_height) {
    // Predict all active and lost tracks forward one step
    for (auto& t : tracks_) {
        predict_track(t);
    }

    // Partition filtered detections into high-confidence and low-confidence buckets (ByteTrack 2-stage)
    std::vector<Detection> high_dets;
    std::vector<Detection> low_dets;
    for (const auto& det : detections) {
        if (det.class_id != config_.person_class_id) {
            continue;
        }
        if (!passes_geometric_filter(det.box, frame_width, frame_height)) {
            continue;
        }
        if (det.confidence >= config_.track_high_thresh) {
            high_dets.push_back(det);
        } else if (det.confidence >= config_.track_low_thresh) {
            low_dets.push_back(det);
        }
    }

    // Sort high detections by descending confidence and apply lightweight duplicate NMS
    std::sort(high_dets.begin(), high_dets.end(), [](const Detection& a, const Detection& b) {
        return a.confidence > b.confidence;
    });

    std::vector<BoundingBox> track_boxes;
    track_boxes.reserve(tracks_.size());
    for (const auto& t : tracks_) {
        track_boxes.push_back(t.box);
    }

    // ByteTrack match_thresh is cost threshold (1 - IoU) in Ultralytics config (0.8 -> min_iou = 0.2)
    const double min_iou_high = std::clamp(1.0 - config_.match_thresh, 0.05, 0.95);
    const double min_iou_low = std::max(0.25, min_iou_high);

    std::vector<bool> matched_tracks(tracks_.size(), false);
    std::vector<bool> matched_high(high_dets.size(), false);
    std::vector<BoundingBox> high_boxes;
    high_boxes.reserve(high_dets.size());
    for (const auto& d : high_dets) {
        high_boxes.push_back(d.box);
    }

    // Stage 1: associate high-confidence detections to existing tracks
    const auto high_matches = greedy_iou_match(
        track_boxes, high_boxes, min_iou_high, matched_tracks, matched_high);
    for (const auto& [t_idx, d_idx] : high_matches) {
        update_track_state(tracks_[t_idx], high_dets[d_idx]);
    }

    // Stage 2: associate remaining active tracks with low-confidence detections
    std::vector<bool> active_only_blocked(tracks_.size(), false);
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        if (matched_tracks[i] || tracks_[i].state != InternalTrackState::Tracked) {
            active_only_blocked[i] = true;
        }
    }
    std::vector<bool> matched_low(low_dets.size(), false);
    std::vector<BoundingBox> low_boxes;
    low_boxes.reserve(low_dets.size());
    for (const auto& d : low_dets) {
        low_boxes.push_back(d.box);
    }
    const auto low_matches = greedy_iou_match(
        track_boxes, low_boxes, min_iou_low, active_only_blocked, matched_low);
    for (const auto& [t_idx, d_idx] : low_matches) {
        matched_tracks[t_idx] = true;
        update_track_state(tracks_[t_idx], low_dets[d_idx]);
    }

    // Mark unmatched tracks as Lost and prune expired tracks beyond track_buffer
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        if (!matched_tracks[i]) {
            tracks_[i].state = InternalTrackState::Lost;
            if (tracks_[i].frames_since_update > config_.track_buffer) {
                tracks_[i].state = InternalTrackState::Removed;
            }
        }
    }
    tracks_.erase(
        std::remove_if(tracks_.begin(), tracks_.end(), [](const KalmanBoxTrack& t) {
            return t.state == InternalTrackState::Removed;
        }),
        tracks_.end());

    // Initialize new tracks for unmatched high-confidence detections >= new_track_thresh
    for (std::size_t d = 0; d < high_dets.size(); ++d) {
        if (matched_high[d]) {
            continue;
        }
        if (high_dets[d].confidence < config_.new_track_thresh) {
            continue;
        }
        KalmanBoxTrack new_track;
        new_track.track_id = next_track_id_++;
        new_track.box = high_dets[d].box;
        new_track.confidence = high_dets[d].confidence;
        new_track.hit_count = 1;
        new_track.age = 1;
        new_track.frames_since_update = 0;
        new_track.state = InternalTrackState::Tracked;
        tracks_.push_back(new_track);
    }

    std::vector<TrackedPerson> output;
    for (const auto& t : tracks_) {
        if (t.state != InternalTrackState::Tracked) {
            continue;
        }
        if (t.confidence < config_.conf_thresh) {
            continue;
        }
        if (t.hit_count < config_.min_track_hits) {
            continue;
        }
        TrackedPerson person;
        person.track_id = t.track_id;
        person.box = t.box;
        person.confidence = t.confidence;
        person.hit_count = t.hit_count;
        person.vx = t.vx;
        person.vy = t.vy;
        output.push_back(person);
    }
    std::sort(output.begin(), output.end(), [](const TrackedPerson& a, const TrackedPerson& b) {
        return a.track_id < b.track_id;
    });
    return output;
}

std::vector<TrackedPerson> ByteTrackManager::active_tracks() const {
    return last_tracks_;
}

std::vector<int> ByteTrackManager::active_track_ids() const {
    std::vector<int> ids;
    ids.reserve(last_tracks_.size());
    for (const auto& t : last_tracks_) {
        if (t.track_id >= 0) {
            ids.push_back(t.track_id);
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

void ByteTrackManager::reset() {
    next_track_id_ = 1;
    passthrough_hits_.clear();
    tracks_.clear();
    last_tracks_.clear();
}

} // namespace safelens::people_counting
