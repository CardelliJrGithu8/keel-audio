cmake_minimum_required(VERSION 3.28)
project(keel_stream_sampler_example LANGUAGES C CXX)

# Standalone consumer. Copy this directory anywhere and provide the installed SDK prefix.
find_package(Keel CONFIG REQUIRED)
keel_configure_project()
add_executable(keel-stream-sampler main.cpp)
target_link_libraries(keel-stream-sampler PRIVATE keel::sampler keel::render)
keel_target_defaults(keel-stream-sampler)
