#pragma once

#include "people_counting/bytetrack_manager.hpp"
#include "people_counting/counting_types.hpp"
#include "people_counting/line_counter.hpp"
#include "people_counting/occupancy_manager.hpp"
#include "people_counting/zone_engine.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace safelens::people_counting {

/**
 * Main C++ People Counting coordinator.
 *
 * Maintains isolated per-camera state (tracker, line counter, polygon zone
 * engine, unique-person counter) protected by per-camera mutexes while
 * aggregating occupancy safely across cameras via OccupancyManager.
 */
class PeopleCountingProcessor {
public:
    PeopleCountingProcessor();
    explicit PeopleCountingProcessor(const PeopleCountingConfig& config);
    ~PeopleCountingProcessor();

    PeopleCountingProcessor(const PeopleCountingProcessor&) = delete;
    PeopleCountingProcessor& operator=(const PeopleCountingProcessor&) = delete;

    bool initialize(const PeopleCountingConfig& config);
    bool initialize();

    void start();
    void stop();
    bool is_running() const noexcept { return running_.load(); }

    void configure_camera(const CameraCountingConfig& camera_config);
    void remove_camera(const std::string& camera_id);
    bool has_camera(const std::string& camera_id) const;

    CountingResult process(
        const std::string& camera_id,
        const std::vector<Detection>& detections,
        std::int64_t timestamp_ms = -1,
        int frame_width = 0,
        int frame_height = 0,
        std::uint64_t frame_id = 0);

    void release_track(const std::string& camera_id, int track_id);
    void reset_camera(const std::string& camera_id);
    void cleanup();
    void shutdown();

    OccupancySnapshot get_camera_snapshot(const std::string& camera_id) const;
    AggregatedOccupancy get_aggregated_occupancy() const;
    std::string last_persistence_error() const;
    void flush_persistence();
    std::vector<CountingEvent> get_events(
        const std::string& camera_id,
        std::size_t limit = 1000) const;
    DailyOccupancySummary get_daily_summary(
        const std::string& camera_id,
        const std::string& reporting_date = "") const;
    std::string get_reporting_date(
        const std::string& camera_id,
        std::int64_t timestamp_ms) const;
    AggregatedDailyOccupancySummary get_aggregated_daily_summary(
        const std::string& reporting_date = "") const;

private:
    struct ArbitrationRecord {
        double last_entry_sec = -1e9;
        double last_exit_sec = -1e9;
    };

    struct CameraContext {
        std::mutex mutex{};
        CameraCountingConfig config{};
        std::unique_ptr<ByteTrackManager> tracker{};
        std::vector<std::unique_ptr<LineCounter>> line_counters{};
        std::unique_ptr<ZoneEngine> zone_engine{};
        std::unique_ptr<UniquePersonCounter> unique_counter{};
        std::unordered_map<int, ArbitrationRecord> arbitration{};
        std::uint64_t last_frame_id = 0;
        bool has_last_frame_id = false;
    };

    std::shared_ptr<CameraContext> get_or_create_camera(const std::string& camera_id);
    std::shared_ptr<CameraContext> find_camera(const std::string& camera_id) const;
    static std::shared_ptr<CameraContext> build_camera_context(const CameraCountingConfig& cfg);

    bool should_suppress_for_arbitration(
        CameraContext& ctx,
        int track_id,
        bool is_entry,
        double now_sec) const;
    void record_arbitration(
        CameraContext& ctx,
        int track_id,
        bool is_entry,
        double now_sec);

    PeopleCountingConfig config_{};
    mutable std::mutex registry_mutex_{};
    std::unordered_map<std::string, std::shared_ptr<CameraContext>> cameras_{};
    std::unique_ptr<OccupancyManager> occupancy_manager_{};
    std::atomic<bool> initialized_{false};
    std::atomic<bool> running_{false};
};

} // namespace safelens::people_counting
