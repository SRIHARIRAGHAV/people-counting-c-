#include "people_counting/bytetrack_manager.hpp"
#include "people_counting/config_parser.hpp"
#include "people_counting/direction_detector.hpp"
#include "people_counting/duplicate_prevention.hpp"
#include "people_counting/line_counter.hpp"
#include "people_counting/occupancy_manager.hpp"
#include "people_counting/people_counting_processor.hpp"
#include "people_counting/safelens_adapter.hpp"
#include "people_counting/zone_engine.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef PEOPLE_COUNTING_WITH_SQLITE
#include <sqlite3.h>
#endif

using namespace safelens::people_counting;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

Detection detection(int id, double y, double confidence = 0.9) {
    return Detection{{40.0, y, 60.0, y + 20.0}, confidence, 0, id, 1};
}

CameraCountingConfig line_camera(const std::string& camera_id) {
    CameraCountingConfig camera;
    camera.camera_id = camera_id;
    camera.line.point_a = {0.0, 50.0};
    camera.line.point_b = {100.0, 50.0};
    camera.line.confirmation_frames = 2;
    camera.line.dead_zone = 0.0;
    camera.duplicate_prevention.cooldown_seconds = 0.0;
    return camera;
}

void test_direction_detector() {
    DirectionDetector detector({0.0, 100.0}, {200.0, 100.0}, 3, 5.0);
    check(detector.update(5, {50.0, 80.0}) == CrossingDirection::None,
          "direction initial side");
    check(detector.update(5, {50.0, 120.0}) == CrossingDirection::None,
          "direction candidate");
    check(detector.update(5, {50.0, 100.0}) == CrossingDirection::None,
          "dead zone cancels candidate");
    check(!detector.has_pending_candidate(5), "dead zone clears candidate");

    DirectionDetector confirmed({0.0, 100.0}, {200.0, 100.0}, 2);
    confirmed.update(2, {50.0, 80.0});
    confirmed.update(2, {50.0, 120.0});
    check(confirmed.update(2, {50.0, 120.0}) == CrossingDirection::AtoB,
          "confirmed entry direction");
    confirmed.update(2, {50.0, 80.0});
    check(confirmed.update(2, {50.0, 80.0}) == CrossingDirection::BtoA,
          "confirmed exit direction");
}

void test_line_counting() {
    PeopleCountingConfig config;
    config.cameras.push_back(line_camera("cam-line"));
    PeopleCountingProcessor processor(config);

    check(processor.process("cam-line", {detection(7, 10)}, 1000).events.empty(),
          "line initial side");
    check(processor.process("cam-line", {detection(7, 35)}, 2000).events.empty(),
          "line candidate frame one");
    auto crossing = processor.process("cam-line", {detection(7, 45)}, 3000);
    check(crossing.events.size() == 1 &&
              crossing.events.front().event_type == CountingEventType::Entry,
          "line entry event");
    check(crossing.occupancy.current_occupancy == 1, "line entry occupancy");
    check(processor.process("cam-line", {detection(7, 46)}, 4000).events.empty(),
          "line standing does not repeat");

    auto exit_crossing = processor.process(
        "cam-line", {detection(7, 10)}, 5000);
    check(exit_crossing.events.empty(), "line exit candidate frame one");
    exit_crossing = processor.process("cam-line", {detection(7, 10)}, 6000);
    check(exit_crossing.events.size() == 1 &&
              exit_crossing.events.front().event_type == CountingEventType::Exit,
          "line exit event");
    check(exit_crossing.occupancy.current_occupancy == 0,
          "line exit occupancy");

    check(processor.process(
              "cam-line",
              {Detection{{80.0, 10.0, 100.0, 30.0}, 0.9, 0, 7, 1}},
              7000)
              .events.empty(),
          "parallel movement remains on one side");

    PeopleCountingProcessor duplicate_processor(config);
    duplicate_processor.process("cam-line", {detection(8, 10)}, 5000, 0, 0, 4);
    auto duplicate_frame =
        duplicate_processor.process("cam-line", {detection(8, 45)}, 5000, 0, 0, 4);
    check(duplicate_frame.events.empty(), "duplicate frame suppressed");

    auto invalid = processor.process(
        "cam-line", {Detection{{0.0, 0.0, 0.0, 10.0}, 0.9, 0, 11, 1}}, 6000);
    check(!invalid.valid && invalid.error_message.find("bounding box") != std::string::npos,
          "invalid person detection rejected");

    PeopleCountingConfig turn_back_config;
    CameraCountingConfig turn_back = line_camera("cam-turn");
    turn_back.line.confirmation_frames = 3;
    turn_back_config.cameras.push_back(turn_back);
    PeopleCountingProcessor turn_back_processor(turn_back_config);
    turn_back_processor.process("cam-turn", {detection(9, 10)}, 1000);
    turn_back_processor.process("cam-turn", {detection(9, 45)}, 2000);
    check(turn_back_processor.process("cam-turn", {detection(9, 10)}, 3000).events.empty(),
          "turn-around cancels crossing");

    PeopleCountingConfig lost_config;
    CameraCountingConfig lost = line_camera("cam-lost");
    lost.line.confirmation_frames = 1;
    lost.line.lost_track_frames = 2;
    lost_config.cameras.push_back(lost);
    PeopleCountingProcessor lost_processor(lost_config);
    lost_processor.process("cam-lost", {detection(10, 10)}, 1000);
    lost_processor.process("cam-lost", {}, 2000);
    lost_processor.process("cam-lost", {}, 3000);
    check(lost_processor.process("cam-lost", {detection(10, 45)}, 4000).events.empty(),
          "expired track side is reset");

    PeopleCountingConfig reappearing_config;
    CameraCountingConfig reappearing = line_camera("cam-reappearing");
    reappearing.line.confirmation_frames = 1;
    reappearing_config.cameras.push_back(reappearing);
    PeopleCountingProcessor reappearing_processor(reappearing_config);
    reappearing_processor.process("cam-reappearing", {detection(11, 10)}, 1000);
    reappearing_processor.process("cam-reappearing", {}, 2000);
    check(reappearing_processor.process(
              "cam-reappearing", {detection(11, 45)}, 3000)
              .events.size() == 1,
          "temporary track loss preserves crossing state");

    PeopleCountingConfig reuse_config;
    CameraCountingConfig reuse = line_camera("cam-reuse");
    reuse.line.confirmation_frames = 1;
    reuse_config.cameras.push_back(reuse);
    PeopleCountingProcessor reuse_processor(reuse_config);
    reuse_processor.process("cam-reuse", {detection(13, 10)}, 1000);
    reuse_processor.process("cam-reuse", {detection(13, 45)}, 2000);
    reuse_processor.release_track("cam-reuse", 13);
    reuse_processor.process("cam-reuse", {detection(13, 10)}, 3000);
    check(reuse_processor.process(
              "cam-reuse", {detection(13, 45)}, 4000)
              .occupancy.total_entries == 2,
          "released track ID may start a new lifecycle");

    const auto scaled = LineCounter::scale_line_for_frame(
        {320.0, 360.0}, {320.0, 720.0}, 1038, 480, 640.0, 720.0);
    check(scaled.first.x >= 0.0 && scaled.first.x < 1038.0 &&
              scaled.second.y >= 0.0 && scaled.second.y < 480.0,
          "line scaling stays in frame");

    PeopleCountingConfig multi_line_config;
    CameraCountingConfig multi_line = line_camera("cam-multi-line");
    multi_line.line.enabled = false;
    LineConfig first = line_camera("unused").line;
    first.line_id = "line-a";
    first.point_a = {0.0, 50.0};
    first.point_b = {100.0, 50.0};
    first.confirmation_frames = 1;
    LineConfig second = first;
    second.line_id = "line-b";
    second.point_a = {0.0, 100.0};
    second.point_b = {100.0, 100.0};
    multi_line.lines = {first, second};
    multi_line_config.cameras.push_back(multi_line);
    PeopleCountingProcessor multi_line_processor(multi_line_config);
    multi_line_processor.process("cam-multi-line", {detection(12, 10)}, 1000);
    auto line_a = multi_line_processor.process(
        "cam-multi-line", {detection(12, 45)}, 2000);
    auto line_b = multi_line_processor.process(
        "cam-multi-line", {detection(12, 95)}, 3000);
    check(line_a.events.size() == 1 && line_a.events.front().line_id == "line-a",
          "first configured line emits entry");
    check(line_b.events.size() == 1 && line_b.events.front().line_id == "line-b",
          "second configured line emits entry");

    PeopleCountingConfig many_config;
    CameraCountingConfig many = line_camera("cam-many");
    many.line.confirmation_frames = 1;
    many_config.cameras.push_back(many);
    PeopleCountingProcessor many_processor(many_config);
    many_processor.process(
        "cam-many",
        {detection(21, 10), detection(22, 10)},
        1000);
    const auto many_events = many_processor.process(
        "cam-many",
        {detection(21, 45), detection(22, 45)},
        2000);
    check(many_events.events.size() == 2 &&
              many_events.occupancy.current_occupancy == 2,
          "multiple people cross and increment independently");
}

void test_shared_parity_fixture() {
    const std::string config_path =
        std::string(PEOPLE_COUNTING_TEST_SOURCE_DIR) + "/parity_config.json";
    const auto config = ConfigParser::load_from_json_file(config_path);
    PeopleCountingProcessor processor(config);

    const std::vector<std::pair<std::int64_t, double>> frames = {
        {1000, 10.0},
        {2000, 35.0},
        {3000, 45.0},
        {4000, 46.0},
        {5000, 10.0},
        {6000, 10.0},
        {7000, 45.0},
    };
    std::vector<std::string> observed;
    for (const auto& [timestamp_ms, y] : frames) {
        const auto result =
            processor.process("parity-line", {detection(7, y)}, timestamp_ms);
        for (const auto& event : result.events) {
            observed.push_back(to_string(event.event_type));
        }
    }
    check(observed == std::vector<std::string>{"ENTRY", "EXIT"},
          "shared parity fixture matches entry and exit sequence");
    const auto snapshot = processor.get_camera_snapshot("parity-line");
    check(snapshot.total_entries == 1 && snapshot.total_exits == 1 &&
              snapshot.current_occupancy == 0,
          "shared parity fixture occupancy");
}

void test_duplicate_prevention() {
    DuplicatePrevention prevention(3.0);
    check(prevention.allow_crossing(1, "entry", 10.0, "line-a"),
          "first scoped event allowed");
    check(!prevention.allow_crossing(1, "entry", 11.0, "line-a"),
          "scoped cooldown blocks repeat");
    check(prevention.allow_crossing(1, "entry", 11.0, "line-b"),
          "scope isolates events");
    check(prevention.allow_crossing(1, "entry", 14.0, "line-a"),
          "cooldown expires");
    prevention.release_track(1);
    check(prevention.allow_crossing(1, "entry", 14.0, "line-a"),
          "track release clears duplicate state");
}

void test_polygon_occupancy() {
    CameraCountingConfig camera;
    camera.camera_id = "cam-zone";
    camera.line.enabled = false;
    camera.workflow_mode = CountingWorkflowMode::PolygonOnly;
    PolygonRegionConfig zone;
    zone.region_id = "z1";
    zone.vertices = {{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}};
    zone.enter_confirmation_frames = 1;
    zone.exit_confirmation_frames = 1;
    zone.lost_grace_frames = 2;
    camera.polygons.push_back(zone);
    PeopleCountingConfig config;
    config.cameras.push_back(camera);
    PeopleCountingProcessor processor(config);

    auto entered = processor.process("cam-zone", {detection(3, 20)}, 1000);
    check(entered.events.size() == 1 &&
              entered.events.front().event_type == CountingEventType::RegionEnter,
          "polygon entry event");
    check(entered.occupancy.current_occupancy == 1 &&
              entered.occupancy.regions.size() == 1 &&
              entered.occupancy.regions.front().active_occupant_ids == std::vector<int>{3},
          "polygon active occupant state");

    auto missing = processor.process("cam-zone", {}, 2000);
    check(missing.occupancy.current_occupancy == 1 &&
              missing.occupancy.active_tracks == 0,
          "temporary polygon loss preserves occupancy");
    auto exited = processor.process("cam-zone", {}, 3000);
    check(exited.events.size() == 1 &&
              exited.events.front().event_type == CountingEventType::RegionExit,
          "polygon expiration emits exit");
    check(exited.occupancy.current_occupancy == 0 &&
              exited.occupancy.regions.front().active_occupant_ids.empty(),
          "polygon exit clears active occupant");

    check(ZoneEngine::point_in_polygon({0.0, 50.0}, zone.vertices),
          "polygon boundary is included");
    check(!ZoneEngine::point_in_polygon({101.0, 50.0}, zone.vertices),
          "point outside polygon is excluded");

    PolygonRegionConfig second = zone;
    second.region_id = "z2";
    second.vertices = {{60.0, 0.0}, {120.0, 0.0}, {120.0, 100.0}, {60.0, 100.0}};
    ZoneEngine multi_zone("multi-zone", {zone, second});
    const std::vector<TrackedPerson> people{
        {3, {70.0, 20.0, 90.0, 40.0}, 0.9, 1, 0.0, 0.0},
        {4, {10.0, 20.0, 30.0, 40.0}, 0.9, 1, 0.0, 0.0},
    };
    const auto transitions = multi_zone.process_tracks(people, 1000);
    check(transitions.size() == 3, "multiple people and regions emit independent entries");
    const auto states = multi_zone.get_region_states();
    check(states.size() == 2 &&
              states[0].current_occupancy == 2 &&
              states[1].current_occupancy == 1,
          "multiple region occupancy is independent");
}

void test_occupancy_manager() {
    OccupancyManager manager;
    manager.register_camera("initial", 5, false, false);
    manager.record_event("initial", 1, CountingEventType::Entry);
    manager.record_event("initial", 1, CountingEventType::Exit);
    const auto snapshot = manager.get_camera_snapshot("initial");
    check(snapshot.opening_occupancy == 5 &&
              snapshot.total_entries == 1 &&
              snapshot.total_exits == 1 &&
              snapshot.current_occupancy == 5,
          "initial occupancy and entry/exit balance");

    manager.register_camera("clamped", 0, false, false);
    manager.record_event("clamped", 2, CountingEventType::Exit);
    check(manager.get_camera_snapshot("clamped").current_occupancy == 0,
          "negative occupancy is clamped");

    manager.register_camera("negative", 0, true, false);
    manager.record_event("negative", 3, CountingEventType::Exit);
    check(manager.get_camera_snapshot("negative").current_occupancy == -1,
          "explicit negative occupancy is preserved");
}

void test_unique_counter_and_tracking_modes() {
    UniquePersonCounter counter(2);
    check(counter.update({1}) == 1, "unique counter initial track");
    check(counter.update({}) == 1, "unique counter preserves missing track");
    check(counter.update({}) == 1, "unique counter preserves track through buffer");
    check(counter.update({1}) == 2, "unique counter releases reused ID");

    TrackerConfig tracker;
    ByteTrackManager manager(tracker);
    auto external = manager.update({detection(7, 10)}, 100, 100);
    check(external.size() == 1 && external.front().track_id == 7,
          "host tracking IDs pass through");
    bool mixed_rejected = false;
    try {
        manager.update({detection(7, 10), Detection{{20, 20, 30, 40}, 0.9, 0, -1, 1}},
                       100, 100);
    } catch (const std::invalid_argument&) {
        mixed_rejected = true;
    }
    check(mixed_rejected, "mixed tracking ownership rejected");
}

void test_multi_camera_and_adapter() {
    SafeLensPeopleCountingPostProcessor adapter;
    CameraCountingConfig a = line_camera("a");
    CameraCountingConfig b = line_camera("b");
    PeopleCountingConfig config;
    config.cameras = {a, b};
    check(adapter.initialize(config), "adapter initialization");

    bool callback_seen = false;
    adapter.set_event_callback(
        [&](const SafeLensPeopleCountingPostProcessor::SafeLensEventPayload& event) {
            callback_seen = event.event_type == "PEOPLE_ENTRY";
        });
    adapter.process("a", {detection(1, 10)}, 100, 100, 1000);
    adapter.process("a", {detection(1, 45)}, 100, 100, 2000);
    adapter.process("a", {detection(1, 46)}, 100, 100, 3000);
    check(callback_seen, "adapter event callback");
    check(adapter.get_camera_occupancy("a").current_occupancy == 1,
          "camera A occupancy");
    check(adapter.get_camera_occupancy("b").current_occupancy == 0,
          "camera B isolated occupancy");

    adapter.process("b", {detection(1, 10)}, 100, 100, 1000);
    adapter.process("b", {detection(1, 45)}, 100, 100, 2000);
    check(adapter.get_camera_occupancy("b").current_occupancy == 1 &&
              adapter.get_camera_occupancy("a").current_occupancy == 1,
          "overlapping tracking IDs remain camera-scoped");
}

void test_concurrent_cameras() {
    PeopleCountingConfig config;
    CameraCountingConfig a = line_camera("parallel-a");
    CameraCountingConfig b = line_camera("parallel-b");
    a.line.confirmation_frames = 1;
    b.line.confirmation_frames = 1;
    config.cameras = {a, b};
    PeopleCountingProcessor processor(config);

    auto process_camera = [&processor](const std::string& camera_id) {
        processor.process(camera_id, {detection(1, 10)}, 1000);
        processor.process(camera_id, {detection(1, 45)}, 2000);
    };
    std::thread thread_a(process_camera, "parallel-a");
    std::thread thread_b(process_camera, "parallel-b");
    thread_a.join();
    thread_b.join();

    check(processor.get_camera_snapshot("parallel-a").current_occupancy == 1 &&
              processor.get_camera_snapshot("parallel-b").current_occupancy == 1 &&
              processor.get_aggregated_occupancy().total_current_occupancy == 2,
          "concurrent camera processing remains isolated");
}

void test_deterministic_processing_time() {
    PeopleCountingConfig config;
    CameraCountingConfig camera = line_camera("benchmark");
    camera.line.confirmation_frames = 1;
    config.cameras.push_back(camera);
    PeopleCountingProcessor processor(config);

    const auto start = std::chrono::steady_clock::now();
    constexpr int kFrames = 10000;
    for (int frame = 0; frame < kFrames; ++frame) {
        processor.process(
            "benchmark", {detection(1, 10.0)}, 1000 + frame, 100, 100,
            static_cast<std::uint64_t>(frame + 1));
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const double average_us =
        std::chrono::duration<double, std::micro>(elapsed).count() /
        static_cast<double>(kFrames);
    std::cout << "deterministic average frame processing: "
              << average_us << " us (" << kFrames << " frames)\n";
}

void test_configuration_validation() {
    const std::string valid = R"({
        "cameras": [{
            "camera_id": "cam",
            "line": {
                "point_a": [0, 50],
                "point_b": [100, 50]
            },
            "entry_direction": "a_to_b",
            "exit_direction": "b_to_a"
        }]
    })";
    bool parsed = false;
    try {
        const auto config = ConfigParser::parse_json_string(valid);
        parsed = config.cameras.size() == 1;
    } catch (...) {
        parsed = false;
    }
    check(parsed, "valid JSON configuration");

    bool invalid_type_rejected = false;
    try {
        ConfigParser::parse_json_string(R"({"cameras":[{"camera_id":"cam","opening_occupancy":"one"}]})");
    } catch (const std::runtime_error&) {
        invalid_type_rejected = true;
    }
    check(invalid_type_rejected, "incorrect JSON type rejected");

    bool invalid_direction_rejected = false;
    try {
        ConfigParser::parse_json_string(
            R"({"cameras":[{"camera_id":"cam","entry_direction":"sideways","exit_direction":"b_to_a"}]})");
    } catch (const std::runtime_error&) {
        invalid_direction_rejected = true;
    }
    check(invalid_direction_rejected, "unsupported direction rejected");

    bool duplicate_region_rejected = false;
    try {
        ConfigParser::parse_json_string(
            R"({"cameras":[{"camera_id":"cam","polygons":[
                {"region_id":"z","vertices":[[0,0],[1,0],[0,1]]},
                {"region_id":"z","vertices":[[0,0],[1,0],[0,1]]}
            ]}]})");
    } catch (const std::runtime_error&) {
        duplicate_region_rejected = true;
    }
    check(duplicate_region_rejected, "duplicate polygon ID rejected");

    bool duplicate_line_rejected = false;
    try {
        ConfigParser::parse_json_string(
            R"({"cameras":[{"camera_id":"cam","lines":[
                {"line_id":"l","point_a":[0,50],"point_b":[100,50]},
                {"line_id":"l","point_a":[0,100],"point_b":[100,100]}
            ]}]})");
    } catch (const std::runtime_error&) {
        duplicate_line_rejected = true;
    }
    check(duplicate_line_rejected, "duplicate line ID rejected");
}

#ifdef PEOPLE_COUNTING_WITH_SQLITE
void test_persistence_restart() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("people-counting-" +
                       std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".db");
    {
        PeopleCountingConfig config;
        config.persistence_path = path.string();
        CameraCountingConfig camera = line_camera("persistent");
        camera.opening_occupancy = 10;
        camera.line.confirmation_frames = 1;
        config.cameras.push_back(camera);
        PeopleCountingProcessor processor(config);
        processor.process("persistent", {detection(20, 10)}, 1000);
        processor.process("persistent", {detection(20, 45)}, 2000);
        processor.process("persistent", {detection(20, 10)}, 3000);
        processor.process("persistent", {detection(20, 10)}, 4000);
        processor.flush_persistence();
        check(processor.get_camera_snapshot("persistent").current_occupancy == 10,
              "persisted entry and exit state");
        const auto events = processor.get_events("persistent");
        check(events.size() == 2 && events.front().event_type == CountingEventType::Exit,
              "persisted event history is newest-first");
        check(processor.last_persistence_error().empty(), "persistence write succeeds");
    }
    {
        PeopleCountingConfig config;
        config.persistence_path = path.string();
        CameraCountingConfig camera = line_camera("persistent");
        camera.opening_occupancy = 0;
        config.cameras.push_back(camera);
        PeopleCountingProcessor restarted(config);
        restarted.flush_persistence();
        const auto snapshot = restarted.get_camera_snapshot("persistent");
        check(snapshot.opening_occupancy == 10 &&
                  snapshot.total_entries == 1 &&
                  snapshot.total_exits == 1 &&
                  snapshot.current_occupancy == 10,
              "occupancy restored after restart");
        check(restarted.last_persistence_error().empty(), "persistence restore succeeds");
    }
    std::filesystem::remove(path);
}

void test_persistence_migration() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("people-counting-migrate-" +
                       std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".db");
    sqlite3* database = nullptr;
    check(sqlite3_open(path.string().c_str(), &database) == SQLITE_OK,
          "legacy persistence database opens");
    if (database != nullptr) {
        const char* schema =
            "CREATE TABLE occupancy_state("
            "camera_id TEXT PRIMARY KEY, initial_occupancy INTEGER NOT NULL,"
            "total_entries INTEGER NOT NULL, total_exits INTEGER NOT NULL);"
            "CREATE TABLE occupancy_events("
            "event_id TEXT PRIMARY KEY, camera_id TEXT NOT NULL, track_id INTEGER NOT NULL,"
            "event_type TEXT NOT NULL, timestamp TEXT NOT NULL, occupancy INTEGER NOT NULL);"
            "INSERT INTO occupancy_state VALUES('legacy',10,1,0);"
            "INSERT INTO occupancy_events VALUES("
            "'legacy-entry','legacy',9,'ENTRY','2026-12-15T18:29:00Z',11);";
        check(sqlite3_exec(database, schema, nullptr, nullptr, nullptr) == SQLITE_OK,
              "legacy persistence schema created");
        sqlite3_close(database);
    }

    {
        PeopleCountingConfig config;
        config.persistence_path = path.string();
        CameraCountingConfig camera = line_camera("legacy");
        config.cameras.push_back(camera);
        PeopleCountingProcessor processor(config);
        const auto snapshot = processor.get_camera_snapshot("legacy");
        check(snapshot.opening_occupancy == 10 &&
                  snapshot.total_entries == 1 &&
                  snapshot.current_occupancy == 11 &&
                  processor.get_events("legacy").size() == 1,
              "legacy persistence database migrates and restores");
        check(processor.last_persistence_error().empty(), "legacy migration succeeds");
    }
    std::filesystem::remove(path);
}

void test_persistence_failure() {
    const auto directory_path = std::filesystem::temp_directory_path() /
                                ("people-counting-failure-" +
                                 std::to_string(
                                     std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory_path);
    bool failure_reported = false;
    try {
        OccupancyManager manager(directory_path.string());
    } catch (const std::runtime_error&) {
        failure_reported = true;
    }
    check(failure_reported, "database open failure is surfaced");
    std::filesystem::remove(directory_path);
}

void test_invalid_persisted_data() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("people-counting-invalid-" +
                       std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".db");
    sqlite3* database = nullptr;
    check(sqlite3_open(path.string().c_str(), &database) == SQLITE_OK,
          "invalid persistence database opens");
    if (database != nullptr) {
        const int schema_result = sqlite3_exec(
            database,
            "CREATE TABLE occupancy_state("
            "camera_id TEXT PRIMARY KEY, initial_occupancy INTEGER NOT NULL,"
            "total_entries INTEGER NOT NULL, total_exits INTEGER NOT NULL);"
            "CREATE TABLE occupancy_events("
            "event_id TEXT PRIMARY KEY, camera_id TEXT NOT NULL, track_id INTEGER NOT NULL,"
            "event_type TEXT NOT NULL, timestamp TEXT NOT NULL, occupancy INTEGER NOT NULL);"
            "INSERT INTO occupancy_state VALUES('invalid',0,0,0);"
            "INSERT INTO occupancy_events VALUES("
            "'bad-event','invalid',1,'UNKNOWN','2026-12-15T00:00:00Z',0);",
            nullptr, nullptr, nullptr);
        check(schema_result == SQLITE_OK, "invalid persistence fixture schema created");
        sqlite3_close(database);
    }

    bool invalid_data_reported = false;
    try {
        PeopleCountingConfig config;
        config.persistence_path = path.string();
        CameraCountingConfig camera = line_camera("invalid");
        config.cameras.push_back(camera);
        PeopleCountingProcessor processor(config);
    } catch (const std::runtime_error&) {
        invalid_data_reported = true;
    }
    check(invalid_data_reported, "invalid persisted event type is rejected");
    std::filesystem::remove(path);
}
#endif

} // namespace

int main() {
    test_direction_detector();
    test_line_counting();
    test_shared_parity_fixture();
    test_duplicate_prevention();
    test_polygon_occupancy();
    test_occupancy_manager();
    test_unique_counter_and_tracking_modes();
    test_multi_camera_and_adapter();
    test_concurrent_cameras();
    test_deterministic_processing_time();
    test_configuration_validation();
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    test_persistence_restart();
    test_persistence_migration();
    test_persistence_failure();
    test_invalid_persisted_data();
#endif

    if (failures != 0) {
        std::cerr << "people_counting_tests: FAIL (" << failures << " failures)\n";
        return 1;
    }
    std::cout << "people_counting_tests: PASS\n";
    return 0;
}
