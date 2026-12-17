cmake_minimum_required(VERSION 3.25)
project(bilingual_ime LANGUAGES C CXX)

option(BIME_BUILD_TESTS "Build core unit tests" ON)
if(BIME_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(core)
