cmake_minimum_required(VERSION 3.24)
project(LocalStockManagerNative VERSION 2.0.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Static CRT (/MT), LTCG/O2 in Release, UTF-8 source & execution charset
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(
        /utf-8
        /EHsc
        /W3
        /permissive-
        /Zc:preprocessor
        /bigobj
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/GL>
        $<$<CONFIG:Release>:/Gy>
        $<$<CONFIG:Release>:/Gw>
        $<$<CONFIG:Release>:/DNDEBUG>
        $<$<CONFIG:Release>:/GS->
    )
    add_compile_definitions(
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
    add_link_options(
        $<$<CONFIG:Release>:/LTCG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
        $<$<CONFIG:Release>:/INCREMENTAL:NO>
    )
endif()

set(CORE_SOURCES
    src/core/utf8_util.cpp
    src/core/json.cpp
    src/core/zip_codec.cpp
    src/core/data_paths.cpp
    src/core/formatter.cpp
    src/core/stock_service.cpp
    src/core/queries.cpp
    src/core/maintenance.cpp
    src/core/excel_exporter.cpp
    src/core/recognition_core.cpp
    src/core/recognition_memory.cpp
    src/core/recognition_http.cpp
    src/platform/settings_store.cpp
    src/platform/image_prep.cpp
)

add_library(lsm_core STATIC ${CORE_SOURCES})
target_include_directories(lsm_core PUBLIC src)
target_link_libraries(lsm_core PUBLIC
    winsqlite3
    winhttp
    crypt32
    bcrypt
    normaliz
    windowscodecs
    ole32
    oleaut32
    uuid
    shlwapi
    shell32
    user32
    gdi32
    gdiplus
    msimg32
    comctl32
    comdlg32
    uxtheme
    dwmapi
)

# WinRT bridge compiled separately to keep headers lean and delay-load runtimeobject
add_library(lsm_winrt STATIC src/platform/winrt_bridge.cpp)
target_include_directories(lsm_winrt PUBLIC src)
if(MSVC)
    target_compile_options(lsm_winrt PRIVATE /await:strict)
endif()
target_link_libraries(lsm_winrt PUBLIC lsm_core runtimeobject windowsapp)

set(UI_SOURCES
    src/ui/theme.cpp
    src/ui/controls.cpp
    src/ui/dialogs.cpp
    src/ui/wholesale_ui.cpp
    src/ui/photo_purchase_ui.cpp
    src/ui/settings_ui.cpp
    src/ui/main_window.cpp
    src/ui/main.cpp
    res/app.rc
)

add_executable(LocalStockManager WIN32 ${UI_SOURCES})
target_include_directories(LocalStockManager PRIVATE src)
target_link_libraries(LocalStockManager PRIVATE lsm_core lsm_winrt delayimp)
if(MSVC)
    # Delay-load heavy runtime DLLs so cold startup stays tiny and low-memory
    target_link_options(LocalStockManager PRIVATE
        /SUBSYSTEM:WINDOWS
        /MANIFEST:NO
        /DELAYLOAD:winhttp.dll
        /DELAYLOAD:windowscodecs.dll
        /DELAYLOAD:shell32.dll
        /DELAYLOAD:crypt32.dll
        /DELAYLOAD:comdlg32.dll
        /DELAYLOAD:ole32.dll
        /DELAYLOAD:oleaut32.dll
        /DELAYLOAD:api-ms-win-core-winrt-l1-1-0.dll
        /DELAYLOAD:api-ms-win-core-winrt-string-l1-1-0.dll
    )
endif()

add_executable(LocalStockManagerTests tests/test_main.cpp)
target_include_directories(LocalStockManagerTests PRIVATE src)
target_link_libraries(LocalStockManagerTests PRIVATE lsm_core lsm_winrt)
if(MSVC)
    target_link_options(LocalStockManagerTests PRIVATE /SUBSYSTEM:CONSOLE)
endif()

add_executable(LocalStockManagerBench tests/benchmark_main.cpp)
target_include_directories(LocalStockManagerBench PRIVATE src)
target_link_libraries(LocalStockManagerBench PRIVATE lsm_core)
if(MSVC)
    target_link_options(LocalStockManagerBench PRIVATE /SUBSYSTEM:CONSOLE)
endif()
