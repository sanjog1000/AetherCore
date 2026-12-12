
add_executable(aether-unit-tests unit.cpp)
target_link_libraries(aether-unit-tests PRIVATE aether_measurement)
add_test(NAME measurement-unit COMMAND aether-unit-tests)

add_test(NAME cli-smoke-and-csv COMMAND "${CMAKE_COMMAND}"
    "-DBENCH=$<TARGET_FILE:aether-bench>"
    "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
    "-DEXPECTED_BUILD_TYPE=$<CONFIG>"
    "-DEXPECTED_COMPILER=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cli_smoke.cmake")
set_tests_properties(measurement-unit cli-smoke-and-csv PROPERTIES TIMEOUT 30)

add_executable(aether-runtime-tests runtime_tests.cpp)
target_link_libraries(aether-runtime-tests PRIVATE aether_runtime)
target_compile_options(aether-runtime-tests PRIVATE -Wall -Wextra -Wpedantic)

foreach(case graph fifo parallel failure simultaneous)
    add_test(NAME runtime-${case} COMMAND aether-runtime-tests ${case})
    set_tests_properties(runtime-${case} PROPERTIES TIMEOUT 20)
endforeach()

add_test(NAME runtime-pipeline-example COMMAND aether-dependent-pipeline)
set_tests_properties(runtime-pipeline-example PROPERTIES TIMEOUT 20)

add_test(NAME runtime-bench-smoke COMMAND aether-executor-bench --tasks 64
    --workers 1,2 --samples 3 --iterations 32)
set_tests_properties(runtime-bench-smoke PROPERTIES TIMEOUT 20)

add_executable(aether-locality-tests locality_tests.cpp)
target_link_libraries(aether-locality-tests PRIVATE aether_runtime)
target_compile_options(aether-locality-tests PRIVATE -Wall -Wextra -Wpedantic)
foreach(case metadata execution choices failure restricted)
    add_test(NAME locality-${case} COMMAND aether-locality-tests ${case})
    set_tests_properties(locality-${case} PROPERTIES TIMEOUT 20)
endforeach()

add_test(NAME locality-bench-smoke COMMAND aether-locality-bench --workers 2 --placement none
    --regions 2 --steps 4 --bytes 4096 --loads 32 --compute 32 --pairs 2)
set_tests_properties(locality-bench-smoke PROPERTIES TIMEOUT 20)

add_executable(aether-contention-tests contention_tests.cpp)
target_link_libraries(aether-contention-tests PRIVATE aether_runtime)
target_compile_options(aether-contention-tests PRIVATE -Wall -Wextra -Wpedantic)
foreach(case metadata execution choices failure refinement)
    add_test(NAME contention-${case} COMMAND aether-contention-tests ${case})
    set_tests_properties(contention-${case} PROPERTIES TIMEOUT 20)
endforeach()

add_test(NAME contention-bench-smoke COMMAND aether-locality-bench --round3 --workers 2 --placement none
    --regions 2 --steps 4 --bytes 4096 --loads 32 --compute 32 --pairs 2)
set_tests_properties(contention-bench-smoke PROPERTIES TIMEOUT 20)

add_test(NAME image-pipeline-example COMMAND aether-locality-bench --round4 --shape image
    --workers 4 --placement none --image-side 67 --band-rows 8 --pairs 2)
set_tests_properties(image-pipeline-example PROPERTIES TIMEOUT 20)
