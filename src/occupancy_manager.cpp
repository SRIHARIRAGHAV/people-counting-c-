#include "people_counting/occupancy_manager.hpp"

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <utility>

#ifdef PEOPLE_COUNTING_WITH_SQLITE
#include <sqlite3.h>
#endif

namespace safelens::people_counting {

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
        "event_type TEXT NOT NULL, timestamp TEXT NOT NOT NULL, occupancy INTEGER NOT NOT NULL, "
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
    sqlite_exec(database_,
        "CREATE UNIQUE INDEX IF NOT EXISTS uq_occupancy_event_dedup "
        "ON occupancy_events(camera_id, dedup_key) WHERE dedup_key IS NOT NULL;");
    sqlite_exec(database_,
        "CREATE INDEX IF NOT EXISTS idx_occupancy_events_camera_timestamp "
        "ON occupancy_events(camera_id, timestamp DESC);");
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
                            "FROM occupancy_events WHERE camera_id=? ORDER BY timestamp DESC LIMIT 1000";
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
                event_sequence_ = std::max(event_sequence_, std::stoull(event.event_id.substr(4)));
            } catch (const std::exception&) {
                // Foreign event IDs are valid; they simply do not advance our sequence.
            }
        }
        ledger.events.push_back(std::move(event));
    }
    sqlite3_finalize(statement);
    std::reverse(ledger.events.begin(), ledger.events.end());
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
    bind_text(statement, 8, event.timestamp_iso.substr(0, 10));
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

std::string OccupancyManager::generate_event_id_locked() {
    ++event_sequence_;
    return "evt-" + std::to_string(event_sequence_);
}

void OccupancyManager::register_camera(
    const std::string& camera_id,
    int opening_occupancy,
    bool allow_negative_occupancy,
    bool session_only) {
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
         ledger.session_only},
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

std::string OccupancyManager::last_persistence_error() const {
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    std::lock_guard<std::mutex> lock(persistence_mutex_);
    return persistence_error_;
#else
    return {};
#endif
}

void OccupancyManager::flush_persistence() {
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
