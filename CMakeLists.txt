cmake_minimum_required(VERSION 3.20)
project(AetherCore VERSION 0.1.0 LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR "aether-bench requires GCC or Clang with GNU-style compiler barriers")
endif()

set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)

add_library(aether_measurement STATIC
    src/environment.cpp
    src/measurement.cpp
    src/results.cpp
    src/cli.cpp
    src/benchmarks/pointer_chase.cpp
    src/benchmarks/bandwidth.cpp
    src/benchmarks/contention.cpp
)
target_include_directories(aether_measurement PUBLIC include)
target_compile_features(aether_measurement PUBLIC cxx_std_20)
target_link_libraries(aether_measurement PUBLIC Threads::Threads)
add_executable(aether-bench src/main.cpp)
target_link_libraries(aether-bench PRIVATE aether_measurement)
target_compile_definitions(aether-bench PRIVATE
    AETHER_SUITE_VERSION="${PROJECT_VERSION}"
    AETHER_BUILD_TYPE="$<CONFIG>"
    AETHER_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
)

foreach(target aether_measurement aether-bench)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

add_library(aether_runtime STATIC
    src/runtime/task_graph.cpp
    src/runtime/executor.cpp
    src/runtime/scheduling.cpp
)
target_include_directories(aether_runtime PUBLIC include)
target_compile_features(aether_runtime PUBLIC cxx_std_20)
target_link_libraries(aether_runtime PUBLIC Threads::Threads PRIVATE aether_measurement)

add_executable(aether-dependent-pipeline examples/dependent_pipeline.cpp)
target_link_libraries(aether-dependent-pipeline PRIVATE aether_runtime)

add_executable(aether-executor-bench tools/executor_bench.cpp)
target_link_libraries(aether-executor-bench PRIVATE aether_runtime aether_measurement)
target_compile_definitions(aether-executor-bench PRIVATE
    AETHER_SUITE_VERSION="${PROJECT_VERSION}"
    AETHER_BUILD_TYPE="$<CONFIG>"
    AETHER_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
)

foreach(target aether_runtime aether-dependent-pipeline aether-executor-bench)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

add_executable(aether-locality-bench tools/locality_bench.cpp examples/image_pipeline.cpp)
target_include_directories(aether-locality-bench PRIVATE examples)
target_link_libraries(aether-locality-bench PRIVATE aether_runtime aether_measurement)
target_compile_options(aether-locality-bench PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(aether-locality-bench PRIVATE
    AETHER_SUITE_VERSION="${PROJECT_VERSION}"
    AETHER_BUILD_TYPE="$<CONFIG>"
    AETHER_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
