#include "people_counting/occupancy_manager.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>

#ifdef PEOPLE_COUNTING_WITH_SQLITE
#include <sqlite3.h>
#endif

namespace safelens::people_counting {

struct TimeZoneInfo {
    struct TypeInfo {
        int offset_seconds = 0;
    };

    std::vector<std::int64_t> transitions{};
    std::vector<std::uint8_t> transition_types{};
    std::vector<TypeInfo> types{};

    int offset_for(std::int64_t timestamp_seconds) const {
        if (transitions.empty()) {
            return types.empty() ? 0 : types.front().offset_seconds;
        }
        const auto upper = std::upper_bound(
            transitions.begin(), transitions.end(), timestamp_seconds);
        if (upper == transitions.begin()) {
            return types.empty() ? 0 : types.front().offset_seconds;
        }
        const std::size_t type_index =
            transition_types[static_cast<std::size_t>(upper - transitions.begin() - 1)];
        return type_index < types.size() ? types[type_index].offset_seconds : 0;
    }
};

UniquePersonCounter::UniquePersonCounter(int track_buffer)
    : track_buffer_(std::max(1, track_buffer)) {}

int UniquePersonCounter::update(const std::vector<int>& valid_track_ids) {
    std::unordered_set<int> valid_ids;
    for (int id : valid_track_ids) {
        if (id >= 0) {
            valid_ids.insert(id);
        }
    }

    for (int id : valid_ids) {
        if (counted_track_ids_.insert(id).second) {
            unique_count_ += 1;
        }
        missing_frames_.erase(id);
    }

    for (int id : active_track_ids_) {
        if (valid_ids.find(id) == valid_ids.end()) {
            missing_frames_[id] = 1;
        }
    }

    for (auto it = missing_frames_.begin(); it != missing_frames_.end();) {
        const int id = it->first;
        if (valid_ids.find(id) == valid_ids.end() &&
            active_track_ids_.find(id) == active_track_ids_.end()) {
            it->second += 1;
        }
        if (it->second >= track_buffer_) {
            counted_track_ids_.erase(id);
            it = missing_frames_.erase(it);
        } else {
            ++it;
        }
    }

    active_track_ids_ = std::move(valid_ids);
    return unique_count_;
}

int UniquePersonCounter::process_tracks(const std::vector<TrackedPerson>& tracks) {
    std::vector<int> ids;
    ids.reserve(tracks.size());
    for (const auto& t : tracks) {
        if (t.track_id >= 0) {
            ids.push_back(t.track_id);
        }
    }
    return update(ids);
}

void UniquePersonCounter::reset() {
    counted_track_ids_.clear();
    active_track_ids_.clear();
    missing_frames_.clear();
    unique_count_ = 0;
}

OccupancyManager::OccupancyManager(std::string persistence_path)
    : persistence_path_(std::move(persistence_path)) {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    if (!persistence_path_.empty()) {
        initialize_persistence();
        start_persistence_worker();
    }
#endif
}

OccupancyManager::~OccupancyManager() {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    stop_persistence_worker();
    close_persistence();
#endif
}

namespace {
std::uint32_t read_u32_be(const std::vector<unsigned char>& bytes, std::size_t offset) {
    if (offset + 4 > bytes.size()) {
        throw std::runtime_error("Invalid timezone database.");
    }
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::int32_t read_i32_be(const std::vector<unsigned char>& bytes, std::size_t offset) {
    return static_cast<std::int32_t>(read_u32_be(bytes, offset));
}

std::int64_t read_i64_be(const std::vector<unsigned char>& bytes, std::size_t offset) {
    if (offset + 8 > bytes.size()) {
        throw std::runtime_error("Invalid timezone database.");
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8U) | bytes[offset + i];
    }
    return static_cast<std::int64_t>(value);
}

std::shared_ptr<TimeZoneInfo> parse_timezone_file(
    const std::vector<unsigned char>& bytes) {
    if (bytes.size() < 44 ||
        bytes[0] != 'T' || bytes[1] != 'Z' || bytes[2] != 'i' || bytes[3] != 'f') {
        throw std::runtime_error(
            "Invalid timezone header: size=" + std::to_string(bytes.size()) +
            ", magic=" +
            (bytes.size() >= 4
                 ? std::string(reinterpret_cast<const char*>(bytes.data()), 4)
                 : ""));
    }

    const std::array<std::size_t, 6> counts{
        read_u32_be(bytes, 20),
        read_u32_be(bytes, 24),
        read_u32_be(bytes, 28),
        read_u32_be(bytes, 32),
        read_u32_be(bytes, 36),
        read_u32_be(bytes, 40),
    };
    const std::size_t first_section_size =
        counts[3] * 4 + counts[3] + counts[4] * 6 + counts[5] +
        counts[2] * 8 + counts[1] + counts[0];
    std::size_t section_offset = 44;
    bool use_extended = bytes[4] == '2' || bytes[4] == '3' || bytes[4] == '4';
    if (use_extended) {
        if (section_offset + first_section_size + 44 > bytes.size()) {
            throw std::runtime_error("Invalid timezone database.");
        }
        section_offset += first_section_size;
    }

    const std::array<std::size_t, 6> section_counts{
        read_u32_be(bytes, section_offset + 20),
        read_u32_be(bytes, section_offset + 24),
        read_u32_be(bytes, section_offset + 28),
        read_u32_be(bytes, section_offset + 32),
        read_u32_be(bytes, section_offset + 36),
        read_u32_be(bytes, section_offset + 40),
    };
    const bool extended = use_extended;
    const std::size_t transition_size = extended ? 8 : 4;
    const std::size_t transition_count = section_counts[3];
    const std::size_t type_count = section_counts[4];
    const std::size_t char_count = section_counts[5];
    std::size_t offset = section_offset + 44;
    if (offset + transition_count * transition_size +
            transition_count + type_count * 6 + char_count > bytes.size()) {
        throw std::runtime_error(
            "Invalid timezone database section: offset=" + std::to_string(offset) +
            ", required=" +
            std::to_string(transition_count * transition_size + transition_count +
                           type_count * 6 + char_count) +
            ", size=" + std::to_string(bytes.size()) + ".");
    }

    auto result = std::make_shared<TimeZoneInfo>();
    result->transitions.reserve(transition_count);
    for (std::size_t i = 0; i < transition_count; ++i) {
        result->transitions.push_back(
            extended
                ? read_i64_be(bytes, offset + i * transition_size)
                : static_cast<std::int64_t>(
                      static_cast<std::int32_t>(read_u32_be(bytes, offset + i * 4))));
    }
    offset += transition_count * transition_size;
    result->transition_types.assign(
        bytes.begin() + static_cast<std::ptrdiff_t>(offset),
        bytes.begin() + static_cast<std::ptrdiff_t>(offset + transition_count));
    offset += transition_count;

    result->types.reserve(type_count);
    for (std::size_t i = 0; i < type_count; ++i) {
        TimeZoneInfo::TypeInfo type;
        type.offset_seconds = read_i32_be(bytes, offset + i * 6);
        result->types.push_back(type);
    }
    return result;
}

std::shared_ptr<const TimeZoneInfo> load_timezone(const std::string& timezone_name) {
    if (timezone_name == "UTC" || timezone_name == "GMT" ||
        timezone_name == "Etc/UTC" || timezone_name == "Etc/GMT") {
        auto timezone = std::make_shared<TimeZoneInfo>();
        timezone->types.push_back(TimeZoneInfo::TypeInfo{0});
        return timezone;
    }
    if (timezone_name.empty() ||
        timezone_name.front() == '/' ||
        timezone_name.find("..") != std::string::npos) {
        throw std::runtime_error("Invalid reporting timezone: " + timezone_name);
    }

    const std::array<std::filesystem::path, 3> roots{
        "/usr/share/zoneinfo",
        "/usr/share/lib/zoneinfo",
        "/usr/lib/zoneinfo",
    };
    for (const auto& root : roots) {
        const auto path = root / timezone_name;
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            continue;
        }
        std::vector<unsigned char> bytes(
            (std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>());
        if (!input.good() && !input.eof()) {
            throw std::runtime_error("Failed to read reporting timezone: " + timezone_name);
        }
        try {
            return parse_timezone_file(bytes);
        } catch (const std::runtime_error& exc) {
            throw std::runtime_error(
                "Invalid timezone database '" + path.string() + "': " + exc.what());
        }
    }
    if (timezone_name == "Asia/Kolkata") {
        auto timezone = std::make_shared<TimeZoneInfo>();
        timezone->types.push_back(TimeZoneInfo::TypeInfo{5 * 3600 + 30 * 60});
        return timezone;
    }
    throw std::runtime_error("Timezone data is unavailable for '" + timezone_name + "'.");
}

int parse_reset_minutes(const std::string& reset_time) {
    if (reset_time.size() != 5 || reset_time[2] != ':') {
        throw std::runtime_error("daily_reset.reset_time must use HH:MM format.");
    }
    for (std::size_t i = 0; i < reset_time.size(); ++i) {
        if (i != 2 && !std::isdigit(static_cast<unsigned char>(reset_time[i]))) {
            throw std::runtime_error("daily_reset.reset_time must use HH:MM format.");
        }
    }
    const int hour = (reset_time[0] - '0') * 10 + (reset_time[1] - '0');
    const int minute = (reset_time[3] - '0') * 10 + (reset_time[4] - '0');
    if (hour > 23 || minute > 59) {
        throw std::runtime_error("daily_reset.reset_time must use HH:MM format.");
    }
    return hour * 60 + minute;
}

bool parse_fixed_uint(
    const std::string& value,
    std::size_t start,
    std::size_t length,
    int& parsed) {
    if (start + length > value.size()) {
        return false;
    }
    parsed = 0;
    for (std::size_t i = start; i < start + length; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(value[i]))) {
            return false;
        }
        parsed = parsed * 10 + (value[i] - '0');
    }
    return true;
}

bool parse_reporting_date(const std::string& value, std::tm& parsed) {
    if (value.size() != 10 || value[4] != '-' || value[7] != '-') {
        return false;
    }
    int year = 0;
    int month = 0;
    int day = 0;
    if (!parse_fixed_uint(value, 0, 4, year) ||
        !parse_fixed_uint(value, 5, 2, month) ||
        !parse_fixed_uint(value, 8, 2, day)) {
        return false;
    }
    parsed = {};
    parsed.tm_year = year - 1900;
    parsed.tm_mon = month - 1;
    parsed.tm_mday = day;
#if defined(_WIN32)
    const std::time_t seconds = _mkgmtime(&parsed);
#else
    const std::time_t seconds = timegm(&parsed);
#endif

    if (seconds == static_cast<std::time_t>(-1)) {
        return false;
    }
    return parsed.tm_year == year - 1900 &&
           parsed.tm_mon == month - 1 &&
           parsed.tm_mday == day;
}
} // namespace

#ifdef PEOPLE_COUNTING_WITH_SQLITE
namespace {

void sqlite_exec(sqlite3* db, const char* sql) {
    char* error = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error != nullptr ? error : "SQLite error";
        sqlite3_free(error);
        throw std::runtime_error(message);
    }
}

bool sqlite_column_exists(sqlite3* db, const char* table, const char* column) {
    sqlite3_stmt* statement = nullptr;
    const std::string sql = "PRAGMA table_info(" + std::string(table) + ")";
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(db));
    }
    bool found = false;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const auto* name = sqlite3_column_text(statement, 1);
        if (name != nullptr && std::string(reinterpret_cast<const char*>(name)) == column) {
            found = true;
            break;
        }
    }
    sqlite3_finalize(statement);
    return found;
}

void sqlite_transaction(sqlite3* db, const char* operation) {
    if (sqlite3_exec(db, operation, nullptr, nullptr, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(db));
    }
}

void bind_text(sqlite3_stmt* statement, int index, const std::string& value) {
    if (sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        sqlite3_finalize(statement);
        throw std::runtime_error("SQLite parameter binding failed");
    }
}

std::string required_sqlite_text(sqlite3_stmt* statement, int index, const char* field) {
    const auto* value = sqlite3_column_text(statement, index);
    if (value == nullptr) {
        throw std::runtime_error(
            std::string("Persisted occupancy data has NULL ") + field + ".");
    }
    return reinterpret_cast<const char*>(value);
}

CountingEventType parse_persisted_event_type(const std::string& value) {
    if (value == "ENTRY") return CountingEventType::Entry;
    if (value == "EXIT") return CountingEventType::Exit;
    if (value == "REGION_ENTER") return CountingEventType::RegionEnter;
    if (value == "REGION_EXIT") return CountingEventType::RegionExit;
    throw std::runtime_error("Persisted occupancy event has unsupported type: " + value);
}

bool parse_iso8601_milliseconds(const std::string& value, std::int64_t& timestamp_ms) {
    if (value.size() < 20 ||
        value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
        value[13] != ':' || value[16] != ':') {
        return false;
    }

    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!parse_fixed_uint(value, 0, 4, year) ||
        !parse_fixed_uint(value, 5, 2, month) ||
        !parse_fixed_uint(value, 8, 2, day) ||
        !parse_fixed_uint(value, 11, 2, hour) ||
        !parse_fixed_uint(value, 14, 2, minute) ||
        !parse_fixed_uint(value, 17, 2, second)) {
        return false;
    }

    std::size_t position = 19;
    int milliseconds = 0;
    if (position < value.size() && value[position] == '.') {
        ++position;
        const std::size_t fraction_start = position;
        while (position < value.size() &&
               std::isdigit(static_cast<unsigned char>(value[position]))) {
            if (position - fraction_start < 3) {
                milliseconds = milliseconds * 10 + (value[position] - '0');
            }
            ++position;
        }
        if (position == fraction_start) {
            return false;
        }
        if (position - fraction_start == 1) {
            milliseconds *= 10;
        } else if (position - fraction_start == 2) {
            milliseconds *= 10;
        }
    }

    int timezone_offset_seconds = 0;
    if (position < value.size()) {
        const char zone_designator = value[position++];
        if (zone_designator == 'Z' || zone_designator == 'z') {
            if (position != value.size()) {
                return false;
            }
        } else if (zone_designator == '+' || zone_designator == '-') {
            if (position + 5 != value.size() || value[position + 2] != ':') {
                return false;
            }
            int offset_hours = 0;
            int offset_minutes = 0;
            if (!parse_fixed_uint(value, position, 2, offset_hours) ||
                !parse_fixed_uint(value, position + 3, 2, offset_minutes) ||
                offset_hours > 23 || offset_minutes > 59) {
                return false;
            }
            const int offset = offset_hours * 3600 + offset_minutes * 60;
            timezone_offset_seconds = zone_designator == '+' ? offset : -offset;
        } else {
            return false;
        }
    }

    std::tm utc{};
    utc.tm_year = year - 1900;
    utc.tm_mon = month - 1;
    utc.tm_mday = day;
    utc.tm_hour = hour;
    utc.tm_min = minute;
    utc.tm_sec = second;
#if defined(_WIN32)
    const std::time_t seconds = _mkgmtime(&utc);
#else
    const std::time_t seconds = timegm(&utc);
#endif
    if (seconds == static_cast<std::time_t>(-1)) {
        return false;
    }
    timestamp_ms =
        static_cast<std::int64_t>(seconds - timezone_offset_seconds) * 1000 +
        milliseconds;
    return true;
}

void backfill_persisted_timestamp_ms(sqlite3* db) {
    sqlite3_stmt* select_statement = nullptr;
    const char* select_sql =
        "SELECT event_id,timestamp FROM occupancy_events WHERE timestamp_ms=0;";
    if (sqlite3_prepare_v2(db, select_sql, -1, &select_statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(db));
    }

    std::vector<std::pair<std::string, std::int64_t>> updates;
    while (sqlite3_step(select_statement) == SQLITE_ROW) {
        const std::string event_id = required_sqlite_text(select_statement, 0, "event_id");
        const std::string timestamp =
            required_sqlite_text(select_statement, 1, "timestamp");
        std::int64_t parsed_timestamp_ms = 0;
        if (parse_iso8601_milliseconds(timestamp, parsed_timestamp_ms)) {
            updates.emplace_back(event_id, parsed_timestamp_ms);
        }
    }
    sqlite3_finalize(select_statement);

    sqlite3_stmt* update_statement = nullptr;
    const char* update_sql =
        "UPDATE occupancy_events SET timestamp_ms=? WHERE event_id=?;";
    if (sqlite3_prepare_v2(db, update_sql, -1, &update_statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(db));
    }
    for (const auto& [event_id, parsed_timestamp_ms] : updates) {
        sqlite3_bind_int64(update_statement, 1, parsed_timestamp_ms);
        bind_text(update_statement, 2, event_id);
        if (sqlite3_step(update_statement) != SQLITE_DONE) {
            sqlite3_finalize(update_statement);
            throw std::runtime_error(sqlite3_errmsg(db));
        }
        sqlite3_reset(update_statement);
        sqlite3_clear_bindings(update_statement);
    }
    sqlite3_finalize(update_statement);
}
}

void OccupancyManager::initialize_persistence() {
    const std::filesystem::path path(persistence_path_);
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    if (sqlite3_open(persistence_path_.c_str(), &database_) != SQLITE_OK) {
        const std::string message = database_ != nullptr ? sqlite3_errmsg(database_) : "SQLite open failed";
        close_persistence();
        throw std::runtime_error(message);
    }
    try {
    sqlite_exec(database_,
        "CREATE TABLE IF NOT EXISTS occupancy_state ("
        "camera_id TEXT PRIMARY KEY, initial_occupancy INTEGER NOT NULL, "
        "total_entries INTEGER NOT NULL, total_exits INTEGER NOT NULL);");
    sqlite_exec(database_,
        "CREATE TABLE IF NOT EXISTS occupancy_events ("
        "event_id TEXT PRIMARY KEY, camera_id TEXT NOT NULL, track_id INTEGER NOT NULL, "
        "event_type TEXT NOT NULL, timestamp TEXT NOT NULL, occupancy INTEGER NOT NULL, "
        "dedup_key TEXT, reporting_date TEXT NOT NULL DEFAULT '', "
        "region_id TEXT NOT NULL DEFAULT '', source TEXT NOT NULL DEFAULT 'line', "
        "direction TEXT NOT NULL DEFAULT 'none', timestamp_ms INTEGER NOT NULL DEFAULT 0, "
        "line_id TEXT NOT NULL DEFAULT '');");
    if (!sqlite_column_exists(database_, "occupancy_events", "dedup_key")) {
        sqlite_exec(database_, "ALTER TABLE occupancy_events ADD COLUMN dedup_key TEXT;");
    }
    if (!sqlite_column_exists(database_, "occupancy_events", "reporting_date")) {
        sqlite_exec(database_,
            "ALTER TABLE occupancy_events ADD COLUMN reporting_date TEXT NOT NULL DEFAULT '';");
    }
    sqlite_exec(
        database_,
        "UPDATE occupancy_events SET reporting_date=substr(timestamp,1,10) "
        "WHERE reporting_date IS NULL OR reporting_date='';");
    const char* event_columns[] = {
        "region_id", "source", "direction", "timestamp_ms", "line_id"
    };
    for (const char* column : event_columns) {
        if (!sqlite_column_exists(database_, "occupancy_events", column)) {
            const std::string definition =
                std::string(column) == "timestamp_ms"
                    ? " INTEGER NOT NULL DEFAULT 0"
                    : " TEXT NOT NULL DEFAULT ''";
            const std::string statement =
                "ALTER TABLE occupancy_events ADD COLUMN " + std::string(column) +
                definition + ";";
            sqlite_exec(database_, statement.c_str());
        }
    }
    backfill_persisted_timestamp_ms(database_);
    sqlite_exec(database_,
        "CREATE UNIQUE INDEX IF NOT EXISTS uq_occupancy_event_dedup "
        "ON occupancy_events(camera_id, dedup_key) WHERE dedup_key IS NOT NULL;");
    sqlite_exec(database_,
        "CREATE INDEX IF NOT EXISTS idx_occupancy_events_camera_timestamp "
        "ON occupancy_events(camera_id, timestamp DESC);");
    sqlite_exec(database_,
        "CREATE INDEX IF NOT EXISTS idx_occupancy_events_camera_timestamp_ms "
        "ON occupancy_events(camera_id, timestamp_ms DESC);");
    } catch (...) {
        close_persistence();
        throw;
    }
}

void OccupancyManager::close_persistence() noexcept {
    if (database_ != nullptr) {
        sqlite3_close(database_);
        database_ = nullptr;
    }
}

void OccupancyManager::load_persisted_camera(CameraLedger& ledger) {
    if (database_ == nullptr) return;
    std::lock_guard<std::mutex> lock(persistence_mutex_);
    sqlite3_stmt* statement = nullptr;
    const char* state_sql = "SELECT initial_occupancy,total_entries,total_exits FROM occupancy_state WHERE camera_id=?";
    if (sqlite3_prepare_v2(database_, state_sql, -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(database_));
    }
    bind_text(statement, 1, ledger.camera_id);
    if (sqlite3_step(statement) == SQLITE_ROW) {
        ledger.opening_occupancy = sqlite3_column_int(statement, 0);
        ledger.total_entries = sqlite3_column_int(statement, 1);
        ledger.total_exits = sqlite3_column_int(statement, 2);
    }
    sqlite3_finalize(statement);

    const char* event_sql =
                            "SELECT event_id,track_id,event_type,timestamp,occupancy,dedup_key,"
                            "region_id,source,direction,timestamp_ms,line_id "
                            "FROM occupancy_events WHERE camera_id=? "
                            "ORDER BY timestamp_ms DESC,timestamp DESC,rowid DESC LIMIT 1000";
    if (sqlite3_prepare_v2(database_, event_sql, -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(database_));
    }
    bind_text(statement, 1, ledger.camera_id);
    while (sqlite3_step(statement) == SQLITE_ROW) {
        CountingEvent event;
        event.event_id = required_sqlite_text(statement, 0, "event_id");
        event.camera_id = ledger.camera_id;
        event.track_id = sqlite3_column_int(statement, 1);
        event.event_type = parse_persisted_event_type(
            required_sqlite_text(statement, 2, "event_type"));
        event.timestamp_iso = required_sqlite_text(statement, 3, "timestamp");
        event.occupancy_after = sqlite3_column_int(statement, 4);
        const auto* dedup = sqlite3_column_text(statement, 5);
        if (dedup != nullptr) {
            event.dedup_key = reinterpret_cast<const char*>(dedup);
            ledger.seen_dedup_keys.insert(event.dedup_key);
        }
        const auto* region = sqlite3_column_text(statement, 6);
        if (region != nullptr) {
            event.region_id = reinterpret_cast<const char*>(region);
        }
        const auto* source = sqlite3_column_text(statement, 7);
        event.source =
            source != nullptr && std::string(reinterpret_cast<const char*>(source)) == "polygon"
                ? EventSource::Polygon
                : EventSource::Line;
        const auto* direction = sqlite3_column_text(statement, 8);
        event.direction = parse_crossing_direction(
            direction != nullptr ? reinterpret_cast<const char*>(direction) : "");
        event.timestamp_ms = sqlite3_column_int64(statement, 9);
        const auto* line = sqlite3_column_text(statement, 10);
        if (line != nullptr) {
            event.line_id = reinterpret_cast<const char*>(line);
        }
        ledger.seen_event_ids.insert(event.event_id);
        if (event.event_id.rfind("evt-", 0) == 0) {
            try {
                const std::uint64_t persisted_sequence =
                    static_cast<std::uint64_t>(std::stoull(event.event_id.substr(4)));
                event_sequence_ = std::max(event_sequence_, persisted_sequence);
            } catch (const std::exception&) {
                // Foreign event IDs are valid; they simply do not advance our sequence.
            }
        }
        ledger.events.push_back(std::move(event));
    }
    sqlite3_finalize(statement);
}

void OccupancyManager::persist_camera_state(const PersistenceState& state) {
    if (database_ == nullptr || state.session_only) return;
    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO occupancy_state(camera_id,initial_occupancy,total_entries,total_exits) "
                      "VALUES(?,?,?,?) ON CONFLICT(camera_id) DO UPDATE SET "
                      "initial_occupancy=excluded.initial_occupancy,total_entries=excluded.total_entries,total_exits=excluded.total_exits";
    if (sqlite3_prepare_v2(database_, sql, -1, &statement, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(database_));
    bind_text(statement, 1, state.camera_id);
    sqlite3_bind_int(statement, 2, state.opening_occupancy);
    sqlite3_bind_int(statement, 3, state.total_entries);
    sqlite3_bind_int(statement, 4, state.total_exits);
    if (sqlite3_step(statement) != SQLITE_DONE) { sqlite3_finalize(statement); throw std::runtime_error(sqlite3_errmsg(database_)); }
    sqlite3_finalize(statement);
}

void OccupancyManager::persist_event_and_state(
    const CountingEvent& event,
    const PersistenceState& state) {
    if (database_ == nullptr) return;
    sqlite_transaction(database_, "BEGIN IMMEDIATE;");
    try {
    sqlite3_stmt* statement = nullptr;
    const char* sql =
        "INSERT INTO occupancy_events("
        "event_id,camera_id,track_id,event_type,timestamp,occupancy,dedup_key,reporting_date,"
        "region_id,source,direction,timestamp_ms,line_id)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)";
    if (sqlite3_prepare_v2(database_, sql, -1, &statement, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(database_));
    bind_text(statement, 1, event.event_id); bind_text(statement, 2, event.camera_id); sqlite3_bind_int(statement, 3, event.track_id);
    bind_text(statement, 4, to_string(event.event_type)); bind_text(statement, 5, event.timestamp_iso); sqlite3_bind_int(statement, 6, event.occupancy_after);
    if (event.dedup_key.empty()) sqlite3_bind_null(statement, 7); else bind_text(statement, 7, event.dedup_key);
    bind_text(statement, 8, state.reporting_date);
    bind_text(statement, 9, event.region_id);
    bind_text(statement, 10, to_string(event.source));
    bind_text(statement, 11, to_string(event.direction));
    sqlite3_bind_int64(statement, 12, event.timestamp_ms);
    bind_text(statement, 13, event.line_id);
    if (sqlite3_step(statement) != SQLITE_DONE) { sqlite3_finalize(statement); throw std::runtime_error(sqlite3_errmsg(database_)); }
    sqlite3_finalize(statement);
    if (!state.session_only) {
        const char* state_sql = "INSERT INTO occupancy_state(camera_id,initial_occupancy,total_entries,total_exits) "
                                "VALUES(?,?,?,?) ON CONFLICT(camera_id) DO UPDATE SET "
                                "initial_occupancy=excluded.initial_occupancy,total_entries=excluded.total_entries,"
                                "total_exits=excluded.total_exits";
        if (sqlite3_prepare_v2(database_, state_sql, -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        bind_text(statement, 1, state.camera_id);
        sqlite3_bind_int(statement, 2, state.opening_occupancy);
        sqlite3_bind_int(statement, 3, state.total_entries);
        sqlite3_bind_int(statement, 4, state.total_exits);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            sqlite3_finalize(statement);
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        sqlite3_finalize(statement);
    }
    sqlite_transaction(database_, "COMMIT;");
    } catch (...) {
        sqlite_transaction(database_, "ROLLBACK;");
        throw;
    }
}

void OccupancyManager::start_persistence_worker() {
    persistence_thread_ = std::thread([this] { persistence_worker_loop(); });
}

void OccupancyManager::stop_persistence_worker() noexcept {
    {
        std::lock_guard<std::mutex> lock(persistence_mutex_);
        stop_persistence_ = true;
    }
    persistence_cv_.notify_all();
    if (persistence_thread_.joinable()) {
        persistence_thread_.join();
    }
}

void OccupancyManager::enqueue_persistence(PersistenceCommand command) {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    if (database_ == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(persistence_mutex_);
        if (!persistence_error_.empty()) {
            return;
        }
        persistence_queue_.push_back(std::move(command));
    }
    persistence_cv_.notify_one();
#else
    (void)command;
#endif
}

void OccupancyManager::persistence_worker_loop() {
    while (true) {
        PersistenceCommand command;
        {
            std::unique_lock<std::mutex> lock(persistence_mutex_);
            persistence_cv_.wait(lock, [this] {
                return stop_persistence_ || !persistence_queue_.empty();
            });
            if (persistence_queue_.empty() && stop_persistence_) {
                return;
            }
            command = std::move(persistence_queue_.front());
            persistence_queue_.pop_front();
            persistence_busy_ = true;
        }
        try {
            process_persistence_command(command);
        } catch (const std::exception& exc) {
            std::lock_guard<std::mutex> lock(persistence_mutex_);
            persistence_error_ = exc.what();
            persistence_queue_.clear();
        } catch (...) {
            std::lock_guard<std::mutex> lock(persistence_mutex_);
            persistence_error_ = "Unknown persistence failure.";
            persistence_queue_.clear();
        }
        {
            std::lock_guard<std::mutex> lock(persistence_mutex_);
            persistence_busy_ = false;
        }
        persistence_cv_.notify_all();
    }
}

void OccupancyManager::process_persistence_command(const PersistenceCommand& command) {
    std::lock_guard<std::mutex> lock(persistence_mutex_);
    switch (command.kind) {
        case PersistenceCommand::Kind::PersistEvent:
            persist_event_and_state(command.event, command.state);
            break;
        case PersistenceCommand::Kind::PersistCamera:
            persist_camera_state(command.state);
            break;
        case PersistenceCommand::Kind::ResetCamera:
            reset_persisted_camera(command.state);
            break;
        case PersistenceCommand::Kind::ResetAll:
            reset_persisted_all();
            break;
    }
}

void OccupancyManager::reset_persisted_camera(const PersistenceState& state) {
    if (database_ == nullptr) return;
    sqlite_transaction(database_, "BEGIN IMMEDIATE;");
    try {
        sqlite3_stmt* statement = nullptr;
        const char* state_sql =
            "UPDATE occupancy_state SET initial_occupancy=?,total_entries=0,total_exits=0 "
            "WHERE camera_id=?";
        if (sqlite3_prepare_v2(database_, state_sql, -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        sqlite3_bind_int(statement, 1, state.opening_occupancy);
        bind_text(statement, 2, state.camera_id);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            sqlite3_finalize(statement);
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        sqlite3_finalize(statement);

        const char* event_sql = "DELETE FROM occupancy_events WHERE camera_id=?";
        if (sqlite3_prepare_v2(database_, event_sql, -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        bind_text(statement, 1, state.camera_id);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            sqlite3_finalize(statement);
            throw std::runtime_error(sqlite3_errmsg(database_));
        }
        sqlite3_finalize(statement);
        sqlite_transaction(database_, "COMMIT;");
    } catch (...) {
        sqlite_transaction(database_, "ROLLBACK;");
        throw;
    }
}

void OccupancyManager::reset_persisted_all() {
    if (database_ == nullptr) return;
    sqlite_transaction(database_, "BEGIN IMMEDIATE;");
    try {
        sqlite_exec(database_, "DELETE FROM occupancy_events;");
        sqlite_exec(database_, "UPDATE occupancy_state SET total_entries=0,total_exits=0;");
        sqlite_transaction(database_, "COMMIT;");
    } catch (...) {
        sqlite_transaction(database_, "ROLLBACK;");
        throw;
    }
}
#endif

int OccupancyManager::compute_current(
    int opening,
    int entries,
    int exits,
    bool allow_negative) noexcept {
    const int value = opening + entries - exits;
    return allow_negative ? value : std::max(0, value);
}

std::string OccupancyManager::reporting_date_for(
    const CameraLedger& ledger,
    std::int64_t timestamp_ms) {
    if (timestamp_ms <= 0) {
        timestamp_ms = current_utc_ms();
    }
    const std::int64_t seconds =
        timestamp_ms / 1000 +
        (ledger.reporting_timezone != nullptr
             ? ledger.reporting_timezone->offset_for(timestamp_ms / 1000)
             : 0);
    std::time_t local_seconds = static_cast<std::time_t>(seconds);
    std::tm local{};
#if defined(_WIN32)
    if (gmtime_s(&local, &local_seconds) != 0) {
        throw std::runtime_error("Failed to calculate reporting date.");
    }
#else
    if (gmtime_r(&local_seconds, &local) == nullptr) {
        throw std::runtime_error("Failed to calculate reporting date.");
    }
#endif
    const int local_seconds_in_day =
        local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
    if (local_seconds_in_day < ledger.reporting_reset_minutes * 60) {
        local_seconds -= 24 * 60 * 60;
#if defined(_WIN32)
        if (gmtime_s(&local, &local_seconds) != 0) {
            throw std::runtime_error("Failed to calculate reporting date.");
        }
#else
        if (gmtime_r(&local_seconds, &local) == nullptr) {
            throw std::runtime_error("Failed to calculate reporting date.");
        }
#endif
    }
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << local.tm_year + 1900 << '-'
           << std::setw(2) << local.tm_mon + 1 << '-'
           << std::setw(2) << local.tm_mday;
    return output.str();
}

DailyOccupancySummary OccupancyManager::build_daily_summary_locked(
    const CameraLedger& ledger,
    const std::string& reporting_date) const {
    std::string resolved_date = reporting_date;
    if (resolved_date.empty()) {
        resolved_date = reporting_date_for(ledger, current_utc_ms());
    } else {
        std::tm parsed{};
        if (!parse_reporting_date(resolved_date, parsed)) {
            throw std::invalid_argument("reporting_date must use YYYY-MM-DD format.");
        }
    }

    DailyOccupancySummary summary;
    summary.reporting_date = resolved_date;
    summary.timezone = ledger.daily_reporting.timezone;
    summary.reset_time = ledger.daily_reporting.reset_time;

    const bool current_summary = reporting_date.empty();
    if (current_summary && !ledger.daily_reporting.enabled) {
        summary.entries = ledger.total_entries;
        summary.exits = ledger.total_exits;
    } else {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
        if (database_ != nullptr) {
            std::lock_guard<std::mutex> persistence_lock(persistence_mutex_);
            sqlite3_stmt* statement = nullptr;
            const char* sql =
                "SELECT event_type,timestamp_ms FROM occupancy_events "
                "WHERE camera_id=?;";
            if (sqlite3_prepare_v2(database_, sql, -1, &statement, nullptr) != SQLITE_OK) {
                throw std::runtime_error(sqlite3_errmsg(database_));
            }
            bind_text(statement, 1, ledger.camera_id);
            while (sqlite3_step(statement) == SQLITE_ROW) {
                const auto* event_type = sqlite3_column_text(statement, 0);
                if (event_type == nullptr) {
                    sqlite3_finalize(statement);
                    throw std::runtime_error(
                        "Persisted occupancy data has NULL event_type.");
                }
                const std::int64_t timestamp_ms = sqlite3_column_int64(statement, 1);
                if (reporting_date_for(ledger, timestamp_ms) != resolved_date) {
                    continue;
                }
                const std::string type(reinterpret_cast<const char*>(event_type));
                if (type == "ENTRY" || type == "REGION_ENTER") {
                    ++summary.entries;
                } else if (type == "EXIT" || type == "REGION_EXIT") {
                    ++summary.exits;
                }
            }
            sqlite3_finalize(statement);
        } else
#endif
        {
            for (const auto& event : ledger.events) {
                if (reporting_date_for(ledger, event.timestamp_ms) != resolved_date) {
                    continue;
                }
                if (event.event_type == CountingEventType::Entry ||
                    event.event_type == CountingEventType::RegionEnter) {
                    ++summary.entries;
                } else if (
                    event.event_type == CountingEventType::Exit ||
                    event.event_type == CountingEventType::RegionExit) {
                    ++summary.exits;
                }
            }
        }
    }
    summary.net_occupancy_change = summary.entries - summary.exits;
    return summary;
}

std::string OccupancyManager::generate_event_id_locked() {
    ++event_sequence_;
    return "evt-" + std::to_string(event_sequence_);
}

void OccupancyManager::register_camera(
    const std::string& camera_id,
    int opening_occupancy,
    bool allow_negative_occupancy,
    bool session_only,
    DailyReportingConfig daily_reporting) {
    if (camera_id.empty()) {
        throw std::invalid_argument("Camera ID must not be empty.");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto [ledger_it, inserted] = cameras_.try_emplace(camera_id);
    auto& ledger = ledger_it->second;
    ledger.camera_id = camera_id;
    ledger.opening_occupancy = session_only ? 0 : std::max(0, opening_occupancy);
    ledger.allow_negative = allow_negative_occupancy;
    ledger.session_only = session_only;
    ledger.daily_reporting = std::move(daily_reporting);
    ledger.reporting_reset_minutes = parse_reset_minutes(ledger.daily_reporting.reset_time);
    ledger.reporting_timezone = load_timezone(ledger.daily_reporting.timezone);
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    if (inserted) {
        load_persisted_camera(ledger);
    }
#endif
    if (ledger.session_only) {
        ledger.opening_occupancy = 0;
        ledger.total_entries = 0;
        ledger.total_exits = 0;
        ledger.session_entries = 0;
        ledger.session_exits = 0;
    }
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    enqueue_persistence(PersistenceCommand{
        PersistenceCommand::Kind::PersistCamera,
        {},
        {ledger.camera_id,
         ledger.opening_occupancy,
         ledger.total_entries,
         ledger.total_exits,
         ledger.session_only},
    });
#endif
}

void OccupancyManager::remove_camera(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    cameras_.erase(camera_id);
}

std::optional<CountingEvent> OccupancyManager::record_event(
    const std::string& camera_id,
    int track_id,
    CountingEventType event_type,
    EventSource source,
    CrossingDirection direction,
    const std::string& region_id,
    std::int64_t timestamp_ms,
    const std::string& event_id,
    const std::string& dedup_key,
    const std::string& line_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        CameraLedger created;
        created.camera_id = camera_id;
        it = cameras_.emplace(camera_id, std::move(created)).first;
    }
    CameraLedger& ledger = it->second;

    const bool is_entry =
        (event_type == CountingEventType::Entry || event_type == CountingEventType::RegionEnter);
    const bool is_exit =
        (event_type == CountingEventType::Exit || event_type == CountingEventType::RegionExit);

    if (!is_entry && !is_exit) {
        return std::nullopt;
    }

    const std::string resolved_event_id = event_id.empty() ? generate_event_id_locked() : event_id;
    if (!ledger.seen_event_ids.insert(resolved_event_id).second) {
        return std::nullopt;
    }
    if (!dedup_key.empty() && !ledger.seen_dedup_keys.insert(dedup_key).second) {
        ledger.seen_event_ids.erase(resolved_event_id);
        return std::nullopt;
    }

    if (is_entry) {
        ledger.session_entries += 1;
        if (!ledger.session_only) {
            ledger.total_entries += 1;
        }
    } else {
        ledger.session_exits += 1;
        if (!ledger.session_only) {
            ledger.total_exits += 1;
        }
    }

    const int eff_entries = ledger.session_only ? ledger.session_entries : ledger.total_entries;
    const int eff_exits = ledger.session_only ? ledger.session_exits : ledger.total_exits;
    const int occupancy_after = compute_current(
        ledger.opening_occupancy, eff_entries, eff_exits, ledger.allow_negative);

    const std::int64_t resolved_ts = timestamp_ms > 0 ? timestamp_ms : current_utc_ms();
    const std::string reporting_date = reporting_date_for(ledger, resolved_ts);

    CountingEvent evt;
    evt.event_id = resolved_event_id;
    evt.camera_id = camera_id;
    evt.region_id = region_id;
    evt.track_id = track_id;
    evt.event_type = event_type;
    evt.source = source;
    evt.direction = direction;
    evt.timestamp_ms = resolved_ts;
    evt.timestamp_iso = format_utc_iso8601(resolved_ts);
    evt.occupancy_after = occupancy_after;
    evt.dedup_key = dedup_key;
    evt.line_id = line_id;

    ledger.events.push_front(evt);
    if (ledger.events.size() > 1000) {
        ledger.events.pop_back();
    }
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    enqueue_persistence(PersistenceCommand{
        PersistenceCommand::Kind::PersistEvent,
        evt,
        {ledger.camera_id,
         ledger.opening_occupancy,
         ledger.total_entries,
         ledger.total_exits,
         ledger.session_only,
         reporting_date},
    });
#endif
    return evt;
}

void OccupancyManager::update_camera_active_tracks(
    const std::string& camera_id,
    const std::vector<int>& active_track_ids,
    int unique_people_count) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& ledger = cameras_[camera_id];
    ledger.camera_id = camera_id;
    ledger.active_track_ids = active_track_ids;
    ledger.unique_people_count = unique_people_count;
}

void OccupancyManager::update_region_state(
    const std::string& camera_id,
    const RegionOccupancyState& region_state) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& ledger = cameras_[camera_id];
    ledger.camera_id = camera_id;
    ledger.regions[region_state.region_id] = region_state;
}

OccupancySnapshot OccupancyManager::build_snapshot_locked(const CameraLedger& ledger) const {
    OccupancySnapshot snap;
    snap.camera_id = ledger.camera_id;
    snap.opening_occupancy = ledger.opening_occupancy;
    snap.total_entries = ledger.total_entries;
    snap.total_exits = ledger.total_exits;
    snap.session_entries = ledger.session_entries;
    snap.session_exits = ledger.session_exits;
    const int eff_entries = ledger.session_only ? ledger.session_entries : ledger.total_entries;
    const int eff_exits = ledger.session_only ? ledger.session_exits : ledger.total_exits;
    snap.current_occupancy = compute_current(
        ledger.opening_occupancy, eff_entries, eff_exits, ledger.allow_negative);
    snap.active_tracks = static_cast<int>(ledger.active_track_ids.size());
    snap.active_track_ids = ledger.active_track_ids;
    snap.unique_people_count = ledger.unique_people_count;
    snap.regions.reserve(ledger.regions.size());
    for (const auto& [rid, rstate] : ledger.regions) {
        (void)rid;
        snap.regions.push_back(rstate);
    }
    std::sort(snap.regions.begin(), snap.regions.end(),
              [](const RegionOccupancyState& a, const RegionOccupancyState& b) {
                  return a.region_id < b.region_id;
              });
    return snap;
}

OccupancySnapshot OccupancyManager::get_camera_snapshot(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        OccupancySnapshot empty;
        empty.camera_id = camera_id;
        return empty;
    }
    return build_snapshot_locked(it->second);
}

AggregatedOccupancy OccupancyManager::get_aggregated_occupancy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    AggregatedOccupancy agg;
    agg.active_cameras = static_cast<int>(cameras_.size());
    for (const auto& [cid, ledger] : cameras_) {
        (void)cid;
        const auto snap = build_snapshot_locked(ledger);
        agg.total_opening_occupancy += snap.opening_occupancy;
        agg.total_entries += snap.total_entries;
        agg.total_exits += snap.total_exits;
        agg.total_current_occupancy += snap.current_occupancy;
        agg.total_active_tracks += snap.active_tracks;
    }
    return agg;
}

std::vector<CountingEvent> OccupancyManager::get_events(
    const std::string& camera_id,
    std::size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return {};
    }
    const auto& evts = it->second.events;
    const std::size_t count = std::min(limit, evts.size());
    return std::vector<CountingEvent>(evts.begin(), evts.begin() + static_cast<std::ptrdiff_t>(count));
}

DailyOccupancySummary OccupancyManager::get_daily_summary(
    const std::string& camera_id,
    const std::string& reporting_date) const {
    flush_persistence();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return {};
    }
    return build_daily_summary_locked(it->second, reporting_date);
}

std::string OccupancyManager::get_reporting_date(
    const std::string& camera_id,
    std::int64_t timestamp_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        throw std::invalid_argument("Unknown camera_id: " + camera_id);
    }
    return reporting_date_for(it->second, timestamp_ms);
}

AggregatedDailyOccupancySummary OccupancyManager::get_aggregated_daily_summary(
    const std::string& reporting_date) const {
    flush_persistence();
    std::lock_guard<std::mutex> lock(mutex_);
    AggregatedDailyOccupancySummary aggregate;
    aggregate.reporting_date = reporting_date;
    for (const auto& [camera_id, ledger] : cameras_) {
        (void)camera_id;
        auto summary = build_daily_summary_locked(ledger, reporting_date);
        aggregate.entries += summary.entries;
        aggregate.exits += summary.exits;
        aggregate.net_occupancy_change += summary.net_occupancy_change;
        aggregate.cameras.push_back(std::move(summary));
    }
    aggregate.camera_count = static_cast<int>(aggregate.cameras.size());
    return aggregate;
}

std::string OccupancyManager::last_persistence_error() const {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    std::lock_guard<std::mutex> lock(persistence_mutex_);
    return persistence_error_;
#else
    return {};
#endif
}

void OccupancyManager::flush_persistence() const {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    std::unique_lock<std::mutex> lock(persistence_mutex_);
    persistence_cv_.wait(lock, [this] {
        return persistence_queue_.empty() && !persistence_busy_;
    });
#endif
}

void OccupancyManager::reset_camera(const std::string& camera_id, int opening_occupancy) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return;
    }
    CameraLedger& ledger = it->second;
    if (opening_occupancy >= 0 && !ledger.session_only) {
        ledger.opening_occupancy = opening_occupancy;
    }
    ledger.total_entries = 0;
    ledger.total_exits = 0;
    ledger.session_entries = 0;
    ledger.session_exits = 0;
    ledger.active_track_ids.clear();
    ledger.unique_people_count = 0;
    ledger.regions.clear();
    ledger.events.clear();
    ledger.seen_event_ids.clear();
    ledger.seen_dedup_keys.clear();
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    enqueue_persistence(PersistenceCommand{
        PersistenceCommand::Kind::ResetCamera,
        {},
        {ledger.camera_id,
         ledger.opening_occupancy,
         0,
         0,
         ledger.session_only},
    });
#endif
}

void OccupancyManager::reset_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [cid, ledger] : cameras_) {
        (void)cid;
        ledger.total_entries = 0;
        ledger.total_exits = 0;
        ledger.session_entries = 0;
        ledger.session_exits = 0;
        ledger.active_track_ids.clear();
        ledger.unique_people_count = 0;
        ledger.regions.clear();
        ledger.events.clear();
        ledger.seen_event_ids.clear();
        ledger.seen_dedup_keys.clear();
    }
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    enqueue_persistence(PersistenceCommand{
        PersistenceCommand::Kind::ResetAll,
        {},
        {},
    });
#endif
}

} // namespace safelens::people_counting
