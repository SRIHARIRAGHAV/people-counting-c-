#pragma once

#include "people_counting/counting_types.hpp"

#include <string>

namespace safelens::people_counting {

/**
 * Zero-dependency configuration parser supporting SafeLensAI JSON files
 * (and flat/nested JSON camera counting configurations).
 */
class ConfigParser {
public:
    static PeopleCountingConfig load_from_json_file(const std::string& file_path);
    static PeopleCountingConfig parse_json_string(const std::string& json_text);

    static std::string to_json(const CountingEvent& event);
    static std::string to_json(const OccupancySnapshot& snapshot);
    static std::string to_json(const AggregatedOccupancy& aggregated);
};

} // namespace safelens::people_counting
