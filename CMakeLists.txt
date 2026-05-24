cmake_minimum_required(VERSION 3.16)
project(short_cycles_sat_repro LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(short_cycles_sat
  src/main.cpp
  src/app.cpp
  src/cnf.cpp
  src/solver.cpp
  src/trivium.cpp
  src/runner.cpp
)

