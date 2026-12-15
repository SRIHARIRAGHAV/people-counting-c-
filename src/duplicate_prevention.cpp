#include "people_counting/duplicate_prevention.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace safelens::people_counting {

DuplicatePrevention::DuplicatePrevention(double cooldown_seconds)
    : cooldown_seconds_(std::max(0.0, cooldown_seconds)) {}

double DuplicatePrevention::resolve_now(double now_seconds) {
    if (now_seconds >= 0.0) {
        return now_seconds;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<double>(now).count();
}

std::string DuplicatePrevention::make_key(int track_id, const std::string& scope) {
    if (scope.empty()) {
        return std::to_string(track_id);
    }
    return std::to_string(track_id) + "|" + scope;
}

std::string DuplicatePrevention::normalize_event(const std::string& event_type) {
    std::string normalized = event_type;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return normalized;
}

bool DuplicatePrevention::is_duplicate(
    int track_id,
    const std::string& event_type,
    double now_seconds,
    const std::string& scope) const {
    const double current = resolve_now(now_seconds);
    const std::string normalized = normalize_event(event_type);
    const std::string key = make_key(track_id, scope);

    auto rec_it = counted_at_.find(key);
    if (rec_it == counted_at_.end()) {
        return false;
    }
    const auto& record = rec_it->second;
    if (record.latest_event != normalized) {
        return false;
    }
    auto ts_it = record.event_timestamps.find(normalized);
    if (ts_it == record.event_timestamps.end()) {
        return false;
    }
    return (current - ts_it->second) < cooldown_seconds_;
}

void DuplicatePrevention::mark_counted(
    int track_id,
    const std::string& event_type,
    double now_seconds,
    const std::string& scope) {
    const double current = resolve_now(now_seconds);
    const std::string normalized = normalize_event(event_type);
    const std::string key = make_key(track_id, scope);

    auto& record = counted_at_[key];
    record.event_timestamps[normalized] = current;
    record.latest_event = normalized;
}

bool DuplicatePrevention::allow_crossing(
    int track_id,
    const std::string& event_type,
    double now_seconds,
    const std::string& scope) {
    const double current = resolve_now(now_seconds);
    if (is_duplicate(track_id, event_type, current, scope)) {
        return false;
    }
    mark_counted(track_id, event_type, current, scope);
    return true;
}

void DuplicatePrevention::mark_seen(const std::vector<int>& active_track_ids) {
    std::unordered_set<int> active(active_track_ids.begin(), active_track_ids.end());
    for (auto it = missing_since_.begin(); it != missing_since_.end();) {
        if (active.find(it->first) != active.end()) {
            it = missing_since_.erase(it);
        } else {
            ++it;
        }
    }
}

void DuplicatePrevention::mark_missing(int track_id, double now_seconds) {
    const double current = resolve_now(now_seconds);
    missing_since_.emplace(track_id, current);
}

std::vector<int> DuplicatePrevention::prune_missing(
    double lost_track_seconds,
    double now_seconds) {
    const double current = resolve_now(now_seconds);
    std::vector<int> released;
    for (auto it = missing_since_.begin(); it != missing_since_.end();) {
        if ((current - it->second) >= lost_track_seconds) {
            const int track_id = it->first;
            released.push_back(track_id);
            it = missing_since_.erase(it);
            release_track(track_id);
        } else {
            ++it;
        }
    }
    return released;
}

void DuplicatePrevention::release_track(int track_id) {
    missing_since_.erase(track_id);
    const std::string exact_prefix = std::to_string(track_id);
    const std::string scoped_prefix = exact_prefix + "|";
    for (auto it = counted_at_.begin(); it != counted_at_.end();) {
        if (it->first == exact_prefix ||
            it->first.compare(0, scoped_prefix.size(), scoped_prefix) == 0) {
            it = counted_at_.erase(it);
        } else {
            ++it;
        }
    }
}

void DuplicatePrevention::reset() {
    counted_at_.clear();
    missing_since_.clear();
}

} // namespace safelens::people_counting
