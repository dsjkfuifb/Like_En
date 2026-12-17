cmake_minimum_required(VERSION 3.25)

set(BIME_CTRANSLATE2_ROOT "D:/deps/ctranslate2" CACHE PATH "Path to installed CTranslate2 CPU INT8 prefix")

# Find vcpkg dependencies (all /MD via x64-windows triplet)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(protobuf CONFIG REQUIRED)
find_package(absl CONFIG REQUIRED)

find_package(sentencepiece CONFIG QUIET)
if(NOT TARGET sentencepiece::sentencepiece)
    find_path(SENTENCEPIECE_INCLUDE_DIR NAMES sentencepiece_processor.h REQUIRED)
    find_library(SENTENCEPIECE_LIBRARY_RELEASE NAMES sentencepiece
        PATHS "${CMAKE_PREFIX_PATH}" "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}"
        PATH_SUFFIXES lib REQUIRED)
    find_library(SENTENCEPIECE_LIBRARY_DEBUG NAMES sentencepiece
        PATHS "${CMAKE_PREFIX_PATH}" "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug"
        PATH_SUFFIXES lib)
    add_library(sentencepiece::sentencepiece STATIC IMPORTED)
    set_target_properties(sentencepiece::sentencepiece PROPERTIES
        IMPORTED_LOCATION "${SENTENCEPIECE_LIBRARY_RELEASE}"
        IMPORTED_LOCATION_RELEASE "${SENTENCEPIECE_LIBRARY_RELEASE}"
        IMPORTED_LOCATION_RELWITHDEBINFO "${SENTENCEPIECE_LIBRARY_RELEASE}"
        INTERFACE_INCLUDE_DIRECTORIES "${SENTENCEPIECE_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "protobuf::libprotobuf-lite;absl::strings;absl::flags;absl::flags_parse;absl::log;absl::check"
    )
    if(SENTENCEPIECE_LIBRARY_DEBUG)
        set_target_properties(sentencepiece::sentencepiece PROPERTIES
            IMPORTED_LOCATION_DEBUG "${SENTENCEPIECE_LIBRARY_DEBUG}"
        )
    endif()
    if(MSVC)
        set_property(TARGET sentencepiece::sentencepiece APPEND PROPERTY
            INTERFACE_COMPILE_DEFINITIONS "_USE_EXTERNAL_ABSL"
        )
    endif()
endif()

# Find CTranslate2 (prefer installed ctranslate2Config.cmake, fallback to manual import)
find_package(ctranslate2 CONFIG QUIET NAMES ctranslate2 CTranslate2 PATHS "${BIME_CTRANSLATE2_ROOT}" NO_DEFAULT_PATH)
if(NOT TARGET CTranslate2::ctranslate2)
    find_path(CT2_INCLUDE_DIR NAMES ctranslate2/translator.h PATHS "${BIME_CTRANSLATE2_ROOT}/include" REQUIRED NO_DEFAULT_PATH)
    find_library(CT2_LIBRARY NAMES ctranslate2 PATHS "${BIME_CTRANSLATE2_ROOT}/lib" REQUIRED NO_DEFAULT_PATH)
    add_library(CTranslate2::ctranslate2 SHARED IMPORTED)
    set_target_properties(CTranslate2::ctranslate2 PROPERTIES
        IMPORTED_IMPLIB "${CT2_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${CT2_INCLUDE_DIR}"
    )
else()
    set_target_properties(CTranslate2::ctranslate2 PROPERTIES
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
    )
endif()

# Collect runtime DLLs from BIME_CTRANSLATE2_ROOT/bin (e.g. ctranslate2.dll, dnnl.dll, libopenblas.dll)
file(GLOB BIME_CT2_RUNTIME_DLLS "${BIME_CTRANSLATE2_ROOT}/bin/*.dll")

# Vendored SQLite3 amalgamation (read-only WITHOUT ROWID, SQLITE_THREADSAFE=2)
add_library(bime_sqlite3 STATIC
    src/third_party/sqlite3/sqlite3.c
)
target_include_directories(bime_sqlite3 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/sqlite3"
)
target_compile_definitions(bime_sqlite3 PRIVATE
    SQLITE_THREADSAFE=2
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_DEFAULT_MEMSTATUS=0
)
if(MSVC)
    set_property(TARGET bime_sqlite3 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# Internal static core library (shared by translator_core.dll and unit tests needing internal classes)
add_library(bime_core_internal STATIC
    src/dict_store.cpp
    src/lru_cache.cpp
    src/language_manager.cpp
    src/ct2_backend.cpp
    src/translator_core.cpp
)
target_compile_features(bime_core_internal PUBLIC cxx_std_17)
target_include_directories(bime_core_internal PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(bime_core_internal PUBLIC
    bime_sqlite3
    CTranslate2::ctranslate2
    sentencepiece::sentencepiece
    nlohmann_json::nlohmann_json
    spdlog::spdlog
)
if(MSVC)
    target_compile_options(bime_core_internal PUBLIC /utf-8 /W4)
    set_property(TARGET bime_core_internal PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# Exported pure C-ABI shared library: translator_core.dll (/MD)
add_library(translator_core SHARED
    src/c_api.cpp
)
target_compile_features(translator_core PUBLIC cxx_std_17)
target_compile_definitions(translator_core PRIVATE BIME_CORE_EXPORTS)
target_include_directories(translator_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(translator_core PRIVATE
    bime_core_internal
)
if(MSVC)
    target_compile_options(translator_core PRIVATE /utf-8 /W4)
    set_property(TARGET translator_core PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

if(WIN32 AND BIME_CT2_RUNTIME_DLLS)
    add_custom_command(TARGET translator_core POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${BIME_CT2_RUNTIME_DLLS}
            "$<TARGET_FILE_DIR:translator_core>"
        COMMENT "Copying CTranslate2 runtime DLLs next to translator_core.dll"
    )
endif()

if(BIME_BUILD_TESTS)
    find_package(GTest CONFIG REQUIRED)

    function(bime_add_unit_test test_name test_src)
        add_executable(${test_name} ${test_src})
        target_compile_features(${test_name} PRIVATE cxx_std_17)
        target_link_libraries(${test_name} PRIVATE
            bime_core_internal
            translator_core
            GTest::gtest
            GTest::gtest_main
        )
        if(MSVC)
            target_compile_options(${test_name} PRIVATE /utf-8 /W4)
            set_property(TARGET ${test_name} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        endif()
        target_compile_definitions(${test_name} PRIVATE
            BIME_REPO_ROOT="${CMAKE_SOURCE_DIR}"
        )
        if(WIN32 AND BIME_CT2_RUNTIME_DLLS)
            add_custom_command(TARGET ${test_name} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${BIME_CT2_RUNTIME_DLLS}
                    "$<TARGET_FILE_DIR:${test_name}>"
            )
        endif()
        add_test(NAME ${test_name} COMMAND ${test_name})
    endfunction()

    bime_add_unit_test(test_dict_store tests/test_dict_store.cpp)
    bime_add_unit_test(test_lru_and_seq tests/test_lru_and_seq.cpp)
    bime_add_unit_test(test_c_api_abi tests/test_c_api_abi.cpp)
    bime_add_unit_test(test_nmt_backend tests/test_nmt_backend.cpp)
endif()
