cmake_minimum_required(VERSION 3.16)
project(PlantHubSimulator LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "PlantHubSimulator requires Windows")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
file(GLOB_RECURSE business_sources CONFIGURE_DEPENDS
    "../src/core/*.cpp" "../src/application/*.cpp")
add_executable(PlantHubSimulator
    main.cpp Api.cpp HttpServer.cpp HostPlatform.cpp
    ${business_sources}
    ../src/web/JsonInput.cpp
    ../src/web/WebApi.cpp
    ../src/web/HttpInput.cpp
    ../src/platform/storage/SnapshotCodec.cpp
    ../src/platform/storage/HistoryFormat.cpp
    ../src/platform/storage/MonitoringHistory.cpp)
target_include_directories(PlantHubSimulator PRIVATE ../src)
target_compile_definitions(PlantHubSimulator PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(PlantHubSimulator PRIVATE ws2_32)
if(MINGW)
    target_compile_options(PlantHubSimulator PRIVATE -Wall -Wextra -Wpedantic)
    target_link_options(PlantHubSimulator PRIVATE -static -municode)
endif()
