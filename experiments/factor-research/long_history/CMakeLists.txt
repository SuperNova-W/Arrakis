cmake_minimum_required(VERSION 3.20)
project(long_history LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(LONG_HISTORY_SANITIZERS "Enable address and undefined behavior sanitizers" OFF)

find_path(XGBOOST_INCLUDE_DIR xgboost/c_api.h HINTS /opt/homebrew/opt/xgboost/include /usr/local/opt/xgboost/include REQUIRED)
find_library(XGBOOST_LIBRARY xgboost HINTS /opt/homebrew/opt/xgboost/lib /usr/local/opt/xgboost/lib REQUIRED)

add_library(long_history_core STATIC history.cpp)
target_include_directories(long_history_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(long_history_study study.cpp)
target_link_libraries(long_history_study PRIVATE long_history_core)

add_executable(long_history_model model.cpp)
target_include_directories(long_history_model PRIVATE ${XGBOOST_INCLUDE_DIR})
target_link_libraries(long_history_model PRIVATE long_history_core ${XGBOOST_LIBRARY})

add_executable(long_history_transfer transfer.cpp)
target_include_directories(long_history_transfer PRIVATE ${XGBOOST_INCLUDE_DIR})
target_link_libraries(long_history_transfer PRIVATE long_history_core ${XGBOOST_LIBRARY})

add_executable(long_history_test test.cpp)
target_link_libraries(long_history_test PRIVATE long_history_core)

foreach(target long_history_core long_history_study long_history_model long_history_transfer long_history_test)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  if(LONG_HISTORY_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  endif()
endforeach()

enable_testing()
add_test(NAME long_history_test COMMAND long_history_test)
