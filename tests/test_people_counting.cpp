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

void test_tracker_fallback_lifecycle() {
    TrackerConfig tracker_config;
    tracker_config.track_buffer = 3;
    tracker_config.min_track_hits = 1;
    tracker_config.track_high_thresh = 0.25;
    tracker_config.track_low_thresh = 0.10;
    tracker_config.new_track_thresh = 0.25;
    tracker_config.match_thresh = 0.8;
    tracker_config.iou_thresh = 0.45;
    ByteTrackManager tracker(tracker_config);

    const auto created = tracker.update(
        {detection(0, 10, 0.90)}, 100, 100);
    check(created.size() == 1,
          "internal fallback creates a confirmed track");

    const auto occluded = tracker.update({}, 100, 100);
    check(occluded.empty(),
          "internal fallback emits no lost track as a detection");

    const auto recovered = tracker.update(
        {detection(0, 11, 0.90)}, 100, 100);
    check(recovered.size() == 1 &&
              recovered.front().track_id == created.front().track_id,
          "internal fallback recovers a track within the buffer");

    const auto duplicate = tracker.update(
        {Detection{{40.0, 10.0, 60.0, 30.0}, 0.90, 0, -1, 1},
         Detection{{41.0, 11.0, 61.0, 31.0}, 0.89, 0, -1, 1}},
        100,
        100);
    check(duplicate.size() == 2,
          "internal fallback may create separate tracks for overlapping detections");

    for (int frame = 0; frame < 5; ++frame) {
        tracker.update({}, 100, 100);
    }
    check(tracker.active_track_ids().empty(),
          "internal fallback expires tracks beyond the configured buffer");
}

void test_external_tracking_id_contract() {
    TrackerConfig tracker_config;
    ByteTrackManager tracker(tracker_config);

    const auto external = tracker.update(
        {detection(7, 10), detection(9, 20)}, 100, 100);
    check(external.size() == 2 &&
              external[0].track_id == 7 &&
              external[1].track_id == 9,
          "multiple external IDs remain unchanged");

    Detection low_confidence = detection(11, 30, 0.01);
    const auto external_low_confidence = tracker.update(
        {low_confidence}, 100, 100);
    check(external_low_confidence.size() == 1 &&
              external_low_confidence.front().track_id == 11,
          "external tracking IDs are not confidence-filtered");

    const auto repeated = tracker.update(
        {detection(7, 11), detection(9, 21)}, 100, 100);
    check(repeated.size() == 2 &&
              repeated[0].track_id == 7 &&
              repeated[1].track_id == 9,
          "external IDs remain stable across frames");

    bool duplicate_rejected = false;
    try {
        tracker.update({detection(7, 10), detection(7, 20)}, 100, 100);
    } catch (const std::invalid_argument& exc) {
        duplicate_rejected =
            std::string(exc.what()).find("Duplicate external tracking ID 7") !=
            std::string::npos;
    }
    check(duplicate_rejected, "duplicate external IDs are rejected explicitly");

    bool missing_rejected = false;
    try {
        tracker.update(
            {detection(7, 10),
             Detection{{40, 20, 60, 40}, 0.9, 0, -1, 1}},
            100,
            100);
    } catch (const std::invalid_argument&) {
        missing_rejected = true;
    }
    check(missing_rejected, "mixed external and missing IDs are rejected");

    PeopleCountingConfig config;
    CameraCountingConfig camera = line_camera("external-line");
    camera.line.confirmation_frames = 1;
    camera.line.lost_track_frames = 2;
    camera.tracking.enabled = false;
    config.cameras.push_back(camera);
    PeopleCountingProcessor processor(config);

    auto entered = processor.process(
        "external-line", {detection(21, 10)}, 1000);
    check(entered.valid && entered.events.empty(), "tracker-disabled initial side");
    entered = processor.process(
        "external-line", {detection(21, 45)}, 2000);
    check(entered.valid &&
              entered.events.size() == 1 &&
              entered.events.front().track_id == 21 &&
              entered.events.front().event_type == CountingEventType::Entry &&
              entered.occupancy.current_occupancy == 1,
          "external ID enters through a virtual line");

    check(processor.process(
              "external-line", {detection(21, 46)}, 3000)
              .events.empty(),
          "same external ID does not repeat entry");

    processor.process("external-line", {}, 4000);
    const auto reappeared = processor.process(
        "external-line", {detection(21, 45)}, 5000);
    check(reappeared.events.empty() &&
              reappeared.occupancy.current_occupancy == 1,
          "temporary disappearance preserves the same external ID");

    const auto exited = processor.process(
        "external-line", {detection(21, 10)}, 6000);
    check(exited.events.size() == 1 &&
              exited.events.front().event_type == CountingEventType::Exit &&
              exited.occupancy.current_occupancy == 0,
          "external ID exits through a virtual line");
    check(processor.process(
              "external-line", {detection(21, 10)}, 7000)
              .events.empty(),
          "same external ID does not repeat exit");

    processor.release_track("external-line", 21);
    processor.process("external-line", {detection(22, 10)}, 8000);
    const auto reused_lifecycle = processor.process(
        "external-line", {detection(22, 45)}, 9000);
    check(reused_lifecycle.events.size() == 1 &&
              reused_lifecycle.events.front().track_id == 22 &&
              reused_lifecycle.occupancy.total_entries == 2,
          "new external ID starts a new lifecycle");

    const auto missing = processor.process(
        "external-line",
        {Detection{{40, 10, 60, 30}, 0.9, 0, -1, 1}},
        10000);
    check(!missing.valid &&
              missing.error_message.find("External tracking IDs are required") !=
                  std::string::npos,
          "tracker-disabled mode rejects missing external IDs");

    const auto invalid = processor.process(
        "external-line",
        {Detection{{40, 10, 60, 30}, 0.9, 0, -999, 1}},
        10500);
    check(!invalid.valid &&
              invalid.error_message.find("External tracking IDs are required") !=
                  std::string::npos,
          "tracker-disabled mode rejects invalid external IDs");

    const auto duplicate = processor.process(
        "external-line", {detection(23, 10), detection(23, 20)}, 11000);
    check(!duplicate.valid &&
              duplicate.error_message.find("Duplicate external tracking ID 23") !=
                  std::string::npos,
          "tracker-disabled mode rejects duplicate external IDs");

    PeopleCountingConfig polygon_config;
    CameraCountingConfig polygon_camera;
    polygon_camera.camera_id = "external-zone";
    polygon_camera.line.enabled = false;
    polygon_camera.workflow_mode = CountingWorkflowMode::PolygonOnly;
    polygon_camera.tracking.enabled = false;
    PolygonRegionConfig zone;
    zone.region_id = "external-zone-region";
    zone.vertices = {{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}};
    zone.enter_confirmation_frames = 1;
    zone.exit_confirmation_frames = 1;
    zone.lost_grace_frames = 2;
    polygon_camera.polygons.push_back(zone);
    polygon_config.cameras.push_back(polygon_camera);
    PeopleCountingProcessor polygon_processor(polygon_config);

    const auto zone_entered = polygon_processor.process(
        "external-zone", {detection(31, 20)}, 1000);
    check(zone_entered.events.size() == 1 &&
              zone_entered.events.front().event_type ==
                  CountingEventType::RegionEnter &&
              zone_entered.occupancy.current_occupancy == 1,
          "external ID enters a polygon");
    polygon_processor.process("external-zone", {}, 2000);
    check(polygon_processor.process(
              "external-zone", {detection(31, 21)}, 3000)
              .events.empty(),
          "same external ID does not repeat polygon entry");
    polygon_processor.process("external-zone", {}, 4000);
    const auto zone_exited = polygon_processor.process(
        "external-zone", {}, 5000);
    check(zone_exited.events.size() == 1 &&
              zone_exited.events.front().event_type ==
                  CountingEventType::RegionExit &&
              zone_exited.occupancy.current_occupancy == 0,
          "external ID leaves a polygon exactly once");

    PeopleCountingConfig isolated_config;
    CameraCountingConfig camera_a = line_camera("external-a");
    CameraCountingConfig camera_b = line_camera("external-b");
    camera_a.line.confirmation_frames = 1;
    camera_b.line.confirmation_frames = 1;
    camera_a.tracking.enabled = false;
    camera_b.tracking.enabled = false;
    isolated_config.cameras = {camera_a, camera_b};
    PeopleCountingProcessor isolated_processor(isolated_config);
    isolated_processor.process("external-a", {detection(41, 10)}, 1000);
    isolated_processor.process("external-b", {detection(41, 10)}, 1000);
    const auto isolated_a = isolated_processor.process(
        "external-a", {detection(41, 45)}, 2000);
    const auto isolated_b = isolated_processor.process(
        "external-b", {detection(41, 45)}, 2000);
    check(isolated_a.events.size() == 1 &&
              isolated_b.events.size() == 1 &&
              isolated_a.occupancy.current_occupancy == 1 &&
              isolated_b.occupancy.current_occupancy == 1,
          "same external ID remains isolated across cameras");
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
    adapter.process("b", {detection(1, 46)}, 100, 100, 3000);
    check(adapter.get_camera_occupancy("b").current_occupancy == 1 &&
              adapter.get_camera_occupancy("a").current_occupancy == 1,
          "overlapping tracking IDs remain camera-scoped");

    adapter.process("b", {}, 100, 100, 4000);
    check(adapter.get_camera_occupancy("b").current_occupancy == 1 &&
              adapter.get_camera_occupancy("a").current_occupancy == 1,
          "a disconnected camera frame does not corrupt another camera");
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
            "daily_reset": {
                "enabled": true,
                "timezone": "Asia/Kolkata",
                "reset_time": "00:00"
            },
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
        parsed = config.cameras.size() == 1 &&
                 config.cameras.front().daily_reporting.timezone == "Asia/Kolkata" &&
                 config.cameras.front().daily_reporting.reset_time == "00:00";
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

void test_daily_reporting() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("people-counting-daily-" +
                       std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".db");
    DailyReportingConfig kolkata;
    kolkata.timezone = "Asia/Kolkata";
    kolkata.reset_time = "00:00";

    {
        OccupancyManager manager(path.string());
        manager.register_camera("kolkata", 0, false, false, kolkata);
        manager.record_event(
            "kolkata", 1, CountingEventType::Entry, EventSource::Line,
            CrossingDirection::AtoB, "", 1797397200000);
        manager.record_event(
            "kolkata", 2, CountingEventType::Exit, EventSource::Line,
            CrossingDirection::BtoA, "", 1797400800000);
        manager.flush_persistence();

        const auto summary = manager.get_daily_summary("kolkata", "2026-12-16");
        check(summary.entries == 1 && summary.exits == 1 &&
                  summary.net_occupancy_change == 0 &&
                  summary.timezone == "Asia/Kolkata" &&
                  summary.reset_time == "00:00",
              "daily entries, exits, and net change");
        check(manager.get_daily_summary("kolkata", "2026-12-17").entries == 0 &&
                  manager.get_daily_summary("kolkata", "2026-12-17").exits == 0,
              "empty reporting date has zero totals");
        check(manager.get_reporting_date("kolkata", 1797359399000) == "2026-12-15" &&
                  manager.get_reporting_date("kolkata", 1797359400000) == "2026-12-16",
              "Kolkata midnight boundary is timezone-aware");

        DailyReportingConfig new_york;
        new_york.timezone = "America/New_York";
        manager.register_camera("new-york", 0, false, false, new_york);
        check(manager.get_reporting_date("new-york", 1797309000000) == "2026-12-14" &&
                  manager.get_reporting_date("new-york", 1797312600000) == "2026-12-15",
              "UTC timestamps convert to configured timezone");

        DailyReportingConfig spring;
        spring.timezone = "America/New_York";
        spring.reset_time = "03:00";
        manager.register_camera("spring", 0, false, false, spring);
        check(manager.get_reporting_date("spring", 1772953199000) == "2026-03-07" &&
                  manager.get_reporting_date("spring", 1772953200000) == "2026-03-08",
              "spring daylight-saving transition changes the reporting offset");

        DailyReportingConfig fall;
        fall.timezone = "America/New_York";
        fall.reset_time = "01:30";
        manager.register_camera("fall", 0, false, false, fall);
        check(manager.get_reporting_date("fall", 1793511000000) == "2026-11-01" &&
                  manager.get_reporting_date("fall", 1793514599000) == "2026-10-31",
              "fall daylight-saving transition changes the reporting offset");

        DailyReportingConfig utc;
        utc.timezone = "UTC";
        manager.register_camera("utc", 0, false, false, utc);
        manager.record_event(
            "utc", 3, CountingEventType::Exit, EventSource::Line,
            CrossingDirection::BtoA, "", 1797400800000);
        const auto aggregate =
            manager.get_aggregated_daily_summary("2026-12-16");
        const bool aggregate_matches =
            aggregate.camera_count == 5 &&
            aggregate.entries == 1 &&
            aggregate.exits == 2 &&
            aggregate.net_occupancy_change == -1;
        if (!aggregate_matches) {
            std::cerr << "aggregate: cameras=" << aggregate.camera_count
                      << " entries=" << aggregate.entries
                      << " exits=" << aggregate.exits
                      << " net=" << aggregate.net_occupancy_change << '\n';
        }
        check(aggregate_matches,
              "daily summaries aggregate cameras without duplicate counting");

        DailyReportingConfig disabled;
        disabled.enabled = false;
        manager.register_camera("disabled", 2, false, false, disabled);
        manager.record_event(
            "disabled", 4, CountingEventType::Entry, EventSource::Line,
            CrossingDirection::AtoB, "", 1797397200000);
        const auto disabled_summary = manager.get_daily_summary("disabled");
        check(disabled_summary.entries == 1 &&
                  disabled_summary.exits == 0 &&
                  disabled_summary.net_occupancy_change == 1,
              "disabled daily reset uses lifetime totals");
    }

    {
        OccupancyManager restarted(path.string());
        restarted.register_camera("kolkata", 0, false, false, kolkata);
        const auto summary = restarted.get_daily_summary("kolkata", "2026-12-16");
        check(summary.entries == 1 && summary.exits == 1 &&
                  summary.net_occupancy_change == 0,
              "daily history restores after restart");
    }

    bool invalid_timezone_rejected = false;
    try {
        OccupancyManager manager(path.string());
        DailyReportingConfig invalid;
        invalid.timezone = "Invalid/Timezone";
        manager.register_camera("invalid", 0, false, false, invalid);
    } catch (const std::runtime_error&) {
        invalid_timezone_rejected = true;
    }
    check(invalid_timezone_rejected, "unavailable reporting timezone is rejected");
    std::filesystem::remove(path);
}

void test_timestamp_precision_and_ordering() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("people-counting-timestamp-" +
                       std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".db");
    constexpr std::int64_t base_timestamp = 1700000000123;
    {
        OccupancyManager manager(path.string());
        manager.register_camera("precise", 0, false, false);
        manager.record_event(
            "precise", 1, CountingEventType::Entry, EventSource::Line,
            CrossingDirection::AtoB, "", base_timestamp);
        manager.record_event(
            "precise", 2, CountingEventType::Entry, EventSource::Line,
            CrossingDirection::AtoB, "", base_timestamp + 333);
        manager.record_event(
            "precise", 3, CountingEventType::Exit, EventSource::Line,
            CrossingDirection::BtoA, "", base_timestamp + 777);
        manager.flush_persistence();

        const auto events = manager.get_events("precise");
        check(events.size() == 3 &&
                  events[0].timestamp_ms == base_timestamp + 777 &&
                  events[1].timestamp_ms == base_timestamp + 333 &&
                  events[2].timestamp_ms == base_timestamp &&
                  events[2].timestamp_iso == "2023-11-14T22:13:20.123Z",
              "millisecond timestamps are preserved in event history");
    }
    {
        OccupancyManager restarted(path.string());
        restarted.register_camera("precise", 0, false, false);
        const auto events = restarted.get_events("precise");
        check(events.size() == 3 &&
                  events[0].timestamp_ms == base_timestamp + 777 &&
                  events[1].timestamp_ms == base_timestamp + 333 &&
                  events[2].timestamp_ms == base_timestamp &&
                  events[0].timestamp_iso == "2023-11-14T22:13:20.900Z" &&
                  events[1].timestamp_iso == "2023-11-14T22:13:20.456Z" &&
                  events[2].timestamp_iso == "2023-11-14T22:13:20.123Z",
              "restart restores millisecond chronology");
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
            "INSERT INTO occupancy_state VALUES('legacy',10,2,0);"
            "INSERT INTO occupancy_events VALUES("
            "'legacy-entry','legacy',9,'ENTRY','2026-12-15T18:29:00.123Z',11);"
            "INSERT INTO occupancy_events VALUES("
            "'legacy-entry-later','legacy',10,'ENTRY','2026-12-15T18:29:00.456Z',12);";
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
                  snapshot.total_entries == 2 &&
                  snapshot.current_occupancy == 12 &&
                  processor.get_events("legacy").size() == 2,
              "legacy persistence database migrates and restores");
        const auto events = processor.get_events("legacy");
        check(events.front().event_id == "legacy-entry-later" &&
                  events.front().timestamp_ms == 1797359340456 &&
                  events.back().timestamp_ms == 1797359340123,
              "legacy timestamp_ms values are backfilled in chronological order");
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
    test_tracker_fallback_lifecycle();
    test_external_tracking_id_contract();
    test_multi_camera_and_adapter();
    test_concurrent_cameras();
    test_deterministic_processing_time();
    test_configuration_validation();
#ifdef PEOPLE_COUNTING_WITH_SQLITE
    test_persistence_restart();
    test_daily_reporting();
    test_timestamp_precision_and_ordering();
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
