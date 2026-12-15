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
    return JsonParser(buffer.str()).parse();
}

std::int64_t require_int(const JsonValue& value, const std::string& label) {
    if (!value.is_number()) {
        throw std::runtime_error("Expected numeric " + label + ".");
    }
    const double number = value.number();
    if (number < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
        number > static_cast<double>(std::numeric_limits<std::int64_t>::max()) ||
        std::floor(number) != number) {
        throw std::runtime_error("Invalid integer " + label + ".");
    }
    return static_cast<std::int64_t>(number);
}

std::string require_string(const JsonValue& value, const std::string& label) {
    if (!value.is_string()) {
        throw std::runtime_error("Expected string " + label + ".");
    }
    return value.string();
}

std::vector<Frame> read_fixture(
    const std::filesystem::path& path,
    const JsonValue& manifest,
    const std::vector<std::string>& camera_ids) {
    if (!manifest.is_object()) {
        throw std::runtime_error("Manifest root must be an object.");
    }
    const JsonValue* schema = manifest.get("schema_version");
    if (schema == nullptr || require_int(*schema, "schema_version") != 1) {
        throw std::runtime_error("Unsupported fixture schema_version.");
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
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty()) {
            continue;
        }
        const JsonValue root = JsonParser(line).parse();
        if (!root.is_object()) {
            throw std::runtime_error("Fixture line must be an object.");
        }
        const JsonValue* schema_value = root.get("schema_version");
        if (schema_value == nullptr ||
            require_int(*schema_value, "schema_version") != 1) {
            throw std::runtime_error(
                "Unsupported fixture schema_version at line " +
                std::to_string(line_number) + ".");
        }
        Frame frame;
        const JsonValue* camera = root.get("camera_id");
        frame.camera_id =
            camera == nullptr ? camera_ids.front() : require_string(*camera, "camera_id");
        if (std::find(camera_ids.begin(), camera_ids.end(), frame.camera_id) ==
            camera_ids.end()) {
            throw std::runtime_error(
                "Unknown camera_id '" + frame.camera_id + "' at line " +
                std::to_string(line_number) + ".");
        }
        frame.frame_index =
            require_int(*root.get("frame_index"), "frame_index");
        frame.timestamp_ms =
            require_int(*root.get("timestamp_ms"), "timestamp_ms");
        frame.width = static_cast<int>(require_int(*root.get("frame_width"), "frame_width"));
        frame.height =
            static_cast<int>(require_int(*root.get("frame_height"), "frame_height"));
        if (frame.frame_index <= previous_frame ||
            frame.timestamp_ms < previous_timestamp ||
            frame.width <= 0 || frame.height <= 0) {
            throw std::runtime_error(
                "Invalid frame ordering or dimensions at line " +
                std::to_string(line_number) + ".");
        }

        const JsonValue* detections = root.get("detections");
        if (detections == nullptr || !detections->is_array()) {
            throw std::runtime_error(
                "Missing detections array at line " +
                std::to_string(line_number) + ".");
        }
        std::unordered_set<int> seen_ids;
        for (const auto& detection_value : detections->array()) {
            if (!detection_value.is_object()) {
                throw std::runtime_error("Invalid detection object.");
            }
            const int track_id = static_cast<int>(
                require_int(*detection_value.get("track_id"), "track_id"));
            const int class_id = static_cast<int>(
                require_int(*detection_value.get("class_id"), "class_id"));
            const double confidence =
                detection_value.get("confidence")->number();
            const JsonValue* bbox = detection_value.get("bbox");
            if (track_id < 0 || class_id != 0 || confidence < 0.0 ||
                confidence > 1.0 || bbox == nullptr || !bbox->is_object()) {
                throw std::runtime_error(
                    "Invalid external detection at line " +
                    std::to_string(line_number) + ".");
            }
            if (!seen_ids.insert(track_id).second) {
                throw std::runtime_error(
                    "Duplicate external tracking ID " + std::to_string(track_id) +
                    " at line " + std::to_string(line_number) + ".");
            }
            Detection detection;
            detection.track_id = track_id;
            detection.class_id = class_id;
            detection.confidence = confidence;
            detection.box.x1 =
                bbox->get("x1")->number();
            detection.box.y1 =
                bbox->get("y1")->number();
            detection.box.x2 =
                bbox->get("x2")->number();
            detection.box.y2 =
                bbox->get("y2")->number();
            if (!detection.box.is_valid()) {
                throw std::runtime_error(
                    "Invalid bounding box at line " +
                    std::to_string(line_number) + ".");
            }
            frame.detections.push_back(detection);
        }
        frames.push_back(std::move(frame));
        previous_frame = frame.frame_index;
        previous_timestamp = frame.timestamp_ms;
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
                   cameras.at(camera_id),
                   processor,
                   daily_summaries.at(camera_id),
                   historical.at(camera_id));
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
    try {
        const CliOptions options = parse_cli(argc, argv);
        database_to_cleanup = options.database;
        const JsonValue manifest = read_json_file(options.manifest);
        PeopleCountingConfig config =
            ConfigParser::load_from_json_file(options.cpp_config.string());
        if (config.cameras.empty()) {
            throw std::runtime_error("C++ configuration has no cameras.");
        }
        std::vector<std::string> camera_ids;
        for (auto& camera : config.cameras) {
            camera.tracking.enabled = false;
            camera_ids.push_back(camera.camera_id);
        }
        config.persistence_path = options.database.string();
        const std::vector<Frame> frames =
            read_fixture(options.fixture, manifest, camera_ids);

        PeopleCountingProcessor processor(config);
        std::map<std::string, CameraResult> cameras;
        std::map<std::string, std::vector<DailyOccupancySummary>> daily_summaries;
        std::map<std::string, std::map<std::string, DailyOccupancySummary>> historical;
        std::vector<std::string> frame_json;
        for (const auto& camera_id : camera_ids) {
            cameras[camera_id].camera_id = camera_id;
        }
        for (const auto& camera : config.cameras) {
            cameras[camera.camera_id].polygon_requested = !camera.polygons.empty();
        }

        for (const auto& frame : frames) {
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

        processor.flush_persistence();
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
        write_result(
            options.output,
            frames,
            camera_ids,
            processor,
            cameras,
            daily_summaries,
            historical,
            frame_json);
        if (std::filesystem::exists(database_to_cleanup)) {
            std::filesystem::remove(database_to_cleanup);
        }
        return 0;
    } catch (const std::exception& exc) {
        if (!database_to_cleanup.empty() &&
            std::filesystem::exists(database_to_cleanup)) {
            std::error_code error;
            std::filesystem::remove(database_to_cleanup, error);
        }
        std::cerr << "ERROR: " << exc.what() << '\n';
        return 1;
    }
}
