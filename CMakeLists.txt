cmake_minimum_required(VERSION 3.20)
project(orderbook_engine CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_FLAGS_RELEASE "-O2")
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0")
# Keep sanitizer configurations separate from release measurements.
set(SANITIZER_FLAGS "-g -O1 -fno-omit-frame-pointer")
set(CMAKE_CXX_FLAGS_ASAN "${SANITIZER_FLAGS} -fsanitize=address")
set(CMAKE_CXX_FLAGS_UBSAN "${SANITIZER_FLAGS} -fsanitize=undefined -fno-sanitize-recover=undefined")
set(CMAKE_CXX_FLAGS_TSAN "${SANITIZER_FLAGS} -fsanitize=thread")

include_directories(include)

find_package(Threads REQUIRED)

# ---- gRPC + Protobuf ----
find_package(PkgConfig REQUIRED)
pkg_check_modules(GRPC REQUIRED grpc++)
pkg_check_modules(PROTOBUF REQUIRED protobuf)

include_directories(
    ${GRPC_INCLUDE_DIRS}
    ${PROTOBUF_INCLUDE_DIRS}
)

find_program(PROTOC protoc REQUIRED)
find_program(GRPC_CPP_PLUGIN grpc_cpp_plugin REQUIRED)
set(PROTO_SRCS order.pb.cc order.grpc.pb.cc)
add_custom_command(
    OUTPUT ${PROTO_SRCS} order.pb.h order.grpc.pb.h
    COMMAND ${PROTOC} --cpp_out=. --grpc_out=. --plugin=protoc-gen-grpc=${GRPC_CPP_PLUGIN}
            -I ${CMAKE_CURRENT_SOURCE_DIR}/proto ${CMAKE_CURRENT_SOURCE_DIR}/proto/order.proto
    DEPENDS proto/order.proto
    VERBATIM
)

add_library(grpc_gateway STATIC src/grpc_gateway.cpp ${PROTO_SRCS})
target_include_directories(grpc_gateway PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(grpc_gateway PUBLIC
    Threads::Threads
    ${GRPC_LIBRARIES}
    ${PROTOBUF_LIBRARIES}
    grpc++_reflection
)

add_executable(engine src/main.cpp)
target_link_libraries(engine grpc_gateway)

# ---- benchmark binary ----
add_executable(measure_allocations bench/measure_allocations.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(bench_spsc bench/bench_spsc.cpp)
    target_link_libraries(bench_spsc PRIVATE Threads::Threads)
endif()

find_package(benchmark QUIET)
if(benchmark_FOUND)
    add_executable(bench_cancel bench/bench_cancel.cpp)
    target_link_libraries(bench_cancel PRIVATE benchmark::benchmark Threads::Threads)
    add_executable(bench_allocator bench/bench_allocator.cpp)
    target_link_libraries(bench_allocator PRIVATE benchmark::benchmark Threads::Threads)
    add_executable(bench_engine bench/bench_engine.cpp)
    target_link_libraries(bench_engine
        benchmark::benchmark
        Threads::Threads
    )
else()
    message(STATUS "Google Benchmark not found — skipping bench_engine")
endif()

# ---- test binaries ----
find_package(GTest REQUIRED)
include_directories(${GTEST_INCLUDE_DIRS})

add_executable(test_order_book tests/test_order_book.cpp)
target_link_libraries(test_order_book
    GTest::GTest GTest::Main Threads::Threads)

add_executable(test_spsc tests/test_spsc.cpp)
target_link_libraries(test_spsc
    GTest::GTest GTest::Main Threads::Threads)

add_executable(test_allocator tests/test_allocator.cpp)
target_link_libraries(test_allocator
    GTest::GTest GTest::Main Threads::Threads)

add_executable(test_grpc_gateway tests/test_grpc_gateway.cpp)
target_link_libraries(test_grpc_gateway grpc_gateway GTest::GTest GTest::Main)

add_executable(test_lobster_parser tests/test_lobster_parser.cpp)
target_link_libraries(test_lobster_parser GTest::GTest GTest::Main Threads::Threads)

add_executable(test_historical_book tests/test_historical_book.cpp)
target_link_libraries(test_historical_book GTest::GTest GTest::Main Threads::Threads)

add_executable(test_reference_matcher tests/test_reference_matcher.cpp)
target_link_libraries(test_reference_matcher GTest::GTest GTest::Main Threads::Threads)

add_executable(test_differential tests/test_differential.cpp)
target_link_libraries(test_differential GTest::GTest GTest::Main Threads::Threads)

add_executable(test_order_book_stress tests/test_order_book_stress.cpp)
target_link_libraries(test_order_book_stress GTest::GTest GTest::Main Threads::Threads)

enable_testing()
add_test(NAME OrderBookStressTests COMMAND test_order_book_stress)
add_test(NAME DifferentialTests COMMAND test_differential)
add_test(NAME ReferenceMatcherTests COMMAND test_reference_matcher)
add_test(NAME HistoricalBookTests COMMAND test_historical_book)
add_test(NAME LobsterParserTests COMMAND test_lobster_parser)
add_test(NAME GrpcGatewayTests COMMAND test_grpc_gateway)
set_tests_properties(GrpcGatewayTests PROPERTIES TIMEOUT 30)
add_test(NAME OrderBookTests  COMMAND test_order_book)
add_test(NAME SPSCTests       COMMAND test_spsc)
add_test(NAME AllocatorTests  COMMAND test_allocator)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        execute_process(COMMAND ${Python3_EXECUTABLE} -c "import numpy"
                        RESULT_VARIABLE numpy_status ERROR_QUIET)
        if(numpy_status EQUAL 0)
            add_test(NAME MarketSimulationTests
                COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_market_sim.py $<TARGET_FILE:engine>)
        else()
            message(STATUS "Skipping simulator tests because NumPy is unavailable")
        endif()
        add_test(NAME HistoricalReplayTests
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_historical_replay.py $<TARGET_FILE:engine>)
        add_test(NAME WorkerAffinityTests
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_affinity.py $<TARGET_FILE:engine>)
    endif()
endif()
