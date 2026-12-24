cmake_minimum_required(VERSION 3.22)
project(arrakis_pubsub_adapter LANGUAGES CXX)

option(ARRAKIS_ENABLE_CLOUD_PUBSUB "Build the optional Google Cloud Pub/Sub adapter" OFF)
if(NOT ARRAKIS_ENABLE_CLOUD_PUBSUB)
  message(STATUS "Cloud Pub/Sub adapter disabled (set ARRAKIS_ENABLE_CLOUD_PUBSUB=ON to opt in)")
  return()
endif()

find_package(google_cloud_cpp_pubsub 3.14.2 EXACT CONFIG REQUIRED)
add_executable(arrakis-pubsub-producer pubsub_producer.cpp)
target_compile_features(arrakis-pubsub-producer PRIVATE cxx_std_20)
target_compile_options(arrakis-pubsub-producer PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(arrakis-pubsub-producer PRIVATE google-cloud-cpp::pubsub)
