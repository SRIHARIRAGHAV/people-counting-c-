#include "people_counting/safelens_adapter.hpp"
#include "people_counting/config_parser.hpp"

#include <sstream>
#include <utility>

namespace safelens::people_counting {

SafeLensPeopleCountingPostProcessor::SafeLensPeopleCountingPostProcessor() = default;

SafeLensPeopleCountingPostProcessor::~SafeLensPeopleCountingPostProcessor() {
    shutdown();
}

bool SafeLensPeopleCountingPostProcessor::initialize(const std::string& json_config_path) {
    const PeopleCountingConfig cfg = ConfigParser::load_from_json_file(json_config_path);
    return initialize(cfg);
}

bool SafeLensPeopleCountingPostProcessor::initialize(const PeopleCountingConfig& config) {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        camera_configs_.clear();
        for (const auto& cam : config.cameras) {
            camera_configs_[cam.camera_id] = cam;
        }
    }
    return processor_.initialize(config);
}

void SafeLensPeopleCountingPostProcessor::start() {
    processor_.start();
}

void SafeLensPeopleCountingPostProcessor::stop() {
    processor_.stop();
}

void SafeLensPeopleCountingPostProcessor::shutdown() {
    processor_.shutdown();
}

void SafeLensPeopleCountingPostProcessor::set_line_zone(
    const std::string& camera_id,
    Point2f point_a,
    Point2f point_b,
    CrossingDirection entry_direction,
    CrossingDirection exit_direction) {
    CameraCountingConfig updated;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        auto& cfg = camera_configs_[camera_id];
        cfg.camera_id = camera_id;
        cfg.line.enabled = true;
        cfg.line.point_a = point_a;
        cfg.line.point_b = point_b;
        cfg.line.entry_direction = entry_direction;
        cfg.line.exit_direction = exit_direction;
        cfg.lines.clear();
        updated = cfg;
    }
    processor_.configure_camera(updated);
}

void SafeLensPeopleCountingPostProcessor::add_polygon_zone(
    const std::string& camera_id,
    const PolygonRegionConfig& region) {
    CameraCountingConfig updated;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        auto& cfg = camera_configs_[camera_id];
        cfg.camera_id = camera_id;
        bool replaced = false;
        for (auto& existing : cfg.polygons) {
            if (existing.region_id == region.region_id) {
                existing = region;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            cfg.polygons.push_back(region);
        }
        updated = cfg;
    }
    processor_.configure_camera(updated);
}

void SafeLensPeopleCountingPostProcessor::configure_camera(const CameraCountingConfig& config) {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        camera_configs_[config.camera_id] = config;
    }
    processor_.configure_camera(config);
}

std::string SafeLensPeopleCountingPostProcessor::map_to_safelens_event_type(CountingEventType type) {
    switch (type) {
        case CountingEventType::Entry:
            return "PEOPLE_ENTRY";
        case CountingEventType::Exit:
            return "PEOPLE_EXIT";
        case CountingEventType::RegionEnter:
            return "ZONE_ENTER";
        case CountingEventType::RegionExit:
            return "ZONE_EXIT";
        default:
            return "PEOPLE_COUNTING_EVENT";
    }
}

void SafeLensPeopleCountingPostProcessor::dispatch_callbacks(const CountingResult& result) {
    EventCallback evt_cb;
    SnapshotCallback snap_cb;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        evt_cb = event_callback_;
        snap_cb = snapshot_callback_;
    }

    if (evt_cb) {
        for (const auto& evt : result.events) {
            SafeLensEventPayload payload;
            payload.event_id = evt.event_id;
            payload.event_type = map_to_safelens_event_type(evt.event_type);
            payload.camera_id = evt.camera_id;
            payload.timestamp_iso = evt.timestamp_iso;
            payload.raw_event = evt;
            payload.camera_occupancy = result.occupancy;
            payload.aggregated_occupancy = result.aggregated_occupancy;
            std::ostringstream oss;
            oss << "{"
                << "\"event\":" << ConfigParser::to_json(evt) << ","
                << "\"camera_occupancy\":" << ConfigParser::to_json(result.occupancy) << ","
                << "\"aggregated_occupancy\":" << ConfigParser::to_json(result.aggregated_occupancy)
                << "}";
            payload.json_payload = oss.str();
            evt_cb(payload);
        }
    }

    if (snap_cb) {
        snap_cb(result.occupancy, result.aggregated_occupancy);
    }
}

CountingResult SafeLensPeopleCountingPostProcessor::process(
    const std::string& camera_id,
    const std::vector<Detection>& detections,
    int frame_width,
    int frame_height,
    std::int64_t timestamp_ms,
    std::uint64_t frame_id) {
    CountingResult result = processor_.process(
        camera_id, detections, timestamp_ms, frame_width, frame_height, frame_id);
    if (result.valid) {
        dispatch_callbacks(result);
    }
    return result;
}

#ifdef PEOPLE_COUNTING_WITH_OPENCV
CountingResult SafeLensPeopleCountingPostProcessor::process(
    const std::string& camera_id,
    const cv::Mat& frame,
    const std::vector<Detection>& detections,
    std::int64_t timestamp_ms,
    std::uint64_t frame_id) {
    if (frame.empty()) {
        CountingResult invalid;
        invalid.camera_id = camera_id;
        invalid.frame_id = frame_id;
        invalid.valid = false;
        invalid.error_message = "Empty cv::Mat frame passed to SafeLensPeopleCountingPostProcessor.";
        return invalid;
    }
    return process(
        camera_id,
        detections,
        frame.cols,
        frame.rows,
        timestamp_ms,
        frame_id);
}
#endif

void SafeLensPeopleCountingPostProcessor::set_event_callback(EventCallback cb) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    event_callback_ = std::move(cb);
}

void SafeLensPeopleCountingPostProcessor::set_snapshot_callback(SnapshotCallback cb) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    snapshot_callback_ = std::move(cb);
}

void SafeLensPeopleCountingPostProcessor::reset_camera(const std::string& camera_id) {
    processor_.reset_camera(camera_id);
}

OccupancySnapshot SafeLensPeopleCountingPostProcessor::get_camera_occupancy(const std::string& camera_id) const {
    return processor_.get_camera_snapshot(camera_id);
}

AggregatedOccupancy SafeLensPeopleCountingPostProcessor::get_aggregated_occupancy() const {
    return processor_.get_aggregated_occupancy();
}

DailyOccupancySummary SafeLensPeopleCountingPostProcessor::get_daily_summary(
    const std::string& camera_id,
    const std::string& reporting_date) const {
    return processor_.get_daily_summary(camera_id, reporting_date);
}

std::string SafeLensPeopleCountingPostProcessor::get_reporting_date(
    const std::string& camera_id,
    std::int64_t timestamp_ms) const {
    return processor_.get_reporting_date(camera_id, timestamp_ms);
}

AggregatedDailyOccupancySummary
SafeLensPeopleCountingPostProcessor::get_aggregated_daily_summary(
    const std::string& reporting_date) const {
    return processor_.get_aggregated_daily_summary(reporting_date);
}

std::string SafeLensPeopleCountingPostProcessor::last_persistence_error() const {
    return processor_.last_persistence_error();
}

void SafeLensPeopleCountingPostProcessor::flush_persistence() {
    processor_.flush_persistence();
}

} // namespace safelens::people_counting
