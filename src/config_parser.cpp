#include "people_counting/config_parser.hpp"

#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <variant>

namespace safelens::people_counting {

namespace {

struct JsonValue;
using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    using Storage = std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject>;
    Storage value{nullptr};

    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(value); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(value); }
    bool is_number() const noexcept { return std::holds_alternative<double>(value); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(value); }
    bool is_array() const noexcept { return std::holds_alternative<JsonArray>(value); }
    bool is_object() const noexcept { return std::holds_alternative<JsonObject>(value); }

    bool as_bool(bool fallback = false) const {
        (void)fallback;
        if (!is_bool()) {
            throw std::runtime_error("Expected a JSON boolean.");
        }
        return std::get<bool>(value);
    }
    double as_double(double fallback = 0.0) const {
        (void)fallback;
        if (!is_number()) {
            throw std::runtime_error("Expected a JSON number.");
        }
        const double result = std::get<double>(value);
        if (!std::isfinite(result)) {
            throw std::runtime_error("JSON number must be finite.");
        }
        return result;
    }
    int as_int(int fallback = 0) const {
        (void)fallback;
        if (!is_number()) {
            throw std::runtime_error("Expected a JSON integer.");
        }
        const double result = std::get<double>(value);
        if (!std::isfinite(result) ||
            result < static_cast<double>(std::numeric_limits<int>::min()) ||
            result > static_cast<double>(std::numeric_limits<int>::max()) ||
            std::floor(result) != result) {
            throw std::runtime_error("Expected a finite integer in the supported range.");
        }
        return static_cast<int>(result);
    }
    std::string as_string(const std::string& fallback = "") const {
        (void)fallback;
        if (!is_string()) {
            throw std::runtime_error("Expected a JSON string.");
        }
        return std::get<std::string>(value);
    }
    const JsonArray* as_array() const noexcept {
        return is_array() ? &std::get<JsonArray>(value) : nullptr;
    }
    const JsonObject* as_object() const noexcept {
        return is_object() ? &std::get<JsonObject>(value) : nullptr;
    }

    const JsonValue* get(const std::string& key) const {
        const auto* obj = as_object();
        if (!obj) {
            return nullptr;
        }
        auto it = obj->find(key);
        return it != obj->end() ? &it->second : nullptr;
    }
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(const std::string& src) : src_(src) {}

    JsonValue parse() {
        skip_ws();
        JsonValue v = parse_value();
        skip_ws();
        if (pos_ != src_.size()) {
            throw std::runtime_error("Unexpected trailing characters in JSON");
        }
        return v;
    }

private:
    const std::string& src_;
    std::size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    char peek() const {
        if (pos_ >= src_.size()) {
            throw std::runtime_error("Unexpected end of JSON input");
        }
        return src_[pos_];
    }

    char consume() {
        const char c = peek();
        ++pos_;
        return c;
    }

    JsonValue parse_value() {
        skip_ws();
        const char c = peek();
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == '"') return JsonValue{parse_string()};
        if (c == 't' || c == 'f') return parse_bool();
        if (c == 'n') return parse_null();
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_number();
        throw std::runtime_error(std::string("Invalid JSON character: ") + c);
    }

    JsonValue parse_object() {
        consume(); // '{'
        JsonObject obj;
        skip_ws();
        if (peek() == '}') {
            consume();
            return JsonValue{std::move(obj)};
        }
        while (true) {
            skip_ws();
            if (peek() != '"') {
                throw std::runtime_error("Expected string key in JSON object");
            }
            std::string key = parse_string();
            skip_ws();
            if (consume() != ':') {
                throw std::runtime_error("Expected ':' in JSON object");
            }
            obj[std::move(key)] = parse_value();
            skip_ws();
            const char next = consume();
            if (next == '}') break;
            if (next != ',') {
                throw std::runtime_error("Expected ',' or '}' in JSON object");
            }
        }
        return JsonValue{std::move(obj)};
    }

    JsonValue parse_array() {
        consume(); // '['
        JsonArray arr;
        skip_ws();
        if (peek() == ']') {
            consume();
            return JsonValue{std::move(arr)};
        }
        while (true) {
            arr.push_back(parse_value());
            skip_ws();
            const char next = consume();
            if (next == ']') break;
            if (next != ',') {
                throw std::runtime_error("Expected ',' or ']' in JSON array");
            }
        }
        return JsonValue{std::move(arr)};
    }

    std::string parse_string() {
        if (consume() != '"') {
            throw std::runtime_error("Expected '\"'");
        }
        std::string out;
        while (pos_ < src_.size()) {
            const char c = consume();
            if (c == '"') return out;
            if (c == '\\') {
                const char esc = consume();
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        throw std::runtime_error("Unterminated string in JSON");
    }

    JsonValue parse_bool() {
        if (src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            return JsonValue{true};
        }
        if (src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            return JsonValue{false};
        }
        throw std::runtime_error("Invalid boolean literal in JSON");
    }

    JsonValue parse_null() {
        if (src_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            return JsonValue{nullptr};
        }
        throw std::runtime_error("Invalid null literal in JSON");
    }

    JsonValue parse_number() {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() &&
               (std::isdigit(static_cast<unsigned char>(src_[pos_])) ||
                src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E' ||
                src_[pos_] == '+' || src_[pos_] == '-')) {
            if ((src_[pos_] == '+' || src_[pos_] == '-') &&
                src_[pos_ - 1] != 'e' && src_[pos_ - 1] != 'E') {
                break;
            }
            ++pos_;
        }
        return JsonValue{std::stod(src_.substr(start, pos_ - start))};
    }
};

Point2f parse_point(const JsonValue& val) {
    if (const auto* arr = val.as_array(); arr && arr->size() >= 2) {
        const Point2f point{(*arr)[0].as_double(), (*arr)[1].as_double()};
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
            throw std::runtime_error("Point coordinates must be finite.");
        }
        return point;
    }
    if (const auto* x = val.get("x")) {
        if (const auto* y = val.get("y")) {
            const Point2f point{x->as_double(), y->as_double()};
            if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
                throw std::runtime_error("Point coordinates must be finite.");
            }
            return point;
        }
    }
    throw std::runtime_error("Invalid point format in JSON configuration");
}

CountingWorkflowMode parse_workflow_mode(const std::string& s) {
    if (s == "line_only") return CountingWorkflowMode::LineOnly;
    if (s == "polygon_only") return CountingWorkflowMode::PolygonOnly;
    if (s == "line_primary_with_zones") return CountingWorkflowMode::LinePrimaryWithZones;
    if (s == "unified_authoritative") return CountingWorkflowMode::UnifiedAuthoritative;
    throw std::runtime_error("Unsupported workflow_mode: " + s);
}

ZoneEvaluationMode parse_eval_mode(const std::string& s) {
    if (s == "bottom_center") return ZoneEvaluationMode::BottomCenter;
    if (s == "dual_foot") return ZoneEvaluationMode::DualFoot;
    if (s == "bbox_overlap") return ZoneEvaluationMode::BBoxOverlap;
    if (s == "hybrid") return ZoneEvaluationMode::Hybrid;
    throw std::runtime_error("Unsupported polygon evaluation_mode: " + s);
}

void validate_threshold(const std::string& name, double value) {
    if (!std::isfinite(value) || value < 0.0 || value > 1.0) {
        throw std::runtime_error(name + " must be between 0 and 1.");
    }
}

void validate_line(const std::string& camera_id, const LineConfig& line) {
    if (line.line_id.empty()) {
        throw std::runtime_error("Camera '" + camera_id + "' line_id must not be empty.");
    }
    if (!line.enabled) {
        return;
    }
    if (line.point_a == line.point_b) {
        throw std::runtime_error(
            "Camera '" + camera_id + "' line '" + line.line_id +
            "' endpoints must be different.");
    }
    if (!std::isfinite(line.reference_width) ||
        !std::isfinite(line.reference_height) ||
        line.reference_width <= 0.0 ||
        line.reference_height <= 0.0) {
        throw std::runtime_error(
            "Camera '" + camera_id + "' line '" + line.line_id +
            "' reference dimensions must be positive.");
    }
    if (!std::isfinite(line.point_a.x) || !std::isfinite(line.point_a.y) ||
        !std::isfinite(line.point_b.x) || !std::isfinite(line.point_b.y) ||
        !std::isfinite(line.dead_zone) || line.dead_zone < 0.0) {
        throw std::runtime_error(
            "Camera '" + camera_id + "' line '" + line.line_id +
            "' coordinates and dead_zone must be finite.");
    }
    if (line.confirmation_frames < 1 || line.lost_track_frames < 1) {
        throw std::runtime_error(
            "Camera '" + camera_id + "' line '" + line.line_id +
            "' frame counts must be positive.");
    }
    if (line.entry_direction == CrossingDirection::None ||
        line.exit_direction == CrossingDirection::None ||
        line.entry_direction == line.exit_direction) {
        throw std::runtime_error(
            "Camera '" + camera_id + "' line '" + line.line_id +
            "' entry and exit directions must differ.");
    }
}

void validate_camera_config(const CameraCountingConfig& camera) {
    if (camera.camera_id.empty()) {
        throw std::runtime_error("Camera camera_id must not be empty.");
    }
    if (camera.opening_occupancy < 0) {
        throw std::runtime_error("Camera opening_occupancy must not be negative.");
    }
    std::unordered_set<std::string> line_ids;
    if (camera.lines.empty()) {
        validate_line(camera.camera_id, camera.line);
        line_ids.insert(camera.line.line_id);
    } else {
        for (const auto& line : camera.lines) {
            validate_line(camera.camera_id, line);
            if (!line_ids.insert(line.line_id).second) {
                throw std::runtime_error(
                    "Duplicate line_id '" + line.line_id + "' for camera '" +
                    camera.camera_id + "'.");
            }
        }
    }

    validate_threshold("tracking.track_high_thresh", camera.tracking.track_high_thresh);
    validate_threshold("tracking.track_low_thresh", camera.tracking.track_low_thresh);
    validate_threshold("tracking.new_track_thresh", camera.tracking.new_track_thresh);
    validate_threshold("tracking.match_thresh", camera.tracking.match_thresh);
    validate_threshold("tracking.conf_thresh", camera.tracking.conf_thresh);
    validate_threshold("tracking.iou_thresh", camera.tracking.iou_thresh);
    if (camera.tracking.track_buffer < 1 || camera.tracking.min_track_hits < 1) {
        throw std::runtime_error("Tracking track_buffer and min_track_hits must be positive.");
    }
    if (camera.tracking.person_class_id < 0) {
        throw std::runtime_error("Tracking person_class_id must not be negative.");
    }
    if (!std::isfinite(camera.tracking.geometric_filter.max_aspect_ratio) ||
        camera.tracking.geometric_filter.max_aspect_ratio <= 0.0 ||
        camera.tracking.geometric_filter.min_height_ratio < 0.0 ||
        camera.tracking.geometric_filter.min_height_ratio > 1.0 ||
        camera.tracking.geometric_filter.min_width_ratio < 0.0 ||
        camera.tracking.geometric_filter.min_width_ratio > 1.0 ||
        camera.tracking.geometric_filter.min_area_ratio < 0.0 ||
        camera.tracking.geometric_filter.min_area_ratio > 1.0) {
        throw std::runtime_error("Tracking geometric_filter values are invalid.");
    }
    if (!std::isfinite(camera.duplicate_prevention.cooldown_seconds) ||
        camera.duplicate_prevention.cooldown_seconds < 0.0) {
        throw std::runtime_error("Duplicate prevention cooldown_seconds must not be negative.");
    }

    std::unordered_set<std::string> region_ids;
    for (const auto& region : camera.polygons) {
        if (!region.enabled) {
            continue;
        }
        if (region.region_id.empty()) {
            throw std::runtime_error("Enabled polygon region_id must not be empty.");
        }
        if (!region_ids.insert(region.region_id).second) {
            throw std::runtime_error(
                "Duplicate polygon region_id '" + region.region_id + "' for camera '" +
                camera.camera_id + "'.");
        }
        if (region.vertices.size() < 3) {
            throw std::runtime_error(
                "Polygon region '" + region.region_id + "' must contain at least 3 vertices.");
        }
        for (const auto& vertex : region.vertices) {
            if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y)) {
                throw std::runtime_error(
                    "Polygon region '" + region.region_id +
                    "' contains non-finite coordinates.");
            }
        }
        if (!std::isfinite(region.overlap_threshold) ||
            region.overlap_threshold < 0.0 ||
            region.overlap_threshold > 1.0) {
            throw std::runtime_error(
                "Polygon region '" + region.region_id + "' overlap_threshold must be between 0 and 1.");
        }
        if (region.enter_confirmation_frames < 1 ||
            region.exit_confirmation_frames < 1 ||
            region.lost_grace_frames < 1) {
            throw std::runtime_error(
                "Polygon region '" + region.region_id + "' frame counts must be positive.");
        }
    }
}

CameraCountingConfig parse_camera_node(
    const JsonValue& node,
    const TrackerConfig& default_tracking,
    const DuplicatePreventionConfig& default_dup) {
    if (!node.is_object()) {
        throw std::runtime_error("Each camera configuration must be an object.");
    }
    CameraCountingConfig cam;
    cam.tracking = default_tracking;
    cam.duplicate_prevention = default_dup;

    if (const auto* v = node.get("camera_id")) cam.camera_id = v->as_string(cam.camera_id);
    if (const auto* v = node.get("id")) cam.camera_id = v->as_string(cam.camera_id);
    if (const auto* v = node.get("opening_occupancy")) cam.opening_occupancy = v->as_int(0);
    if (const auto* v = node.get("initial_occupancy")) cam.opening_occupancy = v->as_int(cam.opening_occupancy);
    if (const auto* v = node.get("allow_negative_occupancy")) cam.allow_negative_occupancy = v->as_bool(false);
    if (const auto* v = node.get("session_only")) cam.session_only = v->as_bool(false);
    if (const auto* v = node.get("workflow_mode")) cam.workflow_mode = parse_workflow_mode(v->as_string());
    if (const auto* daily_reset = node.get("daily_reset")) {
        if (!daily_reset->is_object()) {
            throw std::runtime_error("Camera daily_reset configuration must be an object.");
        }
        if (const auto* v = daily_reset->get("enabled")) {
            cam.daily_reporting.enabled = v->as_bool(true);
        }
        if (const auto* v = daily_reset->get("timezone")) {
            cam.daily_reporting.timezone = v->as_string(cam.daily_reporting.timezone);
        }
        if (const auto* v = daily_reset->get("reset_time")) {
            cam.daily_reporting.reset_time = v->as_string(cam.daily_reporting.reset_time);
        }
    }

    if (const auto* line = node.get("line")) {
        if (!line->is_object()) {
            throw std::runtime_error("Camera line configuration must be an object.");
        }
        if (const auto* v = line->get("enabled")) cam.line.enabled = v->as_bool(true);
        if (const auto* v = line->get("point_a")) cam.line.point_a = parse_point(*v);
        if (const auto* v = line->get("point_b")) cam.line.point_b = parse_point(*v);
        if (const auto* v = line->get("reference_width")) cam.line.reference_width = v->as_double(640.0);
        if (const auto* v = line->get("reference_height")) cam.line.reference_height = v->as_double(720.0);
        if (const auto* v = line->get("scale_to_frame")) cam.line.scale_to_frame = v->as_bool(false);
        if (const auto* v = line->get("dead_zone")) cam.line.dead_zone = v->as_double(8.0);
        if (const auto* v = line->get("crossing_confirmation_frames")) cam.line.confirmation_frames = v->as_int(2);
        if (const auto* v = line->get("confirmation_frames")) cam.line.confirmation_frames = v->as_int(cam.line.confirmation_frames);
        if (const auto* v = line->get("lost_track_frames")) cam.line.lost_track_frames = v->as_int(30);
        if (const auto* v = line->get("line_id")) cam.line.line_id = v->as_string(cam.line.line_id);
        if (const auto* v = line->get("id")) cam.line.line_id = v->as_string(cam.line.line_id);
        if (const auto* v = line->get("entry_direction")) cam.line.entry_direction = parse_crossing_direction(v->as_string());
        if (const auto* v = line->get("exit_direction")) cam.line.exit_direction = parse_crossing_direction(v->as_string());
    }
    if (const auto* v = node.get("entry_direction")) cam.line.entry_direction = parse_crossing_direction(v->as_string());
    if (const auto* v = node.get("exit_direction")) cam.line.exit_direction = parse_crossing_direction(v->as_string());
    if (const auto* v = node.get("dead_zone")) cam.line.dead_zone = v->as_double(cam.line.dead_zone);
    if (const auto* v = node.get("crossing_confirmation_frames")) cam.line.confirmation_frames = v->as_int(cam.line.confirmation_frames);
    if (const auto* v = node.get("lost_track_frames")) cam.line.lost_track_frames = v->as_int(cam.line.lost_track_frames);
    if (const auto* v = node.get("line_id")) cam.line.line_id = v->as_string(cam.line.line_id);

    if (const auto* lines = node.get("lines")) {
        if (!lines->is_array()) {
            throw std::runtime_error("Camera lines must be an array.");
        }
        cam.lines.clear();
        for (const auto& line_node : *lines->as_array()) {
            if (!line_node.is_object()) {
                throw std::runtime_error("Each line configuration must be an object.");
            }
            LineConfig line = cam.line;
            if (const auto* v = line_node.get("line_id")) line.line_id = v->as_string(line.line_id);
            if (const auto* v = line_node.get("id")) line.line_id = v->as_string(line.line_id);
            if (const auto* v = line_node.get("enabled")) line.enabled = v->as_bool(true);
            if (const auto* v = line_node.get("point_a")) line.point_a = parse_point(*v);
            if (const auto* v = line_node.get("point_b")) line.point_b = parse_point(*v);
            if (const auto* v = line_node.get("reference_width")) line.reference_width = v->as_double(640.0);
            if (const auto* v = line_node.get("reference_height")) line.reference_height = v->as_double(720.0);
            if (const auto* v = line_node.get("scale_to_frame")) line.scale_to_frame = v->as_bool(false);
            if (const auto* v = line_node.get("dead_zone")) line.dead_zone = v->as_double(8.0);
            if (const auto* v = line_node.get("crossing_confirmation_frames")) line.confirmation_frames = v->as_int(2);
            if (const auto* v = line_node.get("confirmation_frames")) line.confirmation_frames = v->as_int(line.confirmation_frames);
            if (const auto* v = line_node.get("lost_track_frames")) line.lost_track_frames = v->as_int(30);
            if (const auto* v = line_node.get("entry_direction")) line.entry_direction = parse_crossing_direction(v->as_string());
            if (const auto* v = line_node.get("exit_direction")) line.exit_direction = parse_crossing_direction(v->as_string());
            cam.lines.push_back(line);
        }
    }

    if (const auto* dup = node.get("duplicate_prevention")) {
        if (!dup->is_object()) {
            throw std::runtime_error("Camera duplicate_prevention configuration must be an object.");
        }
        if (const auto* v = dup->get("enabled")) cam.duplicate_prevention.enabled = v->as_bool(true);
        if (const auto* v = dup->get("cooldown_seconds")) cam.duplicate_prevention.cooldown_seconds = v->as_double(3.0);
    }
    if (const auto* v = node.get("duplicate_prevention_enabled")) cam.duplicate_prevention.enabled = v->as_bool(true);
    if (const auto* v = node.get("duplicate_cooldown_seconds")) cam.duplicate_prevention.cooldown_seconds = v->as_double(3.0);

    if (const auto* trk = node.get("tracking")) {
        if (!trk->is_object()) {
            throw std::runtime_error("Camera tracking configuration must be an object.");
        }
        if (const auto* v = trk->get("enabled")) cam.tracking.enabled = v->as_bool(true);
        if (const auto* v = trk->get("track_high_thresh")) cam.tracking.track_high_thresh = v->as_double(0.25);
        if (const auto* v = trk->get("track_low_thresh")) cam.tracking.track_low_thresh = v->as_double(0.10);
        if (const auto* v = trk->get("new_track_thresh")) cam.tracking.new_track_thresh = v->as_double(0.25);
        if (const auto* v = trk->get("match_thresh")) cam.tracking.match_thresh = v->as_double(0.80);
        if (const auto* v = trk->get("conf_thresh")) cam.tracking.conf_thresh = v->as_double(0.35);
        if (const auto* v = trk->get("iou_thresh")) cam.tracking.iou_thresh = v->as_double(0.45);
        if (const auto* v = trk->get("track_buffer")) cam.tracking.track_buffer = v->as_int(30);
        if (const auto* v = trk->get("min_track_hits")) cam.tracking.min_track_hits = v->as_int(1);
        if (const auto* v = trk->get("person_class_id")) cam.tracking.person_class_id = v->as_int(0);
        if (const auto* geometric = trk->get("geometric_filter")) {
            if (!geometric->is_object()) {
                throw std::runtime_error("Tracking geometric_filter must be an object.");
            }
            if (const auto* v = geometric->get("enabled")) {
                cam.tracking.geometric_filter.enabled = v->as_bool(false);
            }
            if (const auto* v = geometric->get("max_aspect_ratio")) {
                cam.tracking.geometric_filter.max_aspect_ratio = v->as_double(6.0);
            }
            if (const auto* v = geometric->get("min_height_ratio")) {
                cam.tracking.geometric_filter.min_height_ratio = v->as_double(0.0);
            }
            if (const auto* v = geometric->get("min_width_ratio")) {
                cam.tracking.geometric_filter.min_width_ratio = v->as_double(0.0);
            }
            if (const auto* v = geometric->get("min_area_ratio")) {
                cam.tracking.geometric_filter.min_area_ratio = v->as_double(0.0);
            }
        }
    }

    if (const auto* polys = node.get("polygons")) {
        if (const auto* arr = polys->as_array()) {
            for (const auto& pnode : *arr) {
                if (!pnode.is_object()) {
                    throw std::runtime_error("Each polygon configuration must be an object.");
                }
                PolygonRegionConfig region;
                if (const auto* v = pnode.get("region_id")) region.region_id = v->as_string(region.region_id);
                if (const auto* v = pnode.get("id")) region.region_id = v->as_string(region.region_id);
                if (const auto* v = pnode.get("name")) region.name = v->as_string(region.name);
                if (const auto* v = pnode.get("enabled")) region.enabled = v->as_bool(true);
                if (const auto* v = pnode.get("overlap_threshold")) region.overlap_threshold = v->as_double(0.20);
                if (const auto* v = pnode.get("evaluation_mode")) region.evaluation_mode = parse_eval_mode(v->as_string());
                if (const auto* v = pnode.get("enter_confirmation_frames")) region.enter_confirmation_frames = v->as_int(1);
                if (const auto* v = pnode.get("exit_confirmation_frames")) region.exit_confirmation_frames = v->as_int(2);
                if (const auto* v = pnode.get("lost_grace_frames")) region.lost_grace_frames = v->as_int(30);
                if (const auto* v = pnode.get("contributes_to_camera_occupancy")) region.contributes_to_camera_occupancy = v->as_bool(true);
                if (const auto* verts = pnode.get("vertices")) {
                    if (const auto* varr = verts->as_array()) {
                        for (const auto& pt : *varr) {
                            region.vertices.push_back(parse_point(pt));
                        }
                    } else {
                        throw std::runtime_error("Polygon vertices must be an array.");
                    }
                }
                if (const auto* pts = pnode.get("points")) {
                    if (const auto* varr = pts->as_array()) {
                        for (const auto& pt : *varr) {
                            region.vertices.push_back(parse_point(pt));
                        }
                    } else {
                        throw std::runtime_error("Polygon points must be an array.");
                    }
                }
                cam.polygons.push_back(std::move(region));
            }
        } else {
            throw std::runtime_error("Camera polygons must be an array.");
        }
    }

    validate_camera_config(cam);
    return cam;
}

std::string escape_json(const std::string& input) {
    std::ostringstream oss;
    for (char c : input) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default: oss << c; break;
        }
    }
    return oss.str();
}

} // namespace

PeopleCountingConfig ConfigParser::load_from_json_file(const std::string& file_path) {
    std::ifstream ifs(file_path);
    if (!ifs.is_open()) {
        throw std::runtime_error("Cannot open configuration file: " + file_path);
    }
    std::ostringstream buffer;
    buffer << ifs.rdbuf();
    return parse_json_string(buffer.str());
}

PeopleCountingConfig ConfigParser::parse_json_string(const std::string& json_text) {
    MiniJsonParser parser(json_text);
    const JsonValue root = parser.parse();
    if (!root.is_object()) {
        throw std::runtime_error("People Counting configuration root must be a JSON object.");
    }
    PeopleCountingConfig cfg;

    TrackerConfig default_tracking;
    DuplicatePreventionConfig default_dup;

    if (const auto* v = root.get("persistence_path")) {
        cfg.persistence_path = v->as_string();
    }
    if (const auto* trk = root.get("tracking")) {
        if (!trk->is_object()) {
            throw std::runtime_error("Top-level tracking configuration must be an object.");
        }
        if (const auto* v = trk->get("enabled")) default_tracking.enabled = v->as_bool(true);
        if (const auto* v = trk->get("track_high_thresh")) default_tracking.track_high_thresh = v->as_double(0.25);
        if (const auto* v = trk->get("track_low_thresh")) default_tracking.track_low_thresh = v->as_double(0.10);
        if (const auto* v = trk->get("new_track_thresh")) default_tracking.new_track_thresh = v->as_double(0.25);
        if (const auto* v = trk->get("match_thresh")) default_tracking.match_thresh = v->as_double(0.80);
        if (const auto* v = trk->get("conf_thresh")) default_tracking.conf_thresh = v->as_double(0.35);
        if (const auto* v = trk->get("iou_thresh")) default_tracking.iou_thresh = v->as_double(0.45);
        if (const auto* v = trk->get("track_buffer")) default_tracking.track_buffer = v->as_int(30);
        if (const auto* v = trk->get("min_track_hits")) default_tracking.min_track_hits = v->as_int(1);
        if (const auto* v = trk->get("person_class_id")) default_tracking.person_class_id = v->as_int(0);
        if (const auto* geometric = trk->get("geometric_filter")) {
            if (!geometric->is_object()) {
                throw std::runtime_error("Top-level geometric_filter must be an object.");
            }
            if (const auto* v = geometric->get("enabled")) {
                default_tracking.geometric_filter.enabled = v->as_bool(false);
            }
            if (const auto* v = geometric->get("max_aspect_ratio")) {
                default_tracking.geometric_filter.max_aspect_ratio = v->as_double(6.0);
            }
            if (const auto* v = geometric->get("min_height_ratio")) {
                default_tracking.geometric_filter.min_height_ratio = v->as_double(0.0);
            }
            if (const auto* v = geometric->get("min_width_ratio")) {
                default_tracking.geometric_filter.min_width_ratio = v->as_double(0.0);
            }
            if (const auto* v = geometric->get("min_area_ratio")) {
                default_tracking.geometric_filter.min_area_ratio = v->as_double(0.0);
            }
        }
    }
    if (const auto* dup = root.get("duplicate_prevention")) {
        if (!dup->is_object()) {
            throw std::runtime_error(
                "Top-level duplicate_prevention configuration must be an object.");
        }
        if (const auto* v = dup->get("enabled")) default_dup.enabled = v->as_bool(true);
        if (const auto* v = dup->get("cooldown_seconds")) default_dup.cooldown_seconds = v->as_double(3.0);
    }

    if (const auto* cams = root.get("cameras")) {
        if (const auto* arr = cams->as_array()) {
            for (const auto& cnode : *arr) {
                cfg.cameras.push_back(parse_camera_node(cnode, default_tracking, default_dup));
            }
        } else {
            throw std::runtime_error("Top-level cameras must be an array.");
        }
    } else if (root.get("camera_id") != nullptr || root.get("counting") != nullptr) {
        if (const auto* counting = root.get("counting")) {
            cfg.cameras.push_back(parse_camera_node(*counting, default_tracking, default_dup));
        } else {
            cfg.cameras.push_back(parse_camera_node(root, default_tracking, default_dup));
        }
    }

    std::unordered_set<std::string> camera_ids;
    for (const auto& camera : cfg.cameras) {
        if (!camera_ids.insert(camera.camera_id).second) {
            throw std::runtime_error("Duplicate camera_id: " + camera.camera_id);
        }
    }

    return cfg;
}

std::string ConfigParser::to_json(const CountingEvent& event) {
    std::ostringstream oss;
    oss << "{"
        << "\"event_id\":\"" << escape_json(event.event_id) << "\","
        << "\"camera_id\":\"" << escape_json(event.camera_id) << "\","
        << "\"region_id\":\"" << escape_json(event.region_id) << "\","
        << "\"line_id\":\"" << escape_json(event.line_id) << "\","
        << "\"track_id\":" << event.track_id << ","
        << "\"event_type\":\"" << to_string(event.event_type) << "\","
        << "\"source\":\"" << to_string(event.source) << "\","
        << "\"direction\":\"" << to_string(event.direction) << "\","
        << "\"timestamp\":\"" << escape_json(event.timestamp_iso) << "\","
        << "\"timestamp_ms\":" << event.timestamp_ms << ","
        << "\"occupancy\":" << event.occupancy_after
        << "}";
    return oss.str();
}

std::string ConfigParser::to_json(const OccupancySnapshot& snapshot) {
    std::ostringstream oss;
    oss << "{"
        << "\"camera_id\":\"" << escape_json(snapshot.camera_id) << "\","
        << "\"opening_occupancy\":" << snapshot.opening_occupancy << ","
        << "\"total_entries\":" << snapshot.total_entries << ","
        << "\"total_exits\":" << snapshot.total_exits << ","
        << "\"current_occupancy\":" << snapshot.current_occupancy << ","
        << "\"session_entries\":" << snapshot.session_entries << ","
        << "\"session_exits\":" << snapshot.session_exits << ","
        << "\"active_tracks\":" << snapshot.active_tracks << ","
        << "\"active_track_ids\":[";
    for (std::size_t i = 0; i < snapshot.active_track_ids.size(); ++i) {
        if (i > 0) {
            oss << ",";
        }
        oss << snapshot.active_track_ids[i];
    }
    oss << "],"
        << "\"unique_people_count\":" << snapshot.unique_people_count << ","
        << "\"regions\":[";
    for (std::size_t i = 0; i < snapshot.regions.size(); ++i) {
        if (i > 0) {
            oss << ",";
        }
        const auto& region = snapshot.regions[i];
        oss << "{\"region_id\":\"" << escape_json(region.region_id)
            << "\",\"name\":\"" << escape_json(region.name)
            << "\",\"total_entries\":" << region.total_entries
            << ",\"total_exits\":" << region.total_exits
            << ",\"current_occupancy\":" << region.current_occupancy
            << ",\"active_occupant_ids\":[";
        for (std::size_t j = 0; j < region.active_occupant_ids.size(); ++j) {
            if (j > 0) {
                oss << ",";
            }
            oss << region.active_occupant_ids[j];
        }
        oss << "]}";
    }
    oss << "]"
        << "}";
    return oss.str();
}

std::string ConfigParser::to_json(const AggregatedOccupancy& aggregated) {
    std::ostringstream oss;
    oss << "{"
        << "\"total_opening_occupancy\":" << aggregated.total_opening_occupancy << ","
        << "\"total_entries\":" << aggregated.total_entries << ","
        << "\"total_exits\":" << aggregated.total_exits << ","
        << "\"total_current_occupancy\":" << aggregated.total_current_occupancy << ","
        << "\"active_cameras\":" << aggregated.active_cameras << ","
        << "\"total_active_tracks\":" << aggregated.total_active_tracks
        << "}";
    return oss.str();
}

} // namespace safelens::people_counting
