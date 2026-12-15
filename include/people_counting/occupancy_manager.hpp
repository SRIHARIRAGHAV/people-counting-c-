#pragma once

#include "people_counting/counting_types.hpp"

#include <cstdint>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef PEOPLE_COUNTING_WITH_SQLITE
struct sqlite3;
#endif

namespace safelens::people_counting {

struct TimeZoneInfo;

/**
 * Port of Python counting/unique_person_counter.py (UniquePersonCounter).
 */
class UniquePersonCounter {
public:
    explicit UniquePersonCounter(int track_buffer = 30);

    int update(const std::vector<int>& valid_track_ids);
    int process_tracks(const std::vector<TrackedPerson>& tracks);
    int unique_count() const noexcept { return unique_count_; }
    void reset();

private:
    int track_buffer_ = 30;
    std::unordered_set<int> counted_track_ids_{};
    std::unordered_set<int> active_track_ids_{};
    std::unordered_map<int, int> missing_frames_{};
    int unique_count_ = 0;
};

/**
 * Thread-safe occupancy state manager across multiple cameras and regions.
 *
 * Enforces the business rule:
 *   Current Occupancy = Opening Occupancy + Total Entries - Total Exits
 * Clamped to >= 0 unless allow_negative_occupancy is explicitly enabled.
 */
class OccupancyManager {
public:
    explicit OccupancyManager(std::string persistence_path = "");
    ~OccupancyManager();

    OccupancyManager(const OccupancyManager&) = delete;
    OccupancyManager& operator=(const OccupancyManager&) = delete;

    void register_camera(
        const std::string& camera_id,
        int opening_occupancy = 0,
        bool allow_negative_occupancy = false,
        bool session_only = false,
        DailyReportingConfig daily_reporting = {});

    void remove_camera(const std::string& camera_id);

    std::optional<CountingEvent> record_event(
        const std::string& camera_id,
        int track_id,
        CountingEventType event_type,
        EventSource source = EventSource::Line,
        CrossingDirection direction = CrossingDirection::None,
        const std::string& region_id = "",
        std::int64_t timestamp_ms = 0,
        const std::string& event_id = "",
        const std::string& dedup_key = "",
        const std::string& line_id = "");

    void update_camera_active_tracks(
        const std::string& camera_id,
        const std::vector<int>& active_track_ids,
        int unique_people_count);

    void update_region_state(
        const std::string& camera_id,
        const RegionOccupancyState& region_state);

    OccupancySnapshot get_camera_snapshot(const std::string& camera_id) const;
    AggregatedOccupancy get_aggregated_occupancy() const;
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

    std::string last_persistence_error() const;
    void flush_persistence() const;

    void reset_camera(const std::string& camera_id, int opening_occupancy = -1);
    void reset_all();

private:
    struct CameraLedger {
        std::string camera_id{};
        int opening_occupancy = 0;
        int total_entries = 0;
        int total_exits = 0;
        int session_entries = 0;
        int session_exits = 0;
        bool allow_negative = false;
        bool session_only = false;
        DailyReportingConfig daily_reporting{};
        std::shared_ptr<const TimeZoneInfo> reporting_timezone{};
        int reporting_reset_minutes = 0;
        std::vector<int> active_track_ids{};
        int unique_people_count = 0;
        std::unordered_map<std::string, RegionOccupancyState> regions{};
        std::deque<CountingEvent> events{};
        std::unordered_set<std::string> seen_event_ids{};
        std::unordered_set<std::string> seen_dedup_keys{};
    };

    struct PersistenceState {
        std::string camera_id{};
        int opening_occupancy = 0;
        int total_entries = 0;
        int total_exits = 0;
        bool session_only = false;
        std::string reporting_date{};
    };

    struct PersistenceCommand {
        enum class Kind {
            PersistEvent,
            PersistCamera,
            ResetCamera,
            ResetAll
        };

        Kind kind = Kind::PersistCamera;
        CountingEvent event{};
        PersistenceState state{};
    };

    static int compute_current(
        int opening,
        int entries,
        int exits,
        bool allow_negative) noexcept;

    OccupancySnapshot build_snapshot_locked(const CameraLedger& ledger) const;
    std::string generate_event_id_locked();
    static std::string reporting_date_for(
        const CameraLedger& ledger,
        std::int64_t timestamp_ms);
    DailyOccupancySummary build_daily_summary_locked(
        const CameraLedger& ledger,
        const std::string& reporting_date) const;

    mutable std::mutex mutex_{};
    mutable std::mutex persistence_mutex_{};
    mutable std::condition_variable persistence_cv_{};
    mutable std::deque<PersistenceCommand> persistence_queue_{};
    std::thread persistence_thread_{};
    bool stop_persistence_ = false;
    mutable bool persistence_busy_ = false;
    std::string persistence_error_{};
    std::string persistence_path_{};
    std::unordered_map<std::string, CameraLedger> cameras_{};
    std::uint64_t event_sequence_ = 0;

#ifdef PEOPLE_COUNTING_WITH_SQLITE
    sqlite3* database_ = nullptr;
    void initialize_persistence();
    void close_persistence() noexcept;
    void load_persisted_camera(CameraLedger& ledger);
    void start_persistence_worker();
    void stop_persistence_worker() noexcept;
    void enqueue_persistence(PersistenceCommand command);
    void persistence_worker_loop();
    void process_persistence_command(const PersistenceCommand& command);
    void persist_camera_state(const PersistenceState& state);
    void persist_event_and_state(
        const CountingEvent& event,
        const PersistenceState& state);
    void reset_persisted_camera(const PersistenceState& state);
    void reset_persisted_all();
#endif
};

} // namespace safelens::people_counting
