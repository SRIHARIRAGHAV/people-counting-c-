cmake_minimum_required(VERSION 3.16)
project(people_counting_cpp LANGUAGES CXX)

option(PEOPLE_COUNTING_WITH_SQLITE "Enable SQLite occupancy persistence" ON)
option(PEOPLE_COUNTING_WITH_OPENCV "Build the optional cv::Mat adapter overload" OFF)
option(PEOPLE_COUNTING_BUILD_TESTS "Build C++ counting tests" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(people_counting STATIC
    src/bytetrack_manager.cpp
    src/config_parser.cpp
    src/direction_detector.cpp
    src/duplicate_prevention.cpp
    src/line_counter.cpp
    src/occupancy_manager.cpp
    src/people_counting_processor.cpp
    src/safelens_adapter.cpp
    src/zone_engine.cpp
)
target_include_directories(people_counting PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(people_counting PUBLIC Threads::Threads)
if(MSVC)
    target_compile_options(people_counting PRIVATE /W4 /permissive-)
else()
    target_compile_options(people_counting PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(PEOPLE_COUNTING_WITH_SQLITE)
    find_package(SQLite3 QUIET)
    if(SQLite3_FOUND)
        target_compile_definitions(people_counting PUBLIC PEOPLE_COUNTING_WITH_SQLITE)
        target_link_libraries(people_counting PUBLIC SQLite::SQLite3)
    else()
        message(WARNING "SQLite3 was not found; occupancy persistence is disabled")
    endif()
endif()

if(PEOPLE_COUNTING_WITH_OPENCV)
    find_package(OpenCV REQUIRED COMPONENTS core)
    target_compile_definitions(people_counting PUBLIC PEOPLE_COUNTING_WITH_OPENCV)
    target_link_libraries(people_counting PUBLIC OpenCV::opencv_core)
endif()

add_executable(people_counting_replay tools/people_counting_replay.cpp)
target_link_libraries(people_counting_replay PRIVATE people_counting)

if(PEOPLE_COUNTING_BUILD_TESTS)
    enable_testing()
    add_executable(people_counting_tests tests/test_people_counting.cpp)
    target_compile_definitions(
        people_counting_tests PRIVATE
        PEOPLE_COUNTING_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(people_counting_tests PRIVATE people_counting)
    add_test(NAME people_counting_tests COMMAND people_counting_tests)
endif()
