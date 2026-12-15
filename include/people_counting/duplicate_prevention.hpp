#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace safelens::people_counting {

/**
 * Port of Python counting/duplicate_prevention.py (DuplicatePrevention).
 *
 * Prevents repeated counting of the same crossing/region event within a
 * configurable cooldown window, scoped per track_id (and optional scope key
 * such as "line" or "region:<id>").
 */
class DuplicatePrevention {
public:
    explicit DuplicatePrevention(double cooldown_seconds = 3.0);

    bool is_duplicate(
        int track_id,
        const std::string& event_type,
        double now_seconds = -1.0,
        const std::string& scope = "") const;

    void mark_counted(
        int track_id,
        const std::string& event_type,
        double now_seconds = -1.0,
        const std::string& scope = "");

    bool allow_crossing(
        int track_id,
        const std::string& event_type,
        double now_seconds = -1.0,
        const std::string& scope = "");

    void mark_seen(const std::vector<int>& active_track_ids);
    void mark_missing(int track_id, double now_seconds = -1.0);
    std::vector<int> prune_missing(
        double lost_track_seconds = 1.0,
        double now_seconds = -1.0);

    void release_track(int track_id);
    void reset();

    double cooldown_seconds() const noexcept { return cooldown_seconds_; }

private:
    struct TrackEventRecord {
        std::string latest_event{};
        std::unordered_map<std::string, double> event_timestamps{};
    };

    static double resolve_now(double now_seconds);
    static std::string make_key(int track_id, const std::string& scope);
    static std::string normalize_event(const std::string& event_type);

    double cooldown_seconds_ = 3.0;
    std::unordered_map<std::string, TrackEventRecord> counted_at_{};
    std::unordered_map<int, double> missing_since_{};
};

} // namespace safelens::people_counting
