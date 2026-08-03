cmake_minimum_required(VERSION 3.24)

project(history_assistant VERSION 0.4.5 LANGUAGES CXX)

if (NOT WIN32)
    message(FATAL_ERROR "history-assistant currently supports Windows only")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(UNICODE _UNICODE NOMINMAX)
if (MSVC)
    add_compile_options(/utf-8)
endif()

# Dependency roots are cache variables so a clone never depends on the
# original developer's drive layout. Environment variables of the same name
# are accepted as convenient defaults for CI and local developer shells.
set(HISTORY_QT_ROOT "$ENV{HISTORY_QT_ROOT}" CACHE PATH
        "Qt 5.15 MSVC root, for example C:/Qt/5.15.2/msvc2019_64")
if (HISTORY_QT_ROOT)
    list(PREPEND CMAKE_PREFIX_PATH "${HISTORY_QT_ROOT}")
endif()
find_package(Qt5 5.15 REQUIRED COMPONENTS Core Gui Widgets)

set(HISTORY_OPENCV_DIR "$ENV{HISTORY_OPENCV_DIR}" CACHE PATH
        "OpenCV 4.10 install directory containing OpenCVConfig.cmake")
if (HISTORY_OPENCV_DIR)
    set(OpenCV_DIR "${HISTORY_OPENCV_DIR}")
endif()
# RapidOCR in this project is compiled against OpenCV 4.10. Loading another
# ABI-compatible-looking OpenCV build can still crash at runtime, so require
# the exact version instead of silently accepting 4.12 or newer.
find_package(OpenCV 4.10 EXACT REQUIRED COMPONENTS core imgproc imgcodecs)

set(HISTORY_ONNXRUNTIME_ROOT "$ENV{HISTORY_ONNXRUNTIME_ROOT}" CACHE PATH
        "Root of the ONNX Runtime Windows x64 package")

if (NOT HISTORY_ONNXRUNTIME_ROOT)
    message(FATAL_ERROR
            "Set HISTORY_ONNXRUNTIME_ROOT to the ONNX Runtime Windows x64 root")
endif()

set(HISTORY_ONNXRUNTIME_LIBRARY
        "${HISTORY_ONNXRUNTIME_ROOT}/lib/onnxruntime.lib" CACHE FILEPATH
        "ONNX Runtime import library")
set(HISTORY_ONNXRUNTIME_RUNTIME
        "${HISTORY_ONNXRUNTIME_ROOT}/lib/onnxruntime.dll" CACHE FILEPATH
        "ONNX Runtime DLL")

if (NOT EXISTS "${HISTORY_ONNXRUNTIME_LIBRARY}" OR
    NOT EXISTS "${HISTORY_ONNXRUNTIME_RUNTIME}" OR
    NOT EXISTS "${HISTORY_ONNXRUNTIME_ROOT}/include/onnxruntime_cxx_api.h")
    message(FATAL_ERROR "HISTORY_ONNXRUNTIME_ROOT is incomplete")
endif()

set(HISTORY_OPENCV_BIN_DIR "$ENV{HISTORY_OPENCV_BIN_DIR}" CACHE PATH
        "Directory containing the OpenCV 4.10 runtime DLLs")
if (NOT HISTORY_OPENCV_BIN_DIR)
    set(HISTORY_OPENCV_BIN_DIR
            "${OpenCV_DIR}/${OpenCV_ARCH}/${OpenCV_RUNTIME}/bin")
endif()
if (EXISTS "${HISTORY_OPENCV_BIN_DIR}/opencv_world4100.dll")
    set(HISTORY_OPENCV_USE_WORLD ON)
elseif (EXISTS "${HISTORY_OPENCV_BIN_DIR}/opencv_core4100.dll" AND
        EXISTS "${HISTORY_OPENCV_BIN_DIR}/opencv_imgproc4100.dll" AND
        EXISTS "${HISTORY_OPENCV_BIN_DIR}/opencv_imgcodecs4100.dll")
    set(HISTORY_OPENCV_USE_WORLD OFF)
else()
    message(FATAL_ERROR
            "OpenCV 4.10 runtime not found in ${HISTORY_OPENCV_BIN_DIR}; expected opencv_world4100.dll or the core/imgproc/imgcodecs 4100 DLLs")
endif()

get_target_property(_qt_qmake Qt5::qmake IMPORTED_LOCATION)
if (NOT _qt_qmake)
    message(FATAL_ERROR "Qt5::qmake was not found")
endif()
execute_process(
        COMMAND "${_qt_qmake}" -query QT_INSTALL_PLUGINS
        OUTPUT_VARIABLE _qt_plugins_default
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
set(HISTORY_QT_PLUGINS_DIR "${_qt_plugins_default}" CACHE PATH
        "Qt plugins directory containing platforms/qwindows.dll")
if (NOT EXISTS "${HISTORY_QT_PLUGINS_DIR}/platforms/qwindows.dll")
    message(FATAL_ERROR
            "Qt Windows platform plugin not found under HISTORY_QT_PLUGINS_DIR")
endif()

set(HISTORY_RAPIDOCR_SOURCE_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/rapidocr")
set(HISTORY_RAPIDOCR_MODELS_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/data/rapidocr/models")
if (NOT IS_DIRECTORY "${HISTORY_RAPIDOCR_MODELS_DIR}")
    message(FATAL_ERROR "Bundled RapidOCR models are missing")
endif()

add_library(rapid_ocr STATIC
        src/third_party/rapidocr/src/AngleNet.cpp
        src/third_party/rapidocr/src/CrnnNet.cpp
        src/third_party/rapidocr/src/DbNet.cpp
        src/third_party/rapidocr/src/OcrUtils.cpp
        src/third_party/rapidocr/src/OcrLite.cpp
        src/third_party/rapidocr/src/clipper.cpp)
target_compile_definitions(rapid_ocr PUBLIC OCR_STATIC)
target_include_directories(rapid_ocr PUBLIC
        "${HISTORY_RAPIDOCR_SOURCE_DIR}/include"
        "${HISTORY_ONNXRUNTIME_ROOT}/include")
target_link_libraries(rapid_ocr PUBLIC
        "${HISTORY_ONNXRUNTIME_LIBRARY}"
        ${OpenCV_LIBS})

add_library(flow_core STATIC
        src/flow/window.cpp
        src/flow/window.h
        src/flow/capture.cpp
        src/flow/capture.h
        src/flow/input.cpp
        src/flow/input.h
        src/flow/ocr.cpp
        src/flow/ocr.h)
target_include_directories(flow_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(flow_core PUBLIC
        rapid_ocr
        Qt5::Core
        user32
        gdi32)

# The checked-in policy lets a normal clone build without shipping or parsing
# the mini-program source. Re-generation remains available as an explicit,
# auditable developer action and still reads appservice.app.js directly.
set(HISTORY_TARGET_DATA
        "${CMAKE_CURRENT_SOURCE_DIR}/data/ordinary_mode_targets.csv.gz"
        CACHE FILEPATH "Compressed complete ordinary-mode target lineups")
set(HISTORY_PREBUILT_STRATEGY
        "${CMAKE_CURRENT_SOURCE_DIR}/data/strategy_policy.json"
        CACHE FILEPATH "Checked-in ordinary-mode strategy policy")
set(HISTORY_APPSERVICE_SOURCE "" CACHE FILEPATH
        "Unpacked mini-program appservice.app.js, required only for regeneration")
option(HISTORY_REGENERATE_STRATEGY
        "Regenerate strategy_policy.json with Python from appservice.app.js and target data" OFF)

if (HISTORY_REGENERATE_STRATEGY)
    if (NOT EXISTS "${HISTORY_APPSERVICE_SOURCE}")
        message(FATAL_ERROR
                "HISTORY_REGENERATE_STRATEGY=ON requires HISTORY_APPSERVICE_SOURCE")
    endif()
    if (NOT EXISTS "${HISTORY_TARGET_DATA}")
        message(FATAL_ERROR "Target data not found: ${HISTORY_TARGET_DATA}")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(HISTORY_STRATEGY_JSON
            "${CMAKE_CURRENT_BINARY_DIR}/generated/strategy_policy.json")
    add_custom_command(
            OUTPUT "${HISTORY_STRATEGY_JSON}"
            COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/strategy.py" generate
                    --source "${HISTORY_APPSERVICE_SOURCE}"
                    --targets "${HISTORY_TARGET_DATA}"
                    --out "${HISTORY_STRATEGY_JSON}"
            DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/strategy.py"
                    "${HISTORY_APPSERVICE_SOURCE}"
                    "${HISTORY_TARGET_DATA}"
            COMMENT "Regenerating ordinary-mode strategy from appservice.app.js"
            VERBATIM)
else()
    if (NOT EXISTS "${HISTORY_PREBUILT_STRATEGY}")
        message(FATAL_ERROR
                "Prebuilt strategy not found: ${HISTORY_PREBUILT_STRATEGY}")
    endif()
    set(HISTORY_STRATEGY_JSON "${HISTORY_PREBUILT_STRATEGY}")
endif()
add_custom_target(history_strategy DEPENDS "${HISTORY_STRATEGY_JSON}")

add_library(history_auto STATIC
        src/auto/controller.cpp
        src/auto/controller.h
        src/auto/strategy.cpp
        src/auto/strategy.h)
target_include_directories(history_auto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(history_auto PUBLIC flow_core Qt5::Core)

set(HISTORY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" CACHE PATH
        "Base directory for runnable binaries")

# Keep the runtime policy in sync even when only the generated data changes
# and the executable itself does not need to relink.
add_custom_target(history_strategy_runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${HISTORY_OUTPUT_DIRECTORY}/$<CONFIG>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${HISTORY_STRATEGY_JSON}"
                "${HISTORY_OUTPUT_DIRECTORY}/$<CONFIG>/strategy_policy.json"
        VERBATIM)
add_dependencies(history_strategy_runtime history_strategy)

function(history_set_output target)
    set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${HISTORY_OUTPUT_DIRECTORY}/$<CONFIG>")
endfunction()

function(history_stage_common_runtime target)
    set(_runtime_dir "$<TARGET_FILE_DIR:${target}>")
    add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${HISTORY_ONNXRUNTIME_RUNTIME}" "${_runtime_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt5::Core>" "${_runtime_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${HISTORY_RAPIDOCR_MODELS_DIR}" "${_runtime_dir}/models"
            VERBATIM)
    if (HISTORY_OPENCV_USE_WORLD)
        add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${HISTORY_OPENCV_BIN_DIR}/opencv_world4100$<$<CONFIG:Debug>:d>.dll"
                        "${_runtime_dir}"
                VERBATIM)
    else()
        add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${HISTORY_OPENCV_BIN_DIR}/opencv_core4100$<$<CONFIG:Debug>:d>.dll"
                        "${_runtime_dir}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${HISTORY_OPENCV_BIN_DIR}/opencv_imgproc4100$<$<CONFIG:Debug>:d>.dll"
                        "${_runtime_dir}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${HISTORY_OPENCV_BIN_DIR}/opencv_imgcodecs4100$<$<CONFIG:Debug>:d>.dll"
                        "${_runtime_dir}"
                VERBATIM)
    endif()
endfunction()

# src/flow_debug.cpp is a local diagnostic harness and is intentionally ignored by
# the public repository. Developers who keep the file locally still get the
# target without changing this build script.
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/flow_debug.cpp")
    add_executable(flow_debug src/flow_debug.cpp)
    target_link_libraries(flow_debug PRIVATE flow_core Qt5::Core)
    history_set_output(flow_debug)
    history_stage_common_runtime(flow_debug)
endif()

add_executable(auto_history src/auto_history.cpp)
target_link_libraries(auto_history PRIVATE history_auto)
add_dependencies(auto_history history_strategy_runtime)
history_set_output(auto_history)
history_stage_common_runtime(auto_history)

add_executable(history_ui WIN32
        src/history_ui.cpp
        src/ui/history_window.cpp
        src/ui/history_window.h)
target_link_libraries(history_ui PRIVATE history_auto Qt5::Widgets)
add_dependencies(history_ui history_strategy_runtime)
history_set_output(history_ui)
history_stage_common_runtime(history_ui)
add_custom_command(TARGET history_ui POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt5::Gui>" "$<TARGET_FILE_DIR:history_ui>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt5::Widgets>" "$<TARGET_FILE_DIR:history_ui>"
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:history_ui>/platforms"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${HISTORY_QT_PLUGINS_DIR}/platforms/qwindows$<$<CONFIG:Debug>:d>.dll"
                "$<TARGET_FILE_DIR:history_ui>/platforms"
        VERBATIM)
