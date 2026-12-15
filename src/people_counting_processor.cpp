#include "people_counting/people_counting_processor.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace safelens::people_counting {

namespace {

double resolve_seconds(std::int64_t timestamp_ms) {
    if (timestamp_ms >= 0) {
        return static_cast<double>(timestamp_ms) / 1000.0;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<double>(now).count();
}

} // namespace

PeopleCountingProcessor::PeopleCountingProcessor()
    : occupancy_manager_(std::make_unique<OccupancyManager>()) {}

PeopleCountingProcessor::PeopleCountingProcessor(const PeopleCountingConfig& config)
    : config_(config),
      occupancy_manager_(std::make_unique<OccupancyManager>(config.persistence_path)) {
    initialize(config);
}

PeopleCountingProcessor::~PeopleCountingProcessor() {
    shutdown();
}

std::shared_ptr<PeopleCountingProcessor::CameraContext>
PeopleCountingProcessor::build_camera_context(const CameraCountingConfig& cfg) {
    auto ctx = std::make_shared<CameraContext>();
    ctx->config = cfg;
    ctx->tracker = std::make_unique<ByteTrackManager>(cfg.tracking);
    std::unordered_set<std::string> line_ids;
    if (!cfg.lines.empty()) {
        ctx->line_counters.reserve(cfg.lines.size());
        for (const auto& line : cfg.lines) {
            if (line.line_id.empty()) {
                throw std::invalid_argument("Line ID must not be empty.");
            }
            if (!line_ids.insert(line.line_id).second) {
                throw std::invalid_argument(
                    "Duplicate line_id '" + line.line_id + "' for camera '" +
                    cfg.camera_id + "'.");
            }
            if (line.enabled && line.point_a != line.point_b) {
                ctx->line_counters.push_back(
                    std::make_unique<LineCounter>(
                        cfg.camera_id, line, cfg.duplicate_prevention));
            }
        }
    } else if (cfg.line.enabled && cfg.line.point_a != cfg.line.point_b) {
        if (cfg.line.line_id.empty()) {
            throw std::invalid_argument("Line ID must not be empty.");
        }
        ctx->line_counters.push_back(
            std::make_unique<LineCounter>(
                cfg.camera_id, cfg.line, cfg.duplicate_prevention));
    }
    if (!cfg.polygons.empty()) {
        ctx->zone_engine = std::make_unique<ZoneEngine>(
            cfg.camera_id, cfg.polygons, cfg.duplicate_prevention);
    }
    ctx->unique_counter = std::make_unique<UniquePersonCounter>(cfg.tracking.track_buffer);
    return ctx;
}

bool PeopleCountingProcessor::initialize(const PeopleCountingConfig& config) {
    std::unordered_set<std::string> camera_ids;
    for (const auto& camera : config.cameras) {
        if (camera.camera_id.empty()) {
            throw std::invalid_argument("Camera ID must not be empty.");
        }
        if (!camera_ids.insert(camera.camera_id).second) {
            throw std::invalid_argument("Duplicate camera_id: " + camera.camera_id);
        }
    }
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        config_ = config;
        cameras_.clear();
        occupancy_manager_ = std::make_unique<OccupancyManager>(config.persistence_path);
    }
    for (const auto& cam_cfg : config.cameras) {
        configure_camera(cam_cfg);
    }
    initialized_.store(true);
    return true;
}

bool PeopleCountingProcessor::initialize() {
    if (!initialized_.load()) {
        return initialize(config_);
    }
    return true;
}

void PeopleCountingProcessor::start() {
    if (!initialized_.load()) {
        initialize();
    }
    running_.store(true);
}

void PeopleCountingProcessor::stop() {
    running_.store(false);
}

void PeopleCountingProcessor::configure_camera(const CameraCountingConfig& camera_config) {
    if (camera_config.camera_id.empty()) {
        throw std::invalid_argument("Camera ID must not be empty.");
    }
    auto ctx = build_camera_context(camera_config);
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        cameras_[camera_config.camera_id] = std::move(ctx);
    }
    occupancy_manager_->register_camera(
        camera_config.camera_id,
        camera_config.opening_occupancy,
        camera_config.allow_negative_occupancy,
        camera_config.session_only,
        camera_config.daily_reporting);
}

void PeopleCountingProcessor::remove_camera(const std::string& camera_id) {
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        cameras_.erase(camera_id);
    }
    occupancy_manager_->remove_camera(camera_id);
}

bool PeopleCountingProcessor::has_camera(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    return cameras_.find(camera_id) != cameras_.end();
}

std::shared_ptr<PeopleCountingProcessor::CameraContext>
PeopleCountingProcessor::find_camera(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    auto it = cameras_.find(camera_id);
    return it != cameras_.end() ? it->second : nullptr;
}

std::shared_ptr<PeopleCountingProcessor::CameraContext>
PeopleCountingProcessor::get_or_create_camera(const std::string& camera_id) {
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        auto it = cameras_.find(camera_id);
        if (it != cameras_.end()) {
            return it->second;
        }
    }
    CameraCountingConfig default_cfg;
    default_cfg.camera_id = camera_id;
    configure_camera(default_cfg);
    return find_camera(camera_id);
}

bool PeopleCountingProcessor::should_suppress_for_arbitration(
    CameraContext& ctx,
    int track_id,
    bool is_entry,
    double now_sec) const {
    auto it = ctx.arbitration.find(track_id);
    if (it == ctx.arbitration.end()) {
        return false;
    }
    const double window = std::max(1.0, ctx.config.duplicate_prevention.cooldown_seconds);
    const double last_ts = is_entry ? it->second.last_entry_sec : it->second.last_exit_sec;
    return (now_sec - last_ts) < window;
}

void PeopleCountingProcessor::record_arbitration(
    CameraContext& ctx,
    int track_id,
    bool is_entry,
    double now_sec) {
    auto& rec = ctx.arbitration[track_id];
    if (is_entry) {
        rec.last_entry_sec = now_sec;
    } else {
        rec.last_exit_sec = now_sec;
    }
}

CountingResult PeopleCountingProcessor::process(
    const std::string& camera_id,
    const std::vector<Detection>& detections,
    std::int64_t timestamp_ms,
    int frame_width,
    int frame_height,
    std::uint64_t frame_id) {
    CountingResult result;
    result.camera_id = camera_id;
    result.frame_id = frame_id;
    const std::int64_t resolved_ts_ms = timestamp_ms >= 0 ? timestamp_ms : current_utc_ms();
    result.timestamp_ms = resolved_ts_ms;

    if (camera_id.empty()) {
        result.valid = false;
        result.error_message = "Empty camera_id.";
        return result;
    }

    auto ctx = get_or_create_camera(camera_id);
    if (!ctx) {
        result.valid = false;
        result.error_message = "Failed to resolve camera context.";
        return result;
    }

    if (frame_width < 0 || frame_height < 0) {
        result.valid = false;
        result.error_message = "Frame dimensions must not be negative.";
        return result;
    }
    for (const auto& det : detections) {
        if (det.class_id != ctx->config.tracking.person_class_id) {
            continue;
        }
        if (!det.box.is_valid()) {
            result.valid = false;
            result.error_message = "Person detection contains an invalid bounding box.";
            return result;
        }
        if (!std::isfinite(det.confidence) || det.confidence < 0.0 || det.confidence > 1.0) {
            result.valid = false;
            result.error_message = "Person detection confidence must be between 0 and 1.";
            return result;
        }
    }

    const double now_sec = resolve_seconds(timestamp_ms);

    // Lock only this camera's context so other cameras run in parallel without contention.
    std::lock_guard<std::mutex> cam_lock(ctx->mutex);

    if (frame_id > 0 && ctx->has_last_frame_id && frame_id == ctx->last_frame_id) {
        result.occupancy = occupancy_manager_->get_camera_snapshot(camera_id);
        result.aggregated_occupancy = occupancy_manager_->get_aggregated_occupancy();
        return result;
    }
    // 1. Obtain or update tracked persons (Case A passthrough or Case B ByteTrack)
    if (ctx->config.tracking.enabled) {
        try {
            result.tracked_persons = ctx->tracker->update(detections, frame_width, frame_height);
        } catch (const std::invalid_argument& exc) {
            result.valid = false;
            result.error_message = exc.what();
            result.occupancy = occupancy_manager_->get_camera_snapshot(camera_id);
            result.aggregated_occupancy = occupancy_manager_->get_aggregated_occupancy();
            return result;
        }
    } else {
        try {
            ctx->tracker->validate_external_tracking_ids(detections);
        } catch (const std::invalid_argument& exc) {
            result.valid = false;
            result.error_message = exc.what();
            result.occupancy = occupancy_manager_->get_camera_snapshot(camera_id);
            result.aggregated_occupancy = occupancy_manager_->get_aggregated_occupancy();
            return result;
        }
        for (const auto& det : detections) {
            if (det.class_id == ctx->config.tracking.person_class_id &&
                det.track_id >= 0 &&
                det.box.is_valid()) {
                result.tracked_persons.push_back(
                    TrackedPerson{det.track_id, det.box, det.confidence, det.hit_count, 0.0, 0.0});
            }
        }
    }

    if (frame_id > 0) {
        ctx->last_frame_id = frame_id;
        ctx->has_last_frame_id = true;
    }

    std::vector<int> active_ids;
    active_ids.reserve(result.tracked_persons.size());
    for (const auto& p : result.tracked_persons) {
        if (p.track_id >= 0) {
            active_ids.push_back(p.track_id);
        }
    }
    std::sort(active_ids.begin(), active_ids.end());
    active_ids.erase(std::unique(active_ids.begin(), active_ids.end()), active_ids.end());

    const int unique_people = ctx->unique_counter->process_tracks(result.tracked_persons);
    occupancy_manager_->update_camera_active_tracks(camera_id, active_ids, unique_people);

    const auto mode = ctx->config.workflow_mode;

    // 2. Virtual line crossing evaluation
    if (mode != CountingWorkflowMode::PolygonOnly) {
        for (const auto& line_counter : ctx->line_counters) {
            const auto crossings = line_counter->process_tracks(
                result.tracked_persons, timestamp_ms, frame_width, frame_height);
            for (const auto& crossing : crossings) {
                const bool is_entry = (crossing.event_type == CountingEventType::Entry);
                if (mode == CountingWorkflowMode::UnifiedAuthoritative &&
                    should_suppress_for_arbitration(
                        *ctx, crossing.track_id, is_entry, now_sec)) {
                    continue;
                }
                auto evt = occupancy_manager_->record_event(
                    camera_id,
                    crossing.track_id,
                    crossing.event_type,
                    EventSource::Line,
                    crossing.direction,
                    "",
                    resolved_ts_ms,
                    "",
                    "line:" + crossing.line_id + ":" +
                        to_string(crossing.event_type) + ":" +
                        std::to_string(crossing.track_id) + ":" +
                        std::to_string(resolved_ts_ms),
                    crossing.line_id);
                if (evt.has_value()) {
                    if (mode == CountingWorkflowMode::UnifiedAuthoritative) {
                        record_arbitration(*ctx, crossing.track_id, is_entry, now_sec);
                    }
                    result.events.push_back(*evt);
                }
            }
        }
    }

    // 3. Polygon region evaluation
    if (ctx->zone_engine && mode != CountingWorkflowMode::LineOnly) {
        const auto transitions = ctx->zone_engine->process_tracks(
            result.tracked_persons, timestamp_ms);
        const auto region_states = ctx->zone_engine->get_region_states();
        for (const auto& rstate : region_states) {
            occupancy_manager_->update_region_state(camera_id, rstate);
        }

        for (const auto& tr : transitions) {
            const bool is_entry = (tr.event_type == CountingEventType::RegionEnter);
            const bool updates_camera_occ =
                tr.contributes_to_camera_occupancy &&
                (mode == CountingWorkflowMode::PolygonOnly ||
                 mode == CountingWorkflowMode::UnifiedAuthoritative);

            if (updates_camera_occ) {
                if (mode == CountingWorkflowMode::UnifiedAuthoritative &&
                    should_suppress_for_arbitration(*ctx, tr.track_id, is_entry, now_sec)) {
                    continue;
                }
                auto evt = occupancy_manager_->record_event(
                    camera_id,
                    tr.track_id,
                    tr.event_type,
                    EventSource::Polygon,
                    CrossingDirection::None,
                    tr.region_id,
                    resolved_ts_ms);
                if (evt.has_value()) {
                    if (mode == CountingWorkflowMode::UnifiedAuthoritative) {
                        record_arbitration(*ctx, tr.track_id, is_entry, now_sec);
                    }
                    result.events.push_back(*evt);
                }
            } else if (mode == CountingWorkflowMode::LinePrimaryWithZones) {
                // Report region transition cleanly without mutating camera-level entry/exit totals
                CountingEvent region_evt;
                region_evt.event_id = "reg-" + tr.region_id + "-" + std::to_string(tr.track_id) +
                                      "-" + std::to_string(resolved_ts_ms);
                region_evt.camera_id = camera_id;
                region_evt.region_id = tr.region_id;
                region_evt.track_id = tr.track_id;
                region_evt.event_type = tr.event_type;
                region_evt.source = EventSource::Polygon;
                region_evt.direction = CrossingDirection::None;
                region_evt.timestamp_ms = resolved_ts_ms;
                region_evt.timestamp_iso = format_utc_iso8601(resolved_ts_ms);
                for (const auto& rstate : region_states) {
                    if (rstate.region_id == tr.region_id) {
                        region_evt.occupancy_after = rstate.current_occupancy;
                        break;
                    }
                }
                result.events.push_back(std::move(region_evt));
            }
        }
    }

    result.occupancy = occupancy_manager_->get_camera_snapshot(camera_id);
    result.aggregated_occupancy = occupancy_manager_->get_aggregated_occupancy();
    return result;
}

void PeopleCountingProcessor::release_track(const std::string& camera_id, int track_id) {
    auto ctx = find_camera(camera_id);
    if (!ctx) {
        return;
    }
    std::lock_guard<std::mutex> lock(ctx->mutex);
    for (const auto& line_counter : ctx->line_counters) {
        line_counter->release_track(track_id);
    }
    if (ctx->zone_engine) {
        ctx->zone_engine->release_track(track_id);
    }
    ctx->arbitration.erase(track_id);
}

void PeopleCountingProcessor::reset_camera(const std::string& camera_id) {
    auto ctx = find_camera(camera_id);
    if (ctx) {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        if (ctx->tracker) {
            ctx->tracker->reset();
        }
        for (const auto& line_counter : ctx->line_counters) {
            line_counter->reset();
        }
        if (ctx->zone_engine) {
            ctx->zone_engine->reset();
        }
        if (ctx->unique_counter) {
            ctx->unique_counter->reset();
        }
        ctx->arbitration.clear();
        ctx->has_last_frame_id = false;
        ctx->last_frame_id = 0;
    }
    occupancy_manager_->reset_camera(camera_id);
}

void PeopleCountingProcessor::cleanup() {
    stop();
    std::lock_guard<std::mutex> lock(registry_mutex_);
    cameras_.clear();
    initialized_.store(false);
}

void PeopleCountingProcessor::shutdown() {
    cleanup();
}

OccupancySnapshot PeopleCountingProcessor::get_camera_snapshot(const std::string& camera_id) const {
    return occupancy_manager_->get_camera_snapshot(camera_id);
}

AggregatedOccupancy PeopleCountingProcessor::get_aggregated_occupancy() const {
    return occupancy_manager_->get_aggregated_occupancy();
}

std::string PeopleCountingProcessor::last_persistence_error() const {
    return occupancy_manager_->last_persistence_error();
}

void PeopleCountingProcessor::flush_persistence() {
    occupancy_manager_->flush_persistence();
}

std::vector<CountingEvent> PeopleCountingProcessor::get_events(
    const std::string& camera_id,
    std::size_t limit) const {
    return occupancy_manager_->get_events(camera_id, limit);
}

DailyOccupancySummary PeopleCountingProcessor::get_daily_summary(
    const std::string& camera_id,
    const std::string& reporting_date) const {
    return occupancy_manager_->get_daily_summary(camera_id, reporting_date);
}

std::string PeopleCountingProcessor::get_reporting_date(
    const std::string& camera_id,
    std::int64_t timestamp_ms) const {
    return occupancy_manager_->get_reporting_date(camera_id, timestamp_ms);
}

AggregatedDailyOccupancySummary PeopleCountingProcessor::get_aggregated_daily_summary(
    const std::string& reporting_date) const {
    return occupancy_manager_->get_aggregated_daily_summary(reporting_date);
}

} // namespace safelens::people_counting
