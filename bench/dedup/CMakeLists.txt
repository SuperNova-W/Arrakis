add_executable(arrakis-dedup-benchmark dedup_benchmark.cpp ../../backend/services/bar_aggregator/src/aggregation.cpp ../../backend/libs/market/src/normalization.cpp ../../backend/libs/market/src/finnhub_message.cpp)
target_compile_features(arrakis-dedup-benchmark PRIVATE cxx_std_20)
target_include_directories(arrakis-dedup-benchmark PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/services/bar_aggregator/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/libs/market/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/include)
target_link_libraries(arrakis-dedup-benchmark PRIVATE arrakis_bench_core OpenSSL::Crypto)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(arrakis-dedup-benchmark PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
if(BUILD_TESTING)
    add_executable(arrakis_dedup_tests dedup_test.cpp ../../backend/services/bar_aggregator/src/aggregation.cpp ../../backend/libs/market/src/normalization.cpp ../../backend/libs/market/src/finnhub_message.cpp)
    target_compile_features(arrakis_dedup_tests PRIVATE cxx_std_20)
    target_include_directories(arrakis_dedup_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/services/bar_aggregator/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/libs/market/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../../backend/include)
    target_link_libraries(arrakis_dedup_tests PRIVATE arrakis_bench_core OpenSSL::Crypto GTest::gtest_main)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(arrakis_dedup_tests PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    endif()
    add_test(NAME arrakis_dedup_tests COMMAND arrakis_dedup_tests)
endif()
