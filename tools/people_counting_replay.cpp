#include "people_counting/config_parser.hpp"
#include "people_counting/people_counting_processor.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

using namespace safelens::people_counting;

namespace {

struct JsonValue;
using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    using Storage = std::variant<
        std::nullptr_t, bool, double, std::string, JsonArray, JsonObject>;
    Storage value{nullptr};

    bool is_object() const { return std::holds_alternative<JsonObject>(value); }
    bool is_array() const { return std::holds_alternative<JsonArray>(value); }
    bool is_bool() const { return std::holds_alternative<bool>(value); }
    bool is_null() const { return std::holds_alternative<std::nullptr_t>(value); }
    bool is_number() const { return std::holds_alternative<double>(value); }
    bool is_string() const { return std::holds_alternative<std::string>(value); }

    const JsonObject& object() const { return std::get<JsonObject>(value); }
    const JsonArray& array() const { return std::get<JsonArray>(value); }
    double number() const { return std::get<double>(value); }
    const std::string& string() const { return std::get<std::string>(value); }

    const JsonValue* get(const std::string& key) const {
        const auto& object_value = object();
        const auto it = object_value.find(key);
        return it == object_value.end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input)
        : input_(input) {}

    JsonValue parse() {
        skip_whitespace();
        JsonValue value = parse_value();
        skip_whitespace();
        if (position_ != input_.size()) {
            fail("Unexpected trailing JSON content.");
        }
        return value;
    }

private:
    const std::string& input_;
    std::size_t position_ = 0;

    [[noreturn]] void fail(const std::string& message) const {
        throw std::runtime_error(
            message + " at byte " + std::to_string(position_) + ".");
    }

    void skip_whitespace() {
        while (position_ < input_.size() &&
               std::isspace(static_cast<unsigned char>(input_[position_]))) {
            ++position_;
        }
    }

    bool consume(char character) {
        skip_whitespace();
        if (position_ < input_.size() && input_[position_] == character) {
            ++position_;
            return true;
        }
        return false;
    }

    JsonValue parse_value() {
        skip_whitespace();
        if (position_ >= input_.size()) {
            fail("Unexpected end of JSON.");
        }
        switch (input_[position_]) {
            case '{': return parse_object();
            case '[': return JsonValue{parse_array()};
            case '"': return JsonValue{parse_string()};
            case 't': return parse_literal("true", true);
            case 'f': return parse_literal("false", false);
            case 'n': return parse_literal("null", nullptr);
            default:
                if (input_[position_] == '-' ||
                    std::isdigit(static_cast<unsigned char>(input_[position_]))) {
                    return JsonValue{parse_number()};
                }
                fail("Invalid JSON value.");
        }
    }

    JsonValue parse_object() {
        ++position_;
        JsonObject object;
        skip_whitespace();
        if (consume('}')) {
            return JsonValue{std::move(object)};
        }
        while (true) {
            skip_whitespace();
            if (position_ >= input_.size() || input_[position_] != '"') {
                fail("Expected an object key.");
            }
            std::string key = parse_string();
            if (!consume(':')) {
                fail("Expected ':' after object key.");
            }
            object.emplace(std::move(key), parse_value());
            if (consume('}')) {
                return JsonValue{std::move(object)};
            }
            if (!consume(',')) {
                fail("Expected ',' or '}' in object.");
            }
        }
    }

    JsonArray parse_array() {
        ++position_;
        JsonArray array;
        skip_whitespace();
        if (consume(']')) {
            return array;
        }
        while (true) {
            array.push_back(parse_value());
            if (consume(']')) {
                return array;
            }
            if (!consume(',')) {
                fail("Expected ',' or ']' in array.");
            }
        }
    }

    std::string parse_string() {
        ++position_;
        std::string output;
        while (position_ < input_.size()) {
            const char character = input_[position_++];
            if (character == '"') {
                return output;
            }
            if (character == '\\') {
                if (position_ >= input_.size()) {
                    fail("Incomplete JSON escape.");
                }
                const char escaped = input_[position_++];
                switch (escaped) {
                    case '"': output.push_back('"'); break;
                    case '\\': output.push_back('\\'); break;
                    case '/': output.push_back('/'); break;
                    case 'b': output.push_back('\b'); break;
                    case 'f': output.push_back('\f'); break;
                    case 'n': output.push_back('\n'); break;
                    case 'r': output.push_back('\r'); break;
                    case 't': output.push_back('\t'); break;
                    default: fail("Unsupported JSON escape.");
                }
            } else {
                output.push_back(character);
            }
        }
        fail("Unterminated JSON string.");
    }

    double parse_number() {
        const std::size_t start = position_;
        if (input_[position_] == '-') {
            ++position_;
        }
        if (position_ >= input_.size()) {
            fail("Incomplete JSON number.");
        }
        if (input_[position_] == '0') {
            ++position_;
        } else {
            while (position_ < input_.size() &&
                   std::isdigit(static_cast<unsigned char>(input_[position_]))) {
                ++position_;
            }
        }
        if (position_ < input_.size() && input_[position_] == '.') {
            ++position_;
            const std::size_t fraction_start = position_;
            while (position_ < input_.size() &&
                   std::isdigit(static_cast<unsigned char>(input_[position_]))) {
                ++position_;
            }
            if (position_ == fraction_start) {
                fail("Invalid JSON fraction.");
            }
        }
        if (position_ < input_.size() &&
            (input_[position_] == 'e' || input_[position_] == 'E')) {
            ++position_;
            if (position_ < input_.size() &&
                (input_[position_] == '+' || input_[position_] == '-')) {
                ++position_;
            }
            const std::size_t exponent_start = position_;
            while (position_ < input_.size() &&
                   std::isdigit(static_cast<unsigned char>(input_[position_]))) {
                ++position_;
            }
            if (position_ == exponent_start) {
                fail("Invalid JSON exponent.");
            }
        }
        const std::string token = input_.substr(start, position_ - start);
        std::size_t parsed = 0;
        double value = 0.0;
        try {
            value = std::stod(token, &parsed);
        } catch (...) {
            fail("Invalid JSON number.");
        }
        if (parsed != token.size() || !std::isfinite(value)) {
            fail("Invalid JSON number.");
        }
        return value;
    }

    template <typename T>
    JsonValue parse_literal(const char* literal, T value) {
        const std::string expected(literal);
        if (input_.compare(position_, expected.size(), expected) != 0) {
            fail("Invalid JSON literal.");
        }
        position_ += expected.size();
        return JsonValue{value};
    }
};

struct CliOptions {
    std::filesystem::path fixture;
    std::filesystem::path manifest;
    std::filesystem::path cpp_config;
    std::filesystem::path output;
    std::filesystem::path database;
};

struct Frame {
    std::string camera_id;
    std::int64_t frame_index = -1;
    std::int64_t timestamp_ms = -1;
    int width = 0;
    int height = 0;
    std::vector<Detection> detections;
};

struct CameraResult {
    std::string camera_id;
    int total_entries = 0;
    int total_exits = 0;
    int current_occupancy = 0;
    int session_entries = 0;
    int session_exits = 0;
    int unique_person_count = 0;
    bool polygon_requested = false;
    std::vector<CountingEvent> events;
};

std::filesystem::path resolve_existing_file(
    const std::string& value,
    const std::string& label) {
    const auto path = std::filesystem::absolute(
        std::filesystem::path(value).lexically_normal());
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error(label + " does not exist: " + path.string());
    }
    return path;
}

CliOptions parse_cli(int argc, char** argv) {
    CliOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument(argv[i]);
        auto next_value = [&]() -> std::string {
            if (i + 1 >= argc) {
                throw std::runtime_error("Missing value for " + argument);
            }
            return argv[++i];
        };
        if (argument == "--fixture") {
            options.fixture = next_value();
        } else if (argument == "--manifest") {
            options.manifest = next_value();
        } else if (argument == "--cpp-config") {
            options.cpp_config = next_value();
        } else if (argument == "--output") {
            options.output = next_value();
        } else if (argument == "--database") {
            options.database = next_value();
        } else if (argument == "--help") {
            std::cout
                << "Usage: people_counting_replay --fixture <jsonl> "
                   "--manifest <json> --cpp-config <json> --output <json> "
                   "[--database <sqlite>]\n";
            std::exit(0);
        } else {
            throw std::runtime_error("Unknown argument: " + argument);
        }
    }
    if (options.fixture.empty() || options.manifest.empty() ||
        options.cpp_config.empty() || options.output.empty()) {
        throw std::runtime_error(
            "--fixture, --manifest, --cpp-config, and --output are required.");
    }
    options.fixture = resolve_existing_file(options.fixture.string(), "Fixture");
    options.manifest = resolve_existing_file(options.manifest.string(), "Manifest");
    options.cpp_config =
        resolve_existing_file(options.cpp_config.string(), "C++ configuration");
    options.output = std::filesystem::absolute(options.output);
    if (options.database.empty()) {
        const auto unique =
            std::chrono::steady_clock::now().time_since_epoch().count();
        options.database =
            std::filesystem::temp_directory_path() /
            ("people-counting-replay-" + std::to_string(unique) + ".db");
    } else {
        options.database = std::filesystem::absolute(options.database);
        if (std::filesystem::exists(options.database)) {
            throw std::runtime_error(
                "Replay database already exists; refusing to overwrite: " +
                options.database.string());
        }
    }
    return options;
}

JsonValue read_json_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot open JSON file: " + path.string());
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    try {
        return JsonParser(buffer.str()).parse();
    } catch (const std::exception& exc) {
        throw std::runtime_error(
            "Invalid JSON in '" + path.string() + "': " + exc.what());
    }
}

std::string describe_json_value(const JsonValue& value) {
    if (value.is_null()) {
        return "null";
    }
    if (value.is_bool()) {
        return std::string("boolean(") +
               (std::get<bool>(value.value) ? "true)" : "false)");
    }
    if (value.is_number()) {
        std::ostringstream description;
        description << "number(" << value.number() << ")";
        return description.str();
    }
    if (value.is_string()) {
        return "string(\"" + value.string() + "\")";
    }
    if (value.is_array()) {
        return "array(size=" + std::to_string(value.array().size()) + ")";
    }

    std::ostringstream description;
    description << "object(keys=[";
    bool first = true;
    for (const auto& [key, unused] : value.object()) {
        (void)unused;
        if (!first) {
            description << ", ";
        }
        first = false;
        description << '"' << key << '"';
    }
    description << "])";
    return description.str();
}

const JsonValue& require_field(
    const JsonValue& parent,
    const std::string& key,
    const std::string& context,
    const std::string& expected_type) {
    if (!parent.is_object()) {
        throw std::runtime_error(
            context + ": expected object containing field '" + key +
            "'; expected " + expected_type + "; actual " +
            describe_json_value(parent) + ".");
    }
    const JsonValue* value = parent.get(key);
    if (value == nullptr) {
        throw std::runtime_error(
            context + ": missing required field '" + key + "'; expected " +
            expected_type + "; actual " + describe_json_value(parent) + ".");
    }
    return *value;
}

std::int64_t require_int(const JsonValue& value, const std::string& label) {
    if (!value.is_number()) {
        throw std::runtime_error(
            "Expected integer " + label + "; actual " +
            describe_json_value(value) + ".");
    }
    const double number = value.number();
    if (number < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
        number > static_cast<double>(std::numeric_limits<std::int64_t>::max()) ||
        std::floor(number) != number) {
        throw std::runtime_error("Invalid integer " + label + ".");
    }
    return static_cast<std::int64_t>(number);
}

int require_int32(const JsonValue& value, const std::string& label) {
    const std::int64_t number = require_int(value, label);
    if (number < std::numeric_limits<int>::min() ||
        number > std::numeric_limits<int>::max()) {
        throw std::runtime_error(
            "Integer " + label + " is outside the supported 32-bit range.");
    }
    return static_cast<int>(number);
}

double require_number(const JsonValue& value, const std::string& label) {
    if (!value.is_number()) {
        throw std::runtime_error(
            "Expected number " + label + "; actual " +
            describe_json_value(value) + ".");
    }
    return value.number();
}

std::string require_string(const JsonValue& value, const std::string& label) {
    if (!value.is_string()) {
        throw std::runtime_error(
            "Expected string " + label + "; actual " +
            describe_json_value(value) + ".");
    }
    return value.string();
}

std::vector<Frame> read_fixture(
    const std::filesystem::path& path,
    const std::filesystem::path& manifest_path,
    const std::filesystem::path& cpp_config_path,
    const JsonValue& manifest,
    const std::vector<std::string>& configured_camera_ids,
    std::vector<std::string>& camera_ids) {
    if (!manifest.is_object()) {
        throw std::runtime_error(
            "Manifest '" + manifest_path.string() +
            "' must be an object; actual " + describe_json_value(manifest) + ".");
    }
    const JsonValue* schema = manifest.get("schema_version");
    if (schema == nullptr) {
        throw std::runtime_error(
            "Manifest '" + manifest_path.string() +
            "' is missing required field 'schema_version'; expected integer.");
    }
    if (require_int(*schema, "Manifest '" + manifest_path.string() +
                                 "' field 'schema_version'") != 1) {
        throw std::runtime_error(
            "Manifest '" + manifest_path.string() +
            "' has unsupported schema_version; expected 1.");
    }

    std::vector<std::string> declared_camera_ids;
    if (const JsonValue* declared = manifest.get("camera_ids")) {
        if (!declared->is_array() || declared->array().empty()) {
            throw std::runtime_error(
                "Manifest '" + manifest_path.string() +
                "' field 'camera_ids' must be a non-empty array of strings; actual " +
                describe_json_value(*declared) + ".");
        }
        std::set<std::string> unique_ids;
        for (std::size_t index = 0; index < declared->array().size(); ++index) {
            const std::string label =
                "Manifest '" + manifest_path.string() + "' camera_ids[" +
                std::to_string(index) + "]";
            const std::string camera_id =
                require_string(declared->array()[index], label);
            if (camera_id.empty() || !unique_ids.insert(camera_id).second) {
                throw std::runtime_error(
                    label + " must be non-empty and unique.");
            }
            declared_camera_ids.push_back(camera_id);
        }
    } else if (const JsonValue* counting = manifest.get("counting_config")) {
        if (!counting->is_object()) {
            throw std::runtime_error(
                "Manifest '" + manifest_path.string() +
                "' field 'counting_config' must be an object; actual " +
                describe_json_value(*counting) + ".");
        }
        if (const JsonValue* camera = counting->get("camera_id")) {
            const std::string camera_id = require_string(
                *camera,
                "Manifest '" + manifest_path.string() +
                    "' field 'counting_config.camera_id");
            if (camera_id.empty()) {
                throw std::runtime_error(
                    "Manifest '" + manifest_path.string() +
                    "' field 'counting_config.camera_id' must not be empty.");
            }
            declared_camera_ids.push_back(camera_id);
        }
    }

    for (const auto& camera_id : declared_camera_ids) {
        if (std::find(
                configured_camera_ids.begin(),
                configured_camera_ids.end(),
                camera_id) == configured_camera_ids.end()) {
            std::ostringstream message;
            message << "Manifest '" << manifest_path.string()
                    << "' declares camera_id '" << camera_id
                    << "', but C++ configuration '"
                    << cpp_config_path.string()
                    << "' has no matching camera. "
                       "Configured camera IDs: [";
            for (std::size_t index = 0;
                 index < configured_camera_ids.size();
                 ++index) {
                if (index != 0) {
                    message << ", ";
                }
                message << configured_camera_ids[index];
            }
            message << "].";
            throw std::runtime_error(message.str());
        }
    }

    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot open fixture: " + path.string());
    }
    std::vector<Frame> frames;
    std::int64_t previous_frame = -1;
    std::int64_t previous_timestamp = -1;
    std::string line;
    std::size_t line_number = 0;
    std::set<std::string> observed_camera_ids;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty()) {
            continue;
        }
        JsonValue root;
        try {
            root = JsonParser(line).parse();
        } catch (const std::exception& exc) {
            throw std::runtime_error(
                "Fixture '" + path.string() + "' line " +
                std::to_string(line_number) + " contains invalid JSON: " +
                exc.what());
        }
        if (!root.is_object()) {
            throw std::runtime_error(
                "Fixture '" + path.string() + "' line " +
                std::to_string(line_number) +
                " must be an object; actual " + describe_json_value(root) + ".");
        }
        const std::string context =
            "Fixture '" + path.string() + "' line " +
            std::to_string(line_number);
        const JsonValue& schema_value =
            require_field(root, "schema_version", context, "integer");
        if (require_int(schema_value, context + " field 'schema_version'") != 1) {
            throw std::runtime_error(
                context + " has unsupported schema_version; expected 1.");
        }
        const std::int64_t frame_index =
            require_int(
                require_field(root, "frame_index", context, "integer"),
                context + " field 'frame_index'");
        const std::string frame_context =
            context + " frame " + std::to_string(frame_index);
        Frame frame;
        const JsonValue* camera = root.get("camera_id");
        if (camera != nullptr) {
            frame.camera_id =
                require_string(*camera, frame_context + " field 'camera_id'");
        } else if (declared_camera_ids.size() == 1) {
            frame.camera_id = declared_camera_ids.front();
        } else if (declared_camera_ids.empty() &&
                   configured_camera_ids.size() == 1) {
            frame.camera_id = configured_camera_ids.front();
        } else {
            throw std::runtime_error(
                frame_context +
                " is missing optional field 'camera_id'; expected a string or "
                "an unambiguous single-camera manifest/configuration; actual " +
                describe_json_value(root) + ".");
        }
        if (std::find(
                configured_camera_ids.begin(),
                configured_camera_ids.end(),
                frame.camera_id) == configured_camera_ids.end()) {
            throw std::runtime_error(
                frame_context + " uses camera_id '" + frame.camera_id +
                "', but C++ configuration '" + cpp_config_path.string() +
                "' has no matching camera.");
        }
        if (!declared_camera_ids.empty() &&
            std::find(
                declared_camera_ids.begin(),
                declared_camera_ids.end(),
                frame.camera_id) == declared_camera_ids.end()) {
            throw std::runtime_error(
                frame_context + " uses camera_id '" + frame.camera_id +
                "', which is not declared by manifest '" +
                manifest_path.string() + "'.");
        }
        observed_camera_ids.insert(frame.camera_id);
        frame.frame_index = frame_index;
        frame.timestamp_ms = require_int(
            require_field(root, "timestamp_ms", frame_context, "integer"),
            frame_context + " field 'timestamp_ms'");
        frame.width = require_int32(
            require_field(root, "frame_width", frame_context, "integer"),
            frame_context + " field 'frame_width'");
        frame.height = require_int32(
            require_field(root, "frame_height", frame_context, "integer"),
            frame_context + " field 'frame_height'");
        if (frame.frame_index < 0 || frame.timestamp_ms < 0 ||
            frame.frame_index <= previous_frame ||
            frame.timestamp_ms < previous_timestamp ||
            frame.width <= 0 || frame.height <= 0) {
            throw std::runtime_error(
                frame_context + " has invalid frame ordering, timestamp, or dimensions.");
        }

        const JsonValue& detections =
            require_field(root, "detections", frame_context, "array");
        if (!detections.is_array()) {
            throw std::runtime_error(
                frame_context + " field 'detections' must be an array; actual " +
                describe_json_value(detections) + ".");
        }
        std::unordered_set<int> seen_ids;
        for (std::size_t detection_index = 0;
             detection_index < detections.array().size();
             ++detection_index) {
            const auto& detection_value = detections.array()[detection_index];
            const std::string detection_context =
                frame_context + " detection " + std::to_string(detection_index);
            if (!detection_value.is_object()) {
                throw std::runtime_error(
                    detection_context + " must be an object; actual " +
                    describe_json_value(detection_value) + ".");
            }
            const int track_id = require_int32(
                require_field(
                    detection_value,
                    "track_id",
                    detection_context,
                    "integer"),
                detection_context + " field 'track_id'");
            const int class_id = require_int32(
                require_field(
                    detection_value,
                    "class_id",
                    detection_context,
                    "integer"),
                detection_context + " field 'class_id'");
            const double confidence = require_number(
                require_field(
                    detection_value,
                    "confidence",
                    detection_context,
                    "number"),
                detection_context + " field 'confidence'");
            const JsonValue& bbox = require_field(
                detection_value,
                "bbox",
                detection_context,
                "object");
            const JsonValue* hit_count_value = detection_value.get("hit_count");
            const int hit_count = hit_count_value == nullptr
                ? 1
                : require_int32(
                      *hit_count_value,
                      detection_context + " optional field 'hit_count'");
            if (track_id < 0 || class_id != 0 || hit_count < 1 ||
                confidence < 0.0 || confidence > 1.0 || !bbox.is_object()) {
                throw std::runtime_error(
                    detection_context +
                    " has invalid external detection data; expected non-negative "
                    "track_id, class_id 0, positive hit_count, confidence in [0,1], "
                    "and bbox object.");
            }
            if (!seen_ids.insert(track_id).second) {
                throw std::runtime_error(
                    detection_context + " has duplicate external tracking ID " +
                    std::to_string(track_id) + ".");
            }
            Detection detection;
            detection.track_id = track_id;
            detection.class_id = class_id;
            detection.confidence = confidence;
            detection.hit_count = hit_count;
            detection.box.x1 = require_number(
                require_field(bbox, "x1", detection_context + " bbox", "number"),
                detection_context + " bbox field 'x1'");
            detection.box.y1 = require_number(
                require_field(bbox, "y1", detection_context + " bbox", "number"),
                detection_context + " bbox field 'y1'");
            detection.box.x2 = require_number(
                require_field(bbox, "x2", detection_context + " bbox", "number"),
                detection_context + " bbox field 'x2'");
            detection.box.y2 = require_number(
                require_field(bbox, "y2", detection_context + " bbox", "number"),
                detection_context + " bbox field 'y2'");
            if (!detection.box.is_valid()) {
                throw std::runtime_error(
                    detection_context + " has an invalid bounding box.");
            }
            frame.detections.push_back(detection);
        }
        frames.push_back(std::move(frame));
        previous_frame = frame.frame_index;
        previous_timestamp = frame.timestamp_ms;
    }

    if (declared_camera_ids.empty()) {
        camera_ids.assign(
            observed_camera_ids.begin(),
            observed_camera_ids.end());
        if (camera_ids.empty() && configured_camera_ids.size() == 1) {
            camera_ids = configured_camera_ids;
        }
    } else {
        camera_ids = declared_camera_ids;
    }
    if (camera_ids.empty()) {
        throw std::runtime_error(
            "Fixture '" + path.string() +
            "' and manifest '" + manifest_path.string() +
            "' do not identify any camera; provide camera_ids, "
            "counting_config.camera_id, or frame camera_id values.");
    }

    if (const JsonValue* video = manifest.get("video")) {
        if (!video->is_object()) {
            throw std::runtime_error(
                "Manifest '" + manifest_path.string() +
                "' field 'video' must be an object; actual " +
                describe_json_value(*video) + ".");
        }
        if (const JsonValue* processed = video->get("processed_frames")) {
            const auto expected = require_int(
                *processed,
                "Manifest '" + manifest_path.string() +
                    "' field 'video.processed_frames'");
            if (expected < 0 ||
                static_cast<std::uint64_t>(expected) != frames.size()) {
                throw std::runtime_error(
                    "Manifest '" + manifest_path.string() +
                    "' reports " + std::to_string(expected) +
                    " processed frames, but fixture '" + path.string() +
                    "' contains " + std::to_string(frames.size()) + ".");
            }
        }
    }
    return frames;
}

std::string escape_json(const std::string& value) {
    std::ostringstream output;
    for (const unsigned char character : value) {
        switch (character) {
            case '"': output << "\\\""; break;
            case '\\': output << "\\\\"; break;
            case '\b': output << "\\b"; break;
            case '\f': output << "\\f"; break;
            case '\n': output << "\\n"; break;
            case '\r': output << "\\r"; break;
            case '\t': output << "\\t"; break;
            default:
                if (character < 0x20) {
                    output << "\\u" << std::hex << std::setw(4)
                           << std::setfill('0') << static_cast<int>(character)
                           << std::dec;
                } else {
                    output << static_cast<char>(character);
                }
        }
    }
    return output.str();
}

std::string event_json(
    const CountingEvent& event,
    const std::string& reporting_date) {
    std::ostringstream output;
    output << "{"
           << "\"event_id\":\"" << escape_json(event.event_id) << "\","
           << "\"event_type\":\"" << escape_json(to_string(event.event_type)) << "\","
           << "\"track_id\":" << event.track_id << ","
           << "\"direction\":\"" << escape_json(to_string(event.direction)) << "\","
           << "\"timestamp\":\"" << escape_json(event.timestamp_iso) << "\","
           << "\"timestamp_ms\":" << event.timestamp_ms << ","
           << "\"occupancy\":" << event.occupancy_after << ","
           << "\"reporting_date\":\""
           << escape_json(reporting_date) << "\"}";
    return output.str();
}

std::string json_array(const std::vector<int>& values) {
    std::ostringstream output;
    output << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        output << values[i];
    }
    output << ']';
    return output.str();
}

std::string detection_json(const TrackedPerson& person) {
    std::ostringstream output;
    output << std::setprecision(17)
           << "{\"track_id\":" << person.track_id << ","
           << "\"class_id\":0,"
           << "\"confidence\":" << person.confidence << ","
           << "\"hit_count\":" << person.hit_count << ","
           << "\"bbox\":{\"x1\":" << person.box.x1 << ","
           << "\"y1\":" << person.box.y1 << ","
           << "\"x2\":" << person.box.x2 << ","
           << "\"y2\":" << person.box.y2 << "}}";
    return output.str();
}

std::string camera_json(
    const CameraResult& camera,
    PeopleCountingProcessor& processor,
    const std::vector<DailyOccupancySummary>& daily_summaries,
    const std::map<std::string, DailyOccupancySummary>& historical) {
    if (daily_summaries.empty()) {
        throw std::runtime_error(
            "Replay result is missing a daily occupancy summary for camera '" +
            camera.camera_id + "'.");
    }
    std::ostringstream output;
    output << "{"
           << "\"camera_id\":\"" << escape_json(camera.camera_id) << "\","
           << "\"total_entries\":" << camera.total_entries << ","
           << "\"total_exits\":" << camera.total_exits << ","
           << "\"current_occupancy\":" << camera.current_occupancy << ","
           << "\"session_entries\":" << camera.session_entries << ","
           << "\"session_exits\":" << camera.session_exits << ","
           << "\"unique_person_count\":" << camera.unique_person_count << ","
           << "\"daily_summary\":{"
           << "\"reporting_date\":\""
           << escape_json(daily_summaries.front().reporting_date) << "\","
           << "\"entries\":" << daily_summaries.front().entries << ","
           << "\"exits\":" << daily_summaries.front().exits << ","
           << "\"net_occupancy_change\":"
           << daily_summaries.front().net_occupancy_change << ","
           << "\"timezone\":\"" << escape_json(daily_summaries.front().timezone)
           << "\",\"reset_time\":\""
           << escape_json(daily_summaries.front().reset_time) << "\"},"
           << "\"historical_daily_summaries\":{";
    bool first = true;
    for (const auto& [date, summary] : historical) {
        if (!first) {
            output << ',';
        }
        first = false;
        output << "\"" << escape_json(date) << "\":{"
               << "\"entries\":" << summary.entries << ","
               << "\"exits\":" << summary.exits << ","
               << "\"net_occupancy_change\":" << summary.net_occupancy_change
               << "}";
    }
    output << "},\"events\":[";
    for (std::size_t i = 0; i < camera.events.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        output << event_json(
            camera.events[i],
            processor.get_reporting_date(
                camera.camera_id,
                camera.events[i].timestamp_ms));
    }
    output << "],\"polygon\":";
    if (camera.polygon_requested) {
        output << "{\"status\":\"NOT_COMPARABLE\","
                  "\"reason\":\"Python occupancy/zone_engine.py is not implemented.\"}";
    } else {
        output << "{\"status\":\"NOT_REQUESTED\"}";
    }
    output << "}";
    return output.str();
}

template <typename Map>
const typename Map::mapped_type& require_map_entry(
    const Map& values,
    const std::string& camera_id,
    const std::string& result_name) {
    const auto it = values.find(camera_id);
    if (it == values.end()) {
        throw std::runtime_error(
            "Replay result is missing " + result_name + " for camera '" +
            camera_id + "'.");
    }
    return it->second;
}

void write_result(
    const std::filesystem::path& output,
    const std::vector<Frame>& frames,
    const std::vector<std::string>& camera_ids,
    PeopleCountingProcessor& processor,
    const std::map<std::string, CameraResult>& cameras,
    const std::map<std::string, std::vector<DailyOccupancySummary>>& daily_summaries,
    const std::map<std::string, std::map<std::string, DailyOccupancySummary>>& historical,
    const std::vector<std::string>& frame_json) {
    std::ofstream stream(output);
    if (!stream) {
        throw std::runtime_error("Cannot write replay output: " + output.string());
    }
    stream << "{"
           << "\"schema_version\":1,"
           << "\"implementation\":\"cpp\","
           << "\"frames\":[";
    for (std::size_t i = 0; i < frame_json.size(); ++i) {
        if (i != 0) {
            stream << ',';
        }
        stream << frame_json[i];
    }
    stream << "],\"cameras\":{";
    bool first_camera = true;
    for (const auto& camera_id : camera_ids) {
        if (!first_camera) {
            stream << ',';
        }
        first_camera = false;
        stream << "\"" << escape_json(camera_id) << "\":"
               << camera_json(
                   require_map_entry(cameras, camera_id, "camera data"),
                   processor,
                   require_map_entry(
                       daily_summaries,
                       camera_id,
                       "daily summary data"),
                   require_map_entry(
                       historical,
                       camera_id,
                       "historical summary data"));
    }
    const int total_entries =
        std::accumulate(cameras.begin(), cameras.end(), 0,
            [](int value, const auto& item) {
                return value + item.second.total_entries;
            });
    const int total_exits =
        std::accumulate(cameras.begin(), cameras.end(), 0,
            [](int value, const auto& item) {
                return value + item.second.total_exits;
            });
    const int final_occupancy =
        std::accumulate(cameras.begin(), cameras.end(), 0,
            [](int value, const auto& item) {
                return value + item.second.current_occupancy;
            });
    const int unique_people =
        std::accumulate(cameras.begin(), cameras.end(), 0,
            [](int value, const auto& item) {
                return value + item.second.unique_person_count;
            });
    stream << "},\"summary\":{"
           << "\"total_frames\":" << frames.size() << ","
           << "\"total_entries\":" << total_entries << ","
           << "\"total_exits\":" << total_exits << ","
           << "\"final_occupancy\":" << final_occupancy << ","
           << "\"unique_person_count\":" << unique_people << "}}\n";
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path database_to_cleanup;
    std::string current_operation = "validating command-line arguments";
    std::int64_t current_frame_index = -1;
    try {
        const CliOptions options = parse_cli(argc, argv);
        database_to_cleanup = options.database;
        current_operation = "loading fixture manifest";
        std::cout << "Loading tracking fixture...\n";
        const JsonValue manifest = read_json_file(options.manifest);
        current_operation = "loading C++ configuration";
        PeopleCountingConfig config =
            ConfigParser::load_from_json_file(options.cpp_config.string());
        if (config.cameras.empty()) {
            throw std::runtime_error("C++ configuration has no cameras.");
        }
        std::vector<std::string> configured_camera_ids;
        for (auto& camera : config.cameras) {
            camera.tracking.enabled = false;
            configured_camera_ids.push_back(camera.camera_id);
        }
        config.persistence_path = options.database.string();
        current_operation = "validating fixture and camera configuration";
        std::vector<std::string> camera_ids;
        const std::vector<Frame> frames =
            read_fixture(
                options.fixture,
                options.manifest,
                options.cpp_config,
                manifest,
                configured_camera_ids,
                camera_ids);
        std::cout << "Manifest validation: PASS\n"
                  << "Frames loaded: " << frames.size() << "\n"
                  << "External tracking IDs: ENABLED\n"
                  << "Internal tracker: DISABLED\n";

        current_operation = "initializing counting processor";
        PeopleCountingProcessor processor(config);
        std::map<std::string, CameraResult> cameras;
        std::map<std::string, std::vector<DailyOccupancySummary>> daily_summaries;
        std::map<std::string, std::map<std::string, DailyOccupancySummary>> historical;
        std::vector<std::string> frame_json;
        for (const auto& camera_id : camera_ids) {
            cameras[camera_id].camera_id = camera_id;
            historical[camera_id] = {};
        }
        for (const auto& camera : config.cameras) {
            if (std::find(
                    camera_ids.begin(),
                    camera_ids.end(),
                    camera.camera_id) != camera_ids.end()) {
                cameras[camera.camera_id].polygon_requested =
                    !camera.polygons.empty();
            }
        }

        std::cout << "Processing frames...\n";
        for (std::size_t frame_position = 0;
             frame_position < frames.size();
             ++frame_position) {
            const auto& frame = frames[frame_position];
            current_operation =
                "processing fixture frame " +
                std::to_string(frame_position + 1) + "/" +
                std::to_string(frames.size());
            current_frame_index = frame.frame_index;
            if (frame_position == 0 ||
                (frame_position + 1) % 100 == 0 ||
                frame_position + 1 == frames.size()) {
                std::cout << "Processing frame " << frame_position + 1
                          << "/" << frames.size() << '\n';
            }
            const CountingResult result = processor.process(
                frame.camera_id,
                frame.detections,
                frame.timestamp_ms,
                frame.width,
                frame.height,
                static_cast<std::uint64_t>(frame.frame_index + 1));
            if (!result.valid) {
                throw std::runtime_error(
                    "Replay failed at frame " +
                    std::to_string(frame.frame_index) + ": " +
                    result.error_message);
            }
            std::vector<int> active_ids;
            for (const auto& person : result.tracked_persons) {
                active_ids.push_back(person.track_id);
            }
            std::sort(active_ids.begin(), active_ids.end());
            std::ostringstream output;
            output << "{"
                   << "\"camera_id\":\"" << escape_json(frame.camera_id) << "\","
                   << "\"frame_index\":" << frame.frame_index << ","
                   << "\"timestamp_ms\":" << frame.timestamp_ms << ","
                   << "\"frame_width\":" << frame.width << ","
                   << "\"frame_height\":" << frame.height << ","
                   << "\"active_track_ids\":" << json_array(active_ids) << ","
                   << "\"active_person_count\":" << active_ids.size() << ","
                   << "\"unique_person_count\":"
                   << result.occupancy.unique_people_count << ","
                   << "\"detections\":[";
            for (std::size_t i = 0; i < result.tracked_persons.size(); ++i) {
                if (i != 0) {
                    output << ',';
                }
                output << detection_json(result.tracked_persons[i]);
            }
            output << "],"
                   << "\"events\":[";
            for (std::size_t i = 0; i < result.events.size(); ++i) {
                if (i != 0) {
                    output << ',';
                }
                output << event_json(
                    result.events[i],
                    processor.get_reporting_date(
                        frame.camera_id,
                        result.events[i].timestamp_ms));
            }
            output << "]}";
            frame_json.push_back(output.str());
        }

        current_frame_index = -1;
        std::cout << "Processing completed.\n";
        current_operation = "flushing persistence";
        processor.flush_persistence();
        current_operation = "collecting camera summaries";
        for (const auto& camera_id : camera_ids) {
            const auto snapshot = processor.get_camera_snapshot(camera_id);
            auto& camera = cameras[camera_id];
            camera.total_entries = snapshot.total_entries;
            camera.total_exits = snapshot.total_exits;
            camera.current_occupancy = snapshot.current_occupancy;
            camera.session_entries = snapshot.session_entries;
            camera.session_exits = snapshot.session_exits;
            camera.unique_person_count = snapshot.unique_people_count;
            camera.events = processor.get_events(camera_id, 1000);
            std::reverse(camera.events.begin(), camera.events.end());
            std::int64_t current_timestamp_ms = 0;
            for (const auto& frame : frames) {
                if (frame.camera_id == camera_id) {
                    current_timestamp_ms = frame.timestamp_ms;
                }
            }
            const std::string current_reporting_date =
                current_timestamp_ms == 0
                    ? ""
                    : processor.get_reporting_date(
                          camera_id,
                          current_timestamp_ms);
            daily_summaries[camera_id].push_back(
                current_reporting_date.empty()
                    ? processor.get_daily_summary(camera_id)
                    : processor.get_daily_summary(
                          camera_id,
                          current_reporting_date));
            for (const auto& event : camera.events) {
                const std::string date =
                    processor.get_reporting_date(camera_id, event.timestamp_ms);
                historical[camera_id][date] =
                    processor.get_daily_summary(camera_id, date);
            }
        }
        current_operation = "writing C++ results";
        std::cout << "Writing C++ results...\n";
        write_result(
            options.output,
            frames,
            camera_ids,
            processor,
            cameras,
            daily_summaries,
            historical,
            frame_json);
        std::cout << "C++ replay: PASS\n";
        if (std::filesystem::exists(database_to_cleanup)) {
            std::filesystem::remove(database_to_cleanup);
        }
        return 0;
    } catch (const std::out_of_range& exc) {
        if (!database_to_cleanup.empty()) {
            std::error_code error;
            std::filesystem::remove(database_to_cleanup, error);
        }
        std::cerr << "ERROR: Unexpected std::out_of_range during "
                  << current_operation;
        if (current_frame_index >= 0) {
            std::cerr << " (frame " << current_frame_index << ")";
        }
        std::cerr << ": " << exc.what() << '\n';
        return 1;
    } catch (const std::exception& exc) {
        if (!database_to_cleanup.empty()) {
            std::error_code error;
            std::filesystem::remove(database_to_cleanup, error);
        }
        std::cerr << "ERROR: Replay failed during " << current_operation;
        if (current_frame_index >= 0) {
            std::cerr << " (frame " << current_frame_index << ")";
        }
        std::cerr << ": " << exc.what() << '\n';
        return 1;
    } catch (...) {
        if (!database_to_cleanup.empty()) {
            std::error_code error;
            std::filesystem::remove(database_to_cleanup, error);
        }
        std::cerr << "ERROR: Replay failed during " << current_operation
                  << " with a non-standard exception.";
        if (current_frame_index >= 0) {
            std::cerr << " (frame " << current_frame_index << ")";
        }
        std::cerr << '\n';
        return 1;
    }
}
