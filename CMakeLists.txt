cmake_minimum_required(VERSION 3.16)
project(shopbot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(dpp REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)
add_executable(shopbot main.cpp)
target_include_directories(shopbot PRIVATE ${SQLITE3_INCLUDE_DIRS})
target_link_libraries(shopbot dpp::dpp ${SQLITE3_LIBRARIES})
target_compile_options(shopbot PRIVATE -O3 -march=native)
configure_file(${CMAKE_SOURCE_DIR}/.env ${CMAKE_BINARY_DIR}/.env COPYONLY)
