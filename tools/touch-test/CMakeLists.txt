cmake_minimum_required(VERSION 3.16)
project(beryl-touch-test LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(touch-test main.cpp)
target_link_libraries(touch-test PRIVATE Qt6::Widgets)
