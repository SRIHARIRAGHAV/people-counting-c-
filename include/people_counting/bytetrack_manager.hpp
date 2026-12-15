#pragma once

#include "people_counting/counting_types.hpp"

#include <unordered_map>
#include <vector>

namespace safelens::people_counting {

/**
 * Per-camera tracking manager matching Python ByteTrackManager semantics.
 *
 * Integration modes:
 *  - Case A: Host (SafeLensAI) supplies detections with valid track_id >= 0.
 *    Track IDs are preserved and filtered without running duplicate tracking.
 *  - Case B: Host supplies detections without track IDs (track_id < 0).
 *    Runs a built-in two-stage ByteTrack-compatible Kalman/IoU tracker.
 */
class ByteTrackManager {
public:
    explicit ByteTrackManager(const TrackerConfig& config = TrackerConfig{});

    std::vector<TrackedPerson> update(
        const std::vector<Detection>& detections,
        int frame_width = 0,
        int frame_height = 0);

    void validate_external_tracking_ids(
        const std::vector<Detection>& detections) const;

    bool passes_geometric_filter(
        const BoundingBox& box,
        int frame_width,
        int frame_height) const noexcept;

    std::vector<TrackedPerson> active_tracks() const;
    std::vector<int> active_track_ids() const;

    void reset();

    const TrackerConfig& config() const noexcept { return config_; }

private:
    enum class InternalTrackState {
        Tracked = 0,
        Lost = 1,
        Removed = 2
    };

    struct KalmanBoxTrack {
        int track_id = -1;
        BoundingBox box{};
        double confidence = 0.0;
        double vx = 0.0;
        double vy = 0.0;
        double vw = 0.0;
        double vh = 0.0;
        int hit_count = 1;
        int age = 1;
        int frames_since_update = 0;
        InternalTrackState state = InternalTrackState::Tracked;
    };

    std::vector<TrackedPerson> passthrough_tracks(
        const std::vector<Detection>& detections,
        int frame_width,
        int frame_height);

    std::vector<TrackedPerson> run_bytetrack(
        const std::vector<Detection>& detections,
        int frame_width,
        int frame_height);

    void predict_track(KalmanBoxTrack& track) const noexcept;
    void update_track_state(KalmanBoxTrack& track, const Detection& det) noexcept;

    TrackerConfig config_{};
    int next_track_id_ = 1;
    std::unordered_map<int, int> passthrough_hits_{};
    std::vector<KalmanBoxTrack> tracks_{};
    std::vector<TrackedPerson> last_tracks_{};
};

} // namespace safelens::people_counting
