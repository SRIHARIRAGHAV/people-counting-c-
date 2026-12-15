#include "people_counting/zone_engine.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace safelens::people_counting {

namespace {

bool point_on_segment(Point2f p, Point2f a, Point2f b) noexcept {
    constexpr double kEps = 1e-6;
    const double cross = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    if (std::abs(cross) > kEps * std::max(1.0, std::hypot(b.x - a.x, b.y - a.y))) {
        return false;
    }
    return p.x >= std::min(a.x, b.x) - kEps && p.x <= std::max(a.x, b.x) + kEps &&
           p.y >= std::min(a.y, b.y) - kEps && p.y <= std::max(a.y, b.y) + kEps;
}

} // namespace

ZoneEngine::ZoneEngine(
    std::string camera_id,
    const std::vector<PolygonRegionConfig>& regions,
    const DuplicatePreventionConfig& dup_config)
    : camera_id_(std::move(camera_id)),
      dup_config_(dup_config),
      duplicate_prevention_(dup_config.cooldown_seconds) {
    if (camera_id_.empty()) {
        throw std::invalid_argument("Zone engine camera_id must not be empty.");
    }
    configure_regions(regions);
}

void ZoneEngine::configure_regions(const std::vector<PolygonRegionConfig>& regions) {
    std::vector<RegionState> configured;
    configured.reserve(regions.size());
    std::unordered_set<std::string> region_ids;
    for (const auto& cfg : regions) {
        if (!cfg.enabled) {
            continue;
        }
        if (cfg.region_id.empty()) {
            throw std::invalid_argument("Enabled polygon region_id must not be empty.");
        }
        if (!region_ids.insert(cfg.region_id).second) {
            throw std::invalid_argument("Duplicate polygon region_id: " + cfg.region_id);
        }
        if (cfg.vertices.size() < 3) {
            throw std::invalid_argument(
                "Polygon region '" + cfg.region_id + "' must contain at least 3 vertices.");
        }
        for (const auto& vertex : cfg.vertices) {
            if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y)) {
                throw std::invalid_argument(
                    "Polygon region '" + cfg.region_id + "' contains non-finite coordinates.");
            }
        }
        if (!std::isfinite(cfg.overlap_threshold) ||
            cfg.overlap_threshold < 0.0 ||
            cfg.overlap_threshold > 1.0) {
            throw std::invalid_argument(
                "Polygon region '" + cfg.region_id +
                "' overlap_threshold must be between 0 and 1.");
        }
        if (cfg.enter_confirmation_frames < 1 ||
            cfg.exit_confirmation_frames < 1 ||
            cfg.lost_grace_frames < 1) {
            throw std::invalid_argument(
                "Polygon region '" + cfg.region_id + "' frame counts must be positive.");
        }
        RegionState state;
        state.config = cfg;
        configured.push_back(std::move(state));
    }
    regions_ = std::move(configured);
}

bool ZoneEngine::point_in_polygon(
    Point2f point,
    const std::vector<Point2f>& polygon) noexcept {
    const std::size_t n = polygon.size();
    if (n < 3) {
        return false;
    }

    bool inside = false;
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const Point2f& pi = polygon[i];
        const Point2f& pj = polygon[j];
        if (point_on_segment(point, pj, pi)) {
            return true;
        }
        const bool intersects =
            ((pi.y > point.y) != (pj.y > point.y)) &&
            (point.x < (pj.x - pi.x) * (point.y - pi.y) / (pj.y - pi.y) + pi.x);
        if (intersects) {
            inside = !inside;
        }
    }
    return inside;
}

double ZoneEngine::box_polygon_overlap_ratio(
    const BoundingBox& box,
    const std::vector<Point2f>& polygon) noexcept {
    if (!box.is_valid() || polygon.size() < 3) {
        return 0.0;
    }

    double poly_min_x = polygon[0].x;
    double poly_max_x = polygon[0].x;
    double poly_min_y = polygon[0].y;
    double poly_max_y = polygon[0].y;
    for (const auto& v : polygon) {
        poly_min_x = std::min(poly_min_x, v.x);
        poly_max_x = std::max(poly_max_x, v.x);
        poly_min_y = std::min(poly_min_y, v.y);
        poly_max_y = std::max(poly_max_y, v.y);
    }

    const double ix1 = std::max(box.x1, poly_min_x);
    const double iy1 = std::max(box.y1, poly_min_y);
    const double ix2 = std::min(box.x2, poly_max_x);
    const double iy2 = std::min(box.y2, poly_max_y);
    if (ix2 <= ix1 || iy2 <= iy1) {
        return 0.0;
    }

    const double box_area = box.area();
    if (box_area <= 0.0) {
        return 0.0;
    }

    // Deterministic sub-cell sampling over the box/polygon bounding intersection
    // handles arbitrary convex or concave polygons without heap allocations.
    constexpr int kGrid = 16;
    const double inter_bbox_area = (ix2 - ix1) * (iy2 - iy1);
    const double step_x = (ix2 - ix1) / static_cast<double>(kGrid);
    const double step_y = (iy2 - iy1) / static_cast<double>(kGrid);
    int inside_samples = 0;
    for (int gy = 0; gy < kGrid; ++gy) {
        const double sy = iy1 + (static_cast<double>(gy) + 0.5) * step_y;
        for (int gx = 0; gx < kGrid; ++gx) {
            const double sx = ix1 + (static_cast<double>(gx) + 0.5) * step_x;
            if (point_in_polygon({sx, sy}, polygon)) {
                ++inside_samples;
            }
        }
    }
    const double overlap_area =
        inter_bbox_area * (static_cast<double>(inside_samples) / static_cast<double>(kGrid * kGrid));
    return overlap_area / box_area;
}

bool ZoneEngine::is_person_in_region(
    const BoundingBox& box,
    const PolygonRegionConfig& region) noexcept {
    if (!box.is_valid() || region.vertices.size() < 3) {
        return false;
    }
    switch (region.evaluation_mode) {
        case ZoneEvaluationMode::BottomCenter:
            return point_in_polygon(box.bottom_center(), region.vertices);
        case ZoneEvaluationMode::DualFoot:
            return point_in_polygon(box.left_foot(), region.vertices) &&
                   point_in_polygon(box.right_foot(), region.vertices);
        case ZoneEvaluationMode::BBoxOverlap:
            return box_polygon_overlap_ratio(box, region.vertices) >= region.overlap_threshold;
        case ZoneEvaluationMode::Hybrid:
        default:
            if (point_in_polygon(box.bottom_center(), region.vertices)) {
                return true;
            }
            return box_polygon_overlap_ratio(box, region.vertices) >= region.overlap_threshold;
    }
}

std::vector<ZoneEngine::RegionTransition> ZoneEngine::process_tracks(
    const std::vector<TrackedPerson>& tracks,
    std::int64_t timestamp_ms) {
    const double now_sec = timestamp_ms >= 0 ? (static_cast<double>(timestamp_ms) / 1000.0) : -1.0;

    std::unordered_map<int, const TrackedPerson*> seen_tracks;
    std::vector<int> active_ids;
    active_ids.reserve(tracks.size());
    for (const auto& t : tracks) {
        if (t.track_id >= 0 && t.box.is_valid()) {
            if (seen_tracks.emplace(t.track_id, &t).second) {
                active_ids.push_back(t.track_id);
            }
        }
    }

    std::vector<RegionTransition> transitions;

    for (auto& region : regions_) {
        const std::string scope = "region:" + region.config.region_id;

        // 1. Evaluate every currently visible track against this region
        for (const auto& [tid, person_ptr] : seen_tracks) {
            region.missing_frames.erase(tid);
            const bool inside = is_person_in_region(person_ptr->box, region.config);
            const bool is_occupant = region.active_occupants.find(tid) != region.active_occupants.end();

            if (inside) {
                region.exit_streaks.erase(tid);
                if (!is_occupant) {
                    const int streak = ++region.enter_streaks[tid];
                    if (streak >= region.config.enter_confirmation_frames) {
                        region.enter_streaks.erase(tid);
                        if (!dup_config_.enabled ||
                            duplicate_prevention_.allow_crossing(tid, "region_enter", now_sec, scope)) {
                            region.active_occupants.insert(tid);
                            region.total_entries += 1;
                            transitions.push_back(RegionTransition{
                                region.config.region_id,
                                region.config.name,
                                tid,
                                CountingEventType::RegionEnter,
                                region.config.contributes_to_camera_occupancy,
                            });
                        }
                    }
                }
            } else {
                region.enter_streaks.erase(tid);
                if (is_occupant) {
                    const int streak = ++region.exit_streaks[tid];
                    if (streak >= region.config.exit_confirmation_frames) {
                        region.exit_streaks.erase(tid);
                        if (!dup_config_.enabled ||
                            duplicate_prevention_.allow_crossing(tid, "region_exit", now_sec, scope)) {
                            region.active_occupants.erase(tid);
                            region.total_exits += 1;
                            transitions.push_back(RegionTransition{
                                region.config.region_id,
                                region.config.name,
                                tid,
                                CountingEventType::RegionExit,
                                region.config.contributes_to_camera_occupancy,
                            });
                        }
                    }
                }
            }
        }

        // 2. Clean up enter streaks for non-occupants that disappeared in this frame
        for (auto it = region.enter_streaks.begin(); it != region.enter_streaks.end();) {
            if (seen_tracks.find(it->first) == seen_tracks.end()) {
                it = region.enter_streaks.erase(it);
            } else {
                ++it;
            }
        }

        // 3. Handle temporary detection loss & track expiration for active occupants
        for (auto occ_it = region.active_occupants.begin(); occ_it != region.active_occupants.end();) {
            const int occ_id = *occ_it;
            if (seen_tracks.find(occ_id) != seen_tracks.end()) {
                ++occ_it;
                continue;
            }
            const int missing = ++region.missing_frames[occ_id];
            if (missing >= region.config.lost_grace_frames) {
                region.missing_frames.erase(occ_id);
                region.exit_streaks.erase(occ_id);
                if (!dup_config_.enabled ||
                    duplicate_prevention_.allow_crossing(occ_id, "region_exit", now_sec, scope)) {
                    occ_it = region.active_occupants.erase(occ_it);
                    region.total_exits += 1;
                    transitions.push_back(RegionTransition{
                        region.config.region_id,
                        region.config.name,
                        occ_id,
                        CountingEventType::RegionExit,
                        region.config.contributes_to_camera_occupancy,
                    });
                } else {
                    ++occ_it;
                }
                duplicate_prevention_.mark_missing(occ_id, now_sec);
                duplicate_prevention_.prune_missing(0.0, now_sec);
            } else {
                ++occ_it;
            }
        }
    }

    duplicate_prevention_.mark_seen(active_ids);
    return transitions;
}

std::vector<RegionOccupancyState> ZoneEngine::get_region_states() const {
    std::vector<RegionOccupancyState> out;
    out.reserve(regions_.size());
    for (const auto& r : regions_) {
        RegionOccupancyState s;
        s.region_id = r.config.region_id;
        s.name = r.config.name;
        s.total_entries = r.total_entries;
        s.total_exits = r.total_exits;
        s.current_occupancy = static_cast<int>(r.active_occupants.size());
        s.active_occupant_ids.assign(r.active_occupants.begin(), r.active_occupants.end());
        std::sort(s.active_occupant_ids.begin(), s.active_occupant_ids.end());
        out.push_back(std::move(s));
    }
    return out;
}

void ZoneEngine::release_track(int track_id) {
    for (auto& r : regions_) {
        r.active_occupants.erase(track_id);
        r.enter_streaks.erase(track_id);
        r.exit_streaks.erase(track_id);
        r.missing_frames.erase(track_id);
    }
    duplicate_prevention_.release_track(track_id);
}

void ZoneEngine::reset() {
    for (auto& r : regions_) {
        r.active_occupants.clear();
        r.enter_streaks.clear();
        r.exit_streaks.clear();
        r.missing_frames.clear();
        r.total_entries = 0;
        r.total_exits = 0;
    }
    duplicate_prevention_.reset();
}

} // namespace safelens::people_counting
