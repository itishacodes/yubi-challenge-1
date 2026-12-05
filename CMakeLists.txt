cmake_minimum_required(VERSION 3.16)
project(yubi_bond_engine VERSION 1.0.0 LANGUAGES CXX)

# Hermetic, offline build: no FetchContent, no ExternalProject, no network.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O3")

add_compile_options(-Wall -Wextra -Werror)

find_package(Threads REQUIRED)

add_library(bondcore STATIC
  src/date.cpp
  src/day_count.cpp
  src/schedule.cpp
  src/pricer.cpp
  src/engine.cpp
)
target_include_directories(bondcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(bondcore PUBLIC Threads::Threads)

add_executable(bond_engine src/main.cpp)
target_link_libraries(bond_engine PRIVATE bondcore)

enable_testing()
foreach(suite fixed_point day_count pricer adversarial)
  add_executable(test_${suite} tests/test_${suite}.cpp)
  target_include_directories(test_${suite} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(test_${suite} PRIVATE bondcore)
  add_test(NAME ${suite} COMMAND test_${suite} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(${suite} PROPERTIES TIMEOUT 120)
endforeach()
