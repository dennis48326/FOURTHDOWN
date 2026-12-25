# The server alone, on Windows or Linux:  cmake -S server -B server/build && cmake --build server/build --config Release
# (The game's own CMakeLists.txt builds it too, next to nfl2k5.exe.) Needs nothing but a compiler.
cmake_minimum_required(VERSION 3.16)
project(fourthdown_server C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/server.cmake)
