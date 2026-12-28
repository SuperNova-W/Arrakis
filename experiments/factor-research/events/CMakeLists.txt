cmake_minimum_required(VERSION 3.20)
project(events_factor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(EVENTS_SANITIZERS "Enable address and undefined behavior sanitizers" ON)

set(EVENTS_WARNINGS -Wall -Wextra -Wpedantic -Werror)
set(EVENTS_SANITIZE "")
if(EVENTS_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(EVENTS_SANITIZE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()

# Calendar, visibility, release and text logic. No FinBERT, no network.
add_library(events_core STATIC
  market_calendar.cpp
  event_index.cpp
  release_schedule.cpp
  fed_html.cpp
  fed_calendar.cpp
  text_scores.cpp
  panel.cpp)
target_include_directories(events_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(events_core PRIVATE ${EVENTS_WARNINGS} ${EVENTS_SANITIZE})

# The panel builder reads saved inputs only.
add_executable(events_factor main.cpp)
target_link_libraries(events_factor PRIVATE events_core)
target_compile_options(events_factor PRIVATE ${EVENTS_WARNINGS} ${EVENTS_SANITIZE})
target_link_options(events_factor PRIVATE ${EVENTS_SANITIZE})

# FinBERT scorer, separate from the builder. Needs the repository's ONNX Runtime and the pinned model files.
find_package(Boost REQUIRED COMPONENTS json)
find_package(OpenSSL REQUIRED)
find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h
  PATHS /opt/homebrew/opt/onnxruntime/include /usr/local/include /opt/homebrew/Cellar/onnxruntime/1.31.1/include/onnxruntime)
find_library(ONNXRUNTIME_LIBRARY onnxruntime PATHS /opt/homebrew/opt/onnxruntime/lib /usr/local/lib)
if(NOT ONNXRUNTIME_INCLUDE_DIR OR NOT ONNXRUNTIME_LIBRARY)
  message(FATAL_ERROR "FinBERT scoring requires the repository's ONNX Runtime installation")
endif()
set(REPO_NEWS_NLP ${CMAKE_CURRENT_SOURCE_DIR}/../../../backend/services/news_nlp)
add_executable(score_text score_text.cpp ${REPO_NEWS_NLP}/src/finbert.cpp)
target_include_directories(score_text PRIVATE ${REPO_NEWS_NLP}/include ${ONNXRUNTIME_INCLUDE_DIR})
target_compile_definitions(score_text PRIVATE ARRAKIS_HAS_ONNXRUNTIME=1)
target_link_libraries(score_text PRIVATE events_core Boost::json OpenSSL::Crypto ${ONNXRUNTIME_LIBRARY})
target_compile_options(score_text PRIVATE ${EVENTS_WARNINGS} ${EVENTS_SANITIZE})
target_link_options(score_text PRIVATE ${EVENTS_SANITIZE})

enable_testing()
add_executable(events_tests tests.cpp)
target_link_libraries(events_tests PRIVATE events_core)
target_compile_options(events_tests PRIVATE ${EVENTS_WARNINGS} ${EVENTS_SANITIZE})
target_link_options(events_tests PRIVATE ${EVENTS_SANITIZE})
add_test(NAME events_factor_units COMMAND events_tests)
