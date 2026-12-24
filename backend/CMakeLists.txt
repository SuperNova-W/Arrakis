cmake_minimum_required(VERSION 3.18)

if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()

project(
    ArrakisBackend
    VERSION 0.1.0
    DESCRIPTION "C++ model training and market-signal backend for Arrakis"
    LANGUAGES CXX
)

include(CTest)

option(ARRAKIS_BUILD_XGBOOST_TRAINER "Build the XGBoost baseline trainer" ON)
option(ARRAKIS_BUILD_TCN_TRAINER "Build the Apple MLX C++ TCN trainer" OFF)
option(ARRAKIS_BUILD_MARKET_STREAM "Build the Finnhub market-data WebSocket client" ON)
option(ARRAKIS_BUILD_STREAM_BENCHMARKS "Build opt-in Arrakis v2 benchmarks from ../bench" OFF)
option(ARRAKIS_BUILD_MARKET_API "Build the market REST/WebSocket API and XGBoost inference runtime" ON)
option(ARRAKIS_BUILD_ML_RUNTIME "Build deferred feature and prediction services" ON)
option(ARRAKIS_BUILD_PREDICTION_SERVICE "Build the legacy single-symbol prediction service" ON)
option(ARRAKIS_BUILD_NEWS_PREDICTION_SERVICE "Build the FinBERT plus XGBoost Kafka signal service" ON)
set(ARRAKIS_SANITIZER "none" CACHE STRING "C++ sanitizer: none, address-undefined, or thread")
set_property(CACHE ARRAKIS_SANITIZER PROPERTY STRINGS none address-undefined thread)

if(NOT ARRAKIS_SANITIZER MATCHES "^(none|address-undefined|thread)$")
    message(FATAL_ERROR "ARRAKIS_SANITIZER must be none, address-undefined, or thread")
endif()
if(NOT ARRAKIS_SANITIZER STREQUAL "none")
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        message(FATAL_ERROR "ARRAKIS_SANITIZER requires Clang or GCC")
    endif()
    if(ARRAKIS_SANITIZER STREQUAL "address-undefined")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
        # Protobuf enables MESSAGE_GLOBALS whenever ASan is detected at compile
        # time. Packaged, uninstrumented protobuf libraries may use the legacy
        # class-data layout, so opt out of that temporary ABI until the linked
        # runtime is built with the same sanitizer configuration. ASan/UBSan
        # instrumentation and protobuf's other debug checks remain enabled.
        add_compile_definitions(PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1)
    elseif(ARRAKIS_SANITIZER STREQUAL "thread")
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
        add_link_options(-fsanitize=thread)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # Boost.Asio's acquire/release fences trigger GCC's informational -Wtsan warning.
            # Keep the warning visible while allowing -Werror to catch other diagnostics.
            add_compile_options(-Wno-error=tsan)
        endif()
    endif()
endif()

if(ARRAKIS_BUILD_XGBOOST_TRAINER OR
   (ARRAKIS_BUILD_MARKET_STREAM AND (ARRAKIS_BUILD_MARKET_API OR ARRAKIS_BUILD_NEWS_PREDICTION_SERVICE)))
    find_package(xgboost CONFIG REQUIRED)
endif()

find_package(Boost REQUIRED COMPONENTS json)
find_package(OpenSSL REQUIRED)
set(protobuf_MODULE_COMPATIBLE TRUE)
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
endif()
if(BUILD_TESTING)
    find_package(GTest REQUIRED)
endif()

# news_nlp is added first because it defines arrakis_xlk_membership, the shared
# point-in-time XLK constituent resolver that the ml_model FNSPID importer links.
add_subdirectory(services/news_nlp)
add_subdirectory(services/ml_model)

if(ARRAKIS_BUILD_MARKET_STREAM)
    add_library(arrakis_capture_core
        libs/capture/src/capture_replay.cpp
        libs/capture/src/capture_recorder.cpp
    )
    target_compile_features(arrakis_capture_core PUBLIC cxx_std_20)
    target_include_directories(arrakis_capture_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(arrakis_capture_core PUBLIC Boost::json OpenSSL::Crypto)
    target_compile_definitions(arrakis_capture_core PRIVATE ARRAKIS_CAPTURE_NO_MAIN=1)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(arrakis_capture_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    endif()

    set(PROTO_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/event_metadata.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/trade_event.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/market_bar.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/late_trade_event.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/dead_letter_event.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/feature_event.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/feature_error_event.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/model_prediction.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/news_article.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/news_daily_features.proto
        ${CMAKE_CURRENT_SOURCE_DIR}/proto/research_signal.proto
    )
    if(BUILD_TESTING)
        # These frozen readers intentionally omit additive fields. Keep them in
        # the test build to verify wire compatibility in both directions.
        list(APPEND PROTO_FILES
            ${CMAKE_CURRENT_SOURCE_DIR}/proto/trade_event_compat.proto
            ${CMAKE_CURRENT_SOURCE_DIR}/proto/late_trade_event_compat.proto
            ${CMAKE_CURRENT_SOURCE_DIR}/proto/research_events_compat.proto)
    endif()

    protobuf_generate_cpp(PROTO_SRCS PROTO_HDRS ${PROTO_FILES})
    set_source_files_properties(${PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-nullability-extension")

    add_library(arrakis_market_core
        libs/market/src/finnhub_message.cpp
        src/historical_data.cpp
        libs/market/src/normalization.cpp
        libs/serialization/src/serialization.cpp
        libs/serialization/src/news_serialization.cpp
        src/kafka.cpp
        src/config.cpp
        src/metrics_runtime.cpp
        ${PROTO_SRCS}
    )
    target_compile_features(arrakis_market_core PUBLIC cxx_std_20)
    target_include_directories(
        arrakis_market_core
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/market/include
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/serialization/include
            ${CMAKE_CURRENT_SOURCE_DIR}/services/bar_aggregator/include
            ${CMAKE_CURRENT_BINARY_DIR}
    )
    find_path(RDKAFKA_INCLUDE_DIR librdkafka/rdkafka.h REQUIRED)
    find_library(RDKAFKA_LIBRARY rdkafka REQUIRED)
    target_include_directories(arrakis_market_core PUBLIC ${RDKAFKA_INCLUDE_DIR})
    target_link_libraries(arrakis_market_core PUBLIC Boost::json protobuf::libprotobuf OpenSSL::SSL OpenSSL::Crypto ${RDKAFKA_LIBRARY})

    add_library(arrakis_trade_spool_core src/market_trade_spool.cpp)
    target_compile_features(arrakis_trade_spool_core PUBLIC cxx_std_20)
    target_include_directories(arrakis_trade_spool_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

    add_library(arrakis_streaming_core
        libs/market/src/finnhub_message.cpp
        libs/market/src/normalization.cpp
        libs/serialization/src/serialization.cpp
        src/config.cpp
        src/metrics_runtime.cpp
        ${PROTO_SRCS}
    )
    target_compile_features(arrakis_streaming_core PUBLIC cxx_std_20)
    target_include_directories(
        arrakis_streaming_core
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/market/include
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/serialization/include
            ${CMAKE_CURRENT_SOURCE_DIR}/services/bar_aggregator/include
            ${CMAKE_CURRENT_BINARY_DIR}
    )
    target_link_libraries(arrakis_streaming_core PUBLIC Boost::json protobuf::libprotobuf OpenSSL::Crypto)

    add_subdirectory(services/bar_aggregator)
    if(APPLE AND NOT PostgreSQL_ROOT AND EXISTS "/opt/homebrew/opt/libpq")
        set(PostgreSQL_ROOT "/opt/homebrew/opt/libpq")
    endif()
    find_package(PostgreSQL REQUIRED)
    add_library(arrakis_database_core
        libs/database/src/postgres.cpp
    )
    target_compile_features(arrakis_database_core PUBLIC cxx_std_20)
    target_include_directories(arrakis_database_core
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/services/bar_aggregator/include
    )
    target_link_libraries(arrakis_database_core PUBLIC arrakis_bar_aggregator_core arrakis_market_core PostgreSQL::PostgreSQL)
    target_compile_options(arrakis_database_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    if(BUILD_TESTING)
        target_compile_definitions(arrakis_database_core PRIVATE ARRAKIS_ENABLE_TEST_FAILPOINTS=1)
    endif()
    target_link_libraries(bar-aggregator PRIVATE arrakis_database_core)
    if(ARRAKIS_BUILD_MARKET_API)
        add_subdirectory(services/market_api)
    endif()
    if(ARRAKIS_BUILD_ML_RUNTIME)
        add_subdirectory(services/feature_engine)
        if(ARRAKIS_BUILD_PREDICTION_SERVICE)
            add_subdirectory(services/prediction_service)
        endif()
    endif()

    add_executable(market-ingestion src/market_stream.cpp)
    target_compile_features(market-ingestion PRIVATE cxx_std_20)
    if(BUILD_TESTING)
        target_compile_definitions(market-ingestion PRIVATE ARRAKIS_TEST_FAILPOINTS=1)
    endif()
    target_link_libraries(
        market-ingestion
        PRIVATE
            arrakis_market_core
            arrakis_trade_spool_core
            arrakis_capture_core
            OpenSSL::SSL
            OpenSSL::Crypto
    )

    add_executable(fetch-historical-data src/fetch_historical_data.cpp)
    target_compile_features(fetch-historical-data PRIVATE cxx_std_20)
    target_link_libraries(
        fetch-historical-data
        PRIVATE
            arrakis_market_core
            OpenSSL::SSL
            OpenSSL::Crypto
    )

    add_executable(daily-bar-loader src/daily_bar_loader.cpp)
    target_compile_features(daily-bar-loader PRIVATE cxx_std_20)
    target_link_libraries(daily-bar-loader PRIVATE arrakis_database_core)

    add_executable(aggregation-completeness-auditor src/aggregation_completeness_auditor.cpp)
    target_compile_features(aggregation-completeness-auditor PRIVATE cxx_std_20)
    target_link_libraries(aggregation-completeness-auditor PRIVATE arrakis_database_core Boost::json)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(aggregation-completeness-auditor PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    endif()

    add_executable(news-ingestion src/news_stream.cpp)
    target_compile_features(news-ingestion PRIVATE cxx_std_20)
    target_link_libraries(news-ingestion PRIVATE arrakis_market_core arrakis_news_nlp_core OpenSSL::Crypto)

    add_executable(news-enricher src/news_enricher.cpp)
    target_compile_features(news-enricher PRIVATE cxx_std_20)
    target_link_libraries(news-enricher PRIVATE arrakis_database_core arrakis_news_nlp_core arrakis_market_core)

    if(ARRAKIS_BUILD_NEWS_PREDICTION_SERVICE)
        add_executable(news-prediction-service src/news_prediction_service.cpp)
        target_compile_features(news-prediction-service PRIVATE cxx_std_20)
        target_link_libraries(news-prediction-service PRIVATE
            arrakis_database_core arrakis_market_core arrakis_news_nlp_core arrakis_news_model_runtime)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(news-prediction-service PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
        endif()
    endif()

    add_executable(arrakis-kafka-benchmark benchmarks/kafka_pipeline_benchmark.cpp)
    target_compile_features(arrakis-kafka-benchmark PRIVATE cxx_std_20)
    target_link_libraries(arrakis-kafka-benchmark PRIVATE arrakis_market_core)
    if(ARRAKIS_BUILD_STREAM_BENCHMARKS)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../bench ${CMAKE_CURRENT_BINARY_DIR}/v2-bench)
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(
            arrakis_market_core
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wshadow
                -Werror
        )
        target_compile_options(
            arrakis_streaming_core
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wshadow
                -Werror
        )
        target_compile_options(
            arrakis_trade_spool_core
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wshadow
                -Werror
        )
        target_compile_options(
            market-ingestion
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wshadow
                -Werror
        )
        target_compile_options(
            fetch-historical-data
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wshadow
                -Werror
        )
    endif()
endif()

if(BUILD_TESTING)
    add_executable(arrakis_model_core_tests tests/model_core_test.cpp)
    target_compile_features(arrakis_model_core_tests PRIVATE cxx_std_20)
    target_link_libraries(arrakis_model_core_tests PRIVATE arrakis_model_core arrakis_xlk_membership)
    target_compile_definitions(
        arrakis_model_core_tests
        PRIVATE
            ARRAKIS_SAMPLE_DATASET_PATH="${CMAKE_CURRENT_SOURCE_DIR}/services/ml_model/data/sample_features.csv"
            ARRAKIS_XLK_HOLDINGS_HISTORY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/data/metadata/xlk_holdings_history.csv"
    )
    add_test(NAME arrakis_model_core_tests COMMAND arrakis_model_core_tests)
    if(TARGET arrakis-import-fnspid-sectors AND TARGET arrakis-build-xlk-combined)
        add_test(NAME arrakis_fnspid_import_manifest
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/fnspid_import_manifest_test.sh
                $<TARGET_FILE:arrakis-import-fnspid-sectors>
                $<TARGET_FILE:arrakis-build-xlk-combined>)
    endif()

    find_program(ARRAKIS_JQ_EXECUTABLE jq)
    find_program(ARRAKIS_ZIP_EXECUTABLE zip)
    find_program(ARRAKIS_UNZIP_EXECUTABLE unzip)
    if(ARRAKIS_JQ_EXECUTABLE AND ARRAKIS_ZIP_EXECUTABLE AND ARRAKIS_UNZIP_EXECUTABLE)
        add_test(NAME arrakis_sec_nport_extractor_test
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/sec_nport_extractor_test.sh
                ${CMAKE_CURRENT_SOURCE_DIR}/data/metadata/sec_nport/extract_sector_holdings.sh)
    endif()

    add_executable(arrakis_research_backtest_tests tests/research_backtest_test.cpp)
    target_compile_features(arrakis_research_backtest_tests PRIVATE cxx_std_20)
    target_link_libraries(arrakis_research_backtest_tests PRIVATE arrakis_model_core GTest::gtest_main)
    add_test(NAME arrakis_research_backtest_tests COMMAND arrakis_research_backtest_tests)

    if(ARRAKIS_BUILD_MARKET_STREAM)
        add_executable(arrakis_market_core_tests tests/market_core_test.cpp)
        target_compile_features(arrakis_market_core_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_market_core_tests PRIVATE arrakis_market_core)
        add_test(NAME arrakis_market_core_tests COMMAND arrakis_market_core_tests)

        add_executable(arrakis_finnhub_occurrence_tests tests/finnhub_occurrence_id_test.cpp)
        target_compile_features(arrakis_finnhub_occurrence_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_finnhub_occurrence_tests PRIVATE arrakis_market_core GTest::gtest_main)
        add_test(NAME arrakis_finnhub_occurrence_tests COMMAND arrakis_finnhub_occurrence_tests)

        if(ARRAKIS_BUILD_MARKET_STREAM)
            add_executable(arrakis_capture_recorder_tests tests/capture_recorder_test.cpp)
            target_compile_features(arrakis_capture_recorder_tests PRIVATE cxx_std_20)
            target_link_libraries(arrakis_capture_recorder_tests PRIVATE arrakis_capture_core GTest::gtest_main)
            add_test(NAME arrakis_capture_recorder_tests COMMAND arrakis_capture_recorder_tests)

            add_executable(arrakis_capture_recorder_cli_tests tests/capture_recorder_cli_integration_test.cpp)
            target_compile_features(arrakis_capture_recorder_cli_tests PRIVATE cxx_std_20)
            target_link_libraries(arrakis_capture_recorder_cli_tests PRIVATE
                arrakis_capture_core GTest::gtest_main OpenSSL::SSL OpenSSL::Crypto)
            target_compile_definitions(arrakis_capture_recorder_cli_tests PRIVATE
                ARRAKIS_MARKET_INGESTION_PATH="$<TARGET_FILE:market-ingestion>")
            add_dependencies(arrakis_capture_recorder_cli_tests market-ingestion)
            add_test(NAME arrakis_capture_recorder_cli_tests COMMAND arrakis_capture_recorder_cli_tests)
            set_tests_properties(arrakis_capture_recorder_cli_tests PROPERTIES TIMEOUT 30)
        endif()

        add_executable(arrakis_historical_data_tests tests/historical_data_test.cpp)
        target_compile_features(arrakis_historical_data_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_historical_data_tests PRIVATE arrakis_market_core)
        add_test(NAME arrakis_historical_data_tests COMMAND arrakis_historical_data_tests)

        add_executable(arrakis_daily_bars_tests tests/daily_bars_test.cpp)
        target_compile_features(arrakis_daily_bars_tests PRIVATE cxx_std_20)
        target_include_directories(arrakis_daily_bars_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(arrakis_daily_bars_tests PRIVATE GTest::gtest_main)
        add_test(NAME arrakis_daily_bars_tests COMMAND arrakis_daily_bars_tests)

        add_executable(arrakis_streaming_tests tests/streaming_core_test.cpp)
        target_compile_features(arrakis_streaming_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_streaming_tests PRIVATE arrakis_streaming_core arrakis_bar_aggregator_core GTest::gtest_main)
        add_test(NAME arrakis_streaming_tests COMMAND arrakis_streaming_tests)

        add_executable(arrakis_checkpoint_batch_tests tests/checkpoint_batch_test.cpp)
        target_compile_features(arrakis_checkpoint_batch_tests PRIVATE cxx_std_20)
        target_include_directories(arrakis_checkpoint_batch_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/services/bar_aggregator/include)
        target_link_libraries(arrakis_checkpoint_batch_tests PRIVATE arrakis_streaming_core arrakis_bar_aggregator_core GTest::gtest_main)
        add_test(NAME arrakis_checkpoint_batch_tests COMMAND arrakis_checkpoint_batch_tests)

        add_executable(arrakis_postgres_durability_config_tests tests/postgres_durability_config_test.cpp)
        target_compile_features(arrakis_postgres_durability_config_tests PRIVATE cxx_std_20)
        target_include_directories(arrakis_postgres_durability_config_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(arrakis_postgres_durability_config_tests PRIVATE GTest::gtest_main)
        add_test(NAME arrakis_postgres_durability_config_tests COMMAND arrakis_postgres_durability_config_tests)

        add_executable(arrakis_stage_trace_tests tests/stage_trace_test.cpp)
        target_compile_features(arrakis_stage_trace_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_stage_trace_tests PRIVATE arrakis_market_core GTest::gtest_main)
        add_test(NAME arrakis_stage_trace_tests COMMAND arrakis_stage_trace_tests)

        add_executable(arrakis_completeness_auditor_tests tests/completeness_auditor_test.cpp)
        target_compile_features(arrakis_completeness_auditor_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_completeness_auditor_tests PRIVATE arrakis_database_core GTest::gtest_main)
        add_test(NAME arrakis_completeness_auditor_tests COMMAND arrakis_completeness_auditor_tests)

        add_executable(arrakis_trade_spool_tests tests/trade_spool_test.cpp)
        target_compile_features(arrakis_trade_spool_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_trade_spool_tests PRIVATE arrakis_trade_spool_core GTest::gtest_main)
        add_test(NAME arrakis_trade_spool_tests COMMAND arrakis_trade_spool_tests)

        add_executable(arrakis_aggregation_checkpoint_api_test tests/aggregation_checkpoint_api_test.cpp)
        target_compile_features(arrakis_aggregation_checkpoint_api_test PRIVATE cxx_std_20)
        target_link_libraries(arrakis_aggregation_checkpoint_api_test PRIVATE arrakis_database_core GTest::gtest_main)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(arrakis_aggregation_checkpoint_api_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
        endif()
        add_test(NAME arrakis_aggregation_checkpoint_api_integration
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/aggregation_checkpoint_api_integration.sh
                    $<TARGET_FILE:arrakis_aggregation_checkpoint_api_test>)
        set_tests_properties(arrakis_aggregation_checkpoint_api_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)

        add_executable(arrakis_proto_compatibility_tests tests/proto_compatibility_test.cpp)
        target_compile_features(arrakis_proto_compatibility_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_proto_compatibility_tests PRIVATE arrakis_streaming_core GTest::gtest_main)
        add_test(NAME arrakis_proto_compatibility_tests COMMAND arrakis_proto_compatibility_tests)

        add_test(NAME arrakis_trade_digest_migration_smoke
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/trade_digest_migration_smoke.sh)
        set_tests_properties(arrakis_trade_digest_migration_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

        add_executable(market-stream-fixture tests/market_stream_fixture.cpp)
        target_compile_features(market-stream-fixture PRIVATE cxx_std_20)
        target_link_libraries(market-stream-fixture PRIVATE arrakis_market_core arrakis_capture_core arrakis_trade_spool_core OpenSSL::Crypto)
        if(TARGET news-prediction-service)
            add_executable(news-prediction-fixture tests/news_prediction_fixture.cpp)
            target_compile_features(news-prediction-fixture PRIVATE cxx_std_20)
            target_include_directories(news-prediction-fixture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/services/news_nlp/include)
            target_link_libraries(news-prediction-fixture PRIVATE arrakis_market_core)
            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
                target_compile_options(news-prediction-fixture PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
            endif()
            add_test(NAME arrakis_news_prediction_service_integration
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/news_prediction_service_integration.sh
                        $<TARGET_FILE:news-prediction-service> $<TARGET_FILE:news-prediction-fixture>)
            set_tests_properties(arrakis_news_prediction_service_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        endif()
        if(TARGET feature-engine)
            add_test(NAME arrakis_market_stream_replay_integration
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/market_stream_replay_integration.sh
                    $<TARGET_FILE:bar-aggregator> $<TARGET_FILE:feature-engine> $<TARGET_FILE:market-stream-fixture>)
            set_tests_properties(arrakis_market_stream_replay_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        endif()
        add_test(NAME arrakis_kafka_commit_rebalance_integration
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/kafka_commit_rebalance_integration.sh
                $<TARGET_FILE:market-stream-fixture> $<TARGET_FILE:market-ingestion>)
        set_tests_properties(arrakis_kafka_commit_rebalance_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        if(TARGET market-ingestion AND TARGET market-stream-fixture AND TARGET bar-aggregator)
            add_test(NAME arrakis_market_ingestion_ack_boundary_integration
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/market_ingestion_ack_boundary_integration.sh
                    $<TARGET_FILE:market-ingestion>
                    $<TARGET_FILE:market-stream-fixture>
                    $<TARGET_FILE:bar-aggregator>)
            set_tests_properties(arrakis_market_ingestion_ack_boundary_integration
                PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
        endif()
        if(TARGET feature-engine AND TARGET market-api AND TARGET news-prediction-service)
            add_test(NAME arrakis_market_news_product_integration
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/market_news_product_integration.sh
                    $<TARGET_FILE:market-ingestion>
                    $<TARGET_FILE:bar-aggregator>
                    $<TARGET_FILE:feature-engine>
                    $<TARGET_FILE:daily-bar-loader>
                    $<TARGET_FILE:news-ingestion>
                    $<TARGET_FILE:news-enricher>
                    $<TARGET_FILE:news-prediction-service>
                    $<TARGET_FILE:market-api>)
            set_tests_properties(arrakis_market_news_product_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
        endif()
        add_executable(arrakis_news_nlp_tests tests/news_nlp_test.cpp)
        target_compile_features(arrakis_news_nlp_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_news_nlp_tests PRIVATE arrakis_news_nlp_core GTest::gtest_main)
        target_compile_definitions(arrakis_news_nlp_tests PRIVATE ARRAKIS_BACKEND_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        add_test(NAME arrakis_news_nlp_tests COMMAND arrakis_news_nlp_tests)
        add_executable(arrakis_news_polling_tests tests/news_polling_test.cpp)
        target_compile_features(arrakis_news_polling_tests PRIVATE cxx_std_20)
        target_link_libraries(arrakis_news_polling_tests PRIVATE arrakis_sector_membership arrakis_xlk_membership GTest::gtest_main)
        add_test(NAME arrakis_news_polling_tests COMMAND arrakis_news_polling_tests)
        add_executable(arrakis_finbert_smoke_test tests/finbert_smoke_test.cpp)
        target_compile_features(arrakis_finbert_smoke_test PRIVATE cxx_std_20)
        target_link_libraries(arrakis_finbert_smoke_test PRIVATE arrakis_news_nlp_core GTest::gtest_main)
        add_test(NAME arrakis_finbert_smoke_test COMMAND arrakis_finbert_smoke_test)
        add_test(NAME arrakis_news_inference_integration
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/news_inference_integration.sh)
        set_tests_properties(arrakis_news_inference_integration PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME arrakis_signal_export_tests
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/signal_export_test.sh)
        set_tests_properties(arrakis_signal_export_tests PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME arrakis_deployed_news_model_contract
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_news_model.sh)
        if(TARGET market-api)
            add_test(NAME arrakis_news_snapshot_integration
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/news_snapshot_integration.sh $<TARGET_FILE:market-api>)
            set_tests_properties(arrakis_news_snapshot_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        endif()
        add_executable(arrakis_news_enricher_recovery_test tests/news_enricher_recovery_test.cpp)
        target_compile_features(arrakis_news_enricher_recovery_test PRIVATE cxx_std_20)
        target_link_libraries(arrakis_news_enricher_recovery_test PRIVATE arrakis_database_core arrakis_news_nlp_core)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(arrakis_news_enricher_recovery_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
        endif()
        add_test(NAME arrakis_news_enricher_recovery_integration
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/news_enricher_recovery_integration.sh
                $<TARGET_FILE:arrakis_news_enricher_recovery_test>)
        set_tests_properties(arrakis_news_enricher_recovery_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
        add_executable(arrakis_research_signal_persistence_test tests/research_signal_persistence_test.cpp)
        target_compile_features(arrakis_research_signal_persistence_test PRIVATE cxx_std_20)
        target_link_libraries(arrakis_research_signal_persistence_test PRIVATE arrakis_database_core)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(arrakis_research_signal_persistence_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
        endif()
        add_test(NAME arrakis_research_signal_persistence_integration
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/research_signal_persistence_integration.sh
                    $<TARGET_FILE:arrakis_research_signal_persistence_test>)
        set_tests_properties(arrakis_research_signal_persistence_integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
        if(TARGET arrakis-build-mrn-sector-articles)
            add_test(NAME arrakis_mrn_ingestion_fixture
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/mrn_ingestion_integration.sh
                    $<TARGET_FILE:arrakis-build-mrn-sector-articles>)
        endif()
    endif()
endif()

if(BUILD_TESTING)
    add_executable(arrakis_market_feature_tests tests/market_features_test.cpp)
    target_compile_features(arrakis_market_feature_tests PRIVATE cxx_std_20)
    target_include_directories(arrakis_market_feature_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/services/news_nlp/include)
    target_link_libraries(arrakis_market_feature_tests PRIVATE GTest::gtest_main)
    add_test(NAME arrakis_market_feature_tests COMMAND arrakis_market_feature_tests)
    add_executable(arrakis_target_derivation_tests tests/target_derivation_test.cpp)
    target_compile_features(arrakis_target_derivation_tests PRIVATE cxx_std_20)
    target_include_directories(arrakis_target_derivation_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/services/ml_model/include)
    target_link_libraries(arrakis_target_derivation_tests PRIVATE GTest::gtest_main)
    add_test(NAME arrakis_target_derivation_tests COMMAND arrakis_target_derivation_tests)
    add_executable(arrakis_forward_return_rank_dataset_tests tests/forward_return_rank_dataset_test.cpp)
    target_compile_features(arrakis_forward_return_rank_dataset_tests PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(
            arrakis_forward_return_rank_dataset_tests
            PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror
        )
    endif()
    add_test(NAME arrakis_forward_return_rank_dataset_tests COMMAND arrakis_forward_return_rank_dataset_tests)
endif()
