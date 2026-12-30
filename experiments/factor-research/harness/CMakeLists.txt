cmake_minimum_required(VERSION 3.20)
project(factor_harness LANGUAGES CXX)

find_package(xgboost CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(factor_harness
  src/baseline.cpp
  src/common.cpp
  src/folds.cpp
  src/holm.cpp
  src/join.cpp
  src/json.cpp
  src/main.cpp
  src/score.cpp
  src/stats.cpp
  src/tests.cpp
  src/xgb.cpp)
target_compile_features(factor_harness PRIVATE cxx_std_20)
target_compile_options(factor_harness PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
target_link_libraries(factor_harness PRIVATE xgboost::xgboost OpenSSL::Crypto)
add_test(NAME factor_harness_tests COMMAND factor_harness test)
