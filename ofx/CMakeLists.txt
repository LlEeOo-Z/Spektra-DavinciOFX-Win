cmake_minimum_required(VERSION 3.20)
project(SpektraLabOFX LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "W1 currently requires 64-bit Windows and MSVC")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SpektraLab OFX must be built for x64")
endif()

set(SPEKTRALAB_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
get_filename_component(SPEKTRALAB_REPO_ROOT "${SPEKTRALAB_REPO_ROOT}" ABSOLUTE)
set(SPEKTRALAB_ENGINE_BUILD "${SPEKTRALAB_REPO_ROOT}/build/windows" CACHE PATH
    "Existing Release build of the SpektraLab engine")
set(SPEKTRALAB_ENGINE_RESOURCES "${SPEKTRALAB_ENGINE_BUILD}/resources" CACHE PATH
    "Baked engine profiles and compiled Vulkan kernels")

set(OPENFX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openfx")
set(OPENFX_SUPPORT_SOURCES
    ofxsMultiThread.cpp
    ofxsInteract.cpp
    ofxsProperty.cpp
    ofxsLog.cpp
    ofxsCore.cpp
    ofxsPropertyValidation.cpp
    ofxsImageEffect.cpp
    ofxsParams.cpp
)
list(TRANSFORM OPENFX_SUPPORT_SOURCES PREPEND "${OPENFX_ROOT}/Support/Library/")

# OpenFX 1.4's Support Library still uses auto_ptr and dynamic exception
# specifications. Keep this adapter on C++14; the separately built engine
# remains C++20 and is reached only through its stable C ABI.
add_library(ofx_support STATIC ${OPENFX_SUPPORT_SOURCES})
target_compile_features(ofx_support PUBLIC cxx_std_14)
target_include_directories(ofx_support PUBLIC
    "${OPENFX_ROOT}/include"
    "${OPENFX_ROOT}/Support/include"
)
target_compile_definitions(ofx_support PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(ofx_support PROPERTIES POSITION_INDEPENDENT_CODE ON)

foreach(component engine core volk)
    if(component STREQUAL "engine")
        set(library_name spektralab_engine)
    elseif(component STREQUAL "core")
        set(library_name spektralab_core)
    else()
        set(library_name spk_volk)
    endif()
    set(library_path "${SPEKTRALAB_ENGINE_BUILD}/Release/${library_name}.lib")
    if(NOT EXISTS "${library_path}")
        message(FATAL_ERROR
            "Missing ${library_path}. Build engine/ in Release mode before configuring ofx/.")
    endif()
    add_library(spektralab_${component} STATIC IMPORTED GLOBAL)
    set_target_properties(spektralab_${component} PROPERTIES IMPORTED_LOCATION "${library_path}")
endforeach()

set(SPEKTRALAB_ENGINE_LIBRARIES spektralab_engine spektralab_core spektralab_volk)
set(SPEKTRALAB_W1_SOURCES
    src/engine_bridge.cpp
    src/engine_bridge.hpp
)

set(SPEKTRALAB_OFX_BUNDLE "${CMAKE_CURRENT_BINARY_DIR}/bundle/SpektraLab.ofx.bundle")
set(SPEKTRALAB_OFX_BINARY_DIR "${SPEKTRALAB_OFX_BUNDLE}/Contents/Win64")
add_library(SpektraLab SHARED src/SpektraLabPlugin.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(SpektraLab PRIVATE cxx_std_14)
target_compile_definitions(SpektraLab PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(SpektraLab PRIVATE /utf-8)
target_include_directories(SpektraLab PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${SPEKTRALAB_REPO_ROOT}/engine/include"
)
target_link_libraries(SpektraLab PRIVATE ofx_support ${SPEKTRALAB_ENGINE_LIBRARIES})
set_target_properties(SpektraLab PROPERTIES
    PREFIX ""
    OUTPUT_NAME "SpektraLab"
    SUFFIX ".ofx"
    RUNTIME_OUTPUT_DIRECTORY "${SPEKTRALAB_OFX_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${SPEKTRALAB_OFX_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${SPEKTRALAB_OFX_BINARY_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/import-lib"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_BINARY_DIR}/import-lib"
)
if(NOT EXISTS "${SPEKTRALAB_ENGINE_RESOURCES}/profiles")
    message(FATAL_ERROR
        "Engine resources not found at ${SPEKTRALAB_ENGINE_RESOURCES}; expected a profiles directory")
endif()
add_custom_command(TARGET SpektraLab POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${SPEKTRALAB_ENGINE_RESOURCES}"
            "${SPEKTRALAB_OFX_BUNDLE}/Contents/Resources/engine"
    COMMENT "Copying engine profiles and Vulkan kernels into the OFX bundle"
    VERBATIM
)

# This executable uses the exact same bridge as the plug-in. It catches engine,
# resource, C++ linkage and output-layout failures without involving Resolve.
add_executable(spektralab_ofx_probe src/render_probe.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_probe PRIVATE cxx_std_14)
target_include_directories(spektralab_ofx_probe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${SPEKTRALAB_REPO_ROOT}/engine/include"
)
target_link_libraries(spektralab_ofx_probe PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})

add_executable(spektralab_ofx_output_probe src/output_probe.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_output_probe PRIVATE cxx_std_14)
target_include_directories(spektralab_ofx_output_probe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${SPEKTRALAB_REPO_ROOT}/engine/include")
target_link_libraries(spektralab_ofx_output_probe PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})
target_compile_options(spektralab_ofx_output_probe PRIVATE /utf-8)
target_compile_definitions(spektralab_ofx_output_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(spektralab_ofx_headroom_probe src/headroom_probe.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_headroom_probe PRIVATE cxx_std_20)
target_include_directories(spektralab_ofx_headroom_probe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${SPEKTRALAB_REPO_ROOT}/engine/include" "${SPEKTRALAB_REPO_ROOT}/engine/src")
target_link_libraries(spektralab_ofx_headroom_probe PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})

add_executable(spektralab_ofx_clip_cache_probe src/clip_cache_probe.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_clip_cache_probe PRIVATE cxx_std_14)
target_compile_definitions(spektralab_ofx_clip_cache_probe PRIVATE SPEKTRALAB_CLIP_CACHE_PROBE)
target_include_directories(spektralab_ofx_clip_cache_probe PRIVATE "${SPEKTRALAB_REPO_ROOT}/engine/include")
target_link_libraries(spektralab_ofx_clip_cache_probe PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})

add_executable(spektralab_ofx_headroom_performance src/headroom_performance.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_headroom_performance PRIVATE cxx_std_14)
target_include_directories(spektralab_ofx_headroom_performance PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${SPEKTRALAB_REPO_ROOT}/engine/include")
target_link_libraries(spektralab_ofx_headroom_performance PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})

add_executable(spektralab_ofx_timing_probe src/timing_probe.cpp)
target_compile_features(spektralab_ofx_timing_probe PRIVATE cxx_std_14)

# Optional wall-clock and per-node benchmark; it does not run as a test gate.
add_executable(spektralab_ofx_performance src/performance_probe.cpp ${SPEKTRALAB_W1_SOURCES})
target_compile_features(spektralab_ofx_performance PRIVATE cxx_std_14)
target_include_directories(spektralab_ofx_performance PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${SPEKTRALAB_REPO_ROOT}/engine/include"
)
target_link_libraries(spektralab_ofx_performance PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})

# P0: separate C ABI engines on independent worker threads. This deliberately
# bypasses the current OFX bridge singleton to measure actual parallel scaling.
add_executable(spektralab_ofx_parallel_performance src/parallel_performance_probe.cpp)
target_compile_features(spektralab_ofx_parallel_performance PRIVATE cxx_std_14)
target_include_directories(spektralab_ofx_parallel_performance PRIVATE
    "${SPEKTRALAB_REPO_ROOT}/engine/include"
)
target_link_libraries(spektralab_ofx_parallel_performance PRIVATE ${SPEKTRALAB_ENGINE_LIBRARIES})
