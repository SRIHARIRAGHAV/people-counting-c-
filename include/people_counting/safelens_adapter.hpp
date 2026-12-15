#pragma once

#include "people_counting/counting_types.hpp"
#include "people_counting/people_counting_processor.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef PEOPLE_COUNTING_WITH_OPENCV
#include <opencv2/core.hpp>
#endif

namespace safelens::people_counting {

/**
 * Integration adapter mirroring SafeLensAI's verified PostProcessor pattern
 * (as documented in SafeLensAI_Design_Document_updated.docx for
 * IntrusionPostProcessor and AbsencePostProcessor).
 *
 * Host Integration Contract:
 *  - SafeLensAI's PipelineManager + FrameScheduler + ModelRouter + BatchBuilder
 *    + InferenceWorker run YOLO11 inference once and dispatch per-frame person
 *    detections (Case B: without track_id, or Case A: with track_id) to this
 *    PostProcessor via process().
 *  - This adapter does NOT own RTSP capture, FrameScheduler, ModelRouter, or
 *    YOLO inference.
 *  - When SafeLensAI's host headers (EventRecord, EventSyncManager, PostProcessor
 *    base class) are linked, register an EventCallback via set_event_callback()
 *    to forward counting events into EventSyncManager / SQLiteStore.
 */
class SafeLensPeopleCountingPostProcessor {
public:
    struct SafeLensEventPayload {
        std::string event_id{};
        std::string event_type{};     // "PEOPLE_ENTRY", "PEOPLE_EXIT", "ZONE_ENTER", "ZONE_EXIT"
        std::string camera_id{};
        std::string timestamp_iso{};  // UTC ISO 8601 (YYYY-MM-DDTHH:MM:SS.mmmZ)
        std::string json_payload{};
        CountingEvent raw_event{};
        OccupancySnapshot camera_occupancy{};
        AggregatedOccupancy aggregated_occupancy{};
    };

    using EventCallback = std::function<void(const SafeLensEventPayload&)>;
    using SnapshotCallback = std::function<void(const OccupancySnapshot&, const AggregatedOccupancy&)>;

    SafeLensPeopleCountingPostProcessor();
    ~SafeLensPeopleCountingPostProcessor();

    bool initialize(const std::string& json_config_path);
    bool initialize(const PeopleCountingConfig& config);

    void start();
    void stop();
    void shutdown();

    // Matches IntrusionPostProcessor / AbsencePostProcessor zone/line setup APIs
    void set_line_zone(
        const std::string& camera_id,
        Point2f point_a,
        Point2f point_b,
        CrossingDirection entry_direction = CrossingDirection::AtoB,
        CrossingDirection exit_direction = CrossingDirection::BtoA);

    void add_polygon_zone(
        const std::string& camera_id,
        const PolygonRegionConfig& region);

    void configure_camera(const CameraCountingConfig& config);

    // Core per-frame entry point invoked by SafeLensAI InferenceWorker / PostProcessor dispatch
    CountingResult process(
        const std::string& camera_id,
        const std::vector<Detection>& detections,
        int frame_width = 0,
        int frame_height = 0,
        std::int64_t timestamp_ms = -1,
        std::uint64_t frame_id = 0);

#ifdef PEOPLE_COUNTING_WITH_OPENCV
    CountingResult process(
        const std::string& camera_id,
        const cv::Mat& frame,
        const std::vector<Detection>& detections,
        std::int64_t timestamp_ms = -1,
        std::uint64_t frame_id = 0);
#endif

    void set_event_callback(EventCallback cb);
    void set_snapshot_callback(SnapshotCallback cb);

    void reset_camera(const std::string& camera_id);
    OccupancySnapshot get_camera_occupancy(const std::string& camera_id) const;
    AggregatedOccupancy get_aggregated_occupancy() const;
    DailyOccupancySummary get_daily_summary(
        const std::string& camera_id,
        const std::string& reporting_date = "") const;
    std::string get_reporting_date(
        const std::string& camera_id,
        std::int64_t timestamp_ms) const;
    AggregatedDailyOccupancySummary get_aggregated_daily_summary(
        const std::string& reporting_date = "") const;
    std::string last_persistence_error() const;
    void flush_persistence();

    static std::string map_to_safelens_event_type(CountingEventType type);

private:
    void dispatch_callbacks(const CountingResult& result);

    PeopleCountingProcessor processor_{};
    mutable std::mutex config_mutex_{};
    std::unordered_map<std::string, CameraCountingConfig> camera_configs_{};
    mutable std::mutex callback_mutex_{};
    EventCallback event_callback_{};
    SnapshotCallback snapshot_callback_{};
};

} // namespace safelens::people_counting
