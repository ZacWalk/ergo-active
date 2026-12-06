cmake_minimum_required(VERSION 3.21)

project(ergo-active LANGUAGES CXX VERSION 1.1.0)

if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "ergo-active builds with MSVC on Windows; no other Windows toolchain is supported.")
endif()
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "ergo-active builds on Windows, Linux, and macOS.")
endif()
if(APPLE)
    enable_language(OBJCXX)
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ergo-active is 64-bit only; configure with an x64 toolchain.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /EHsc")
    foreach(_lang IN ITEMS C CXX)
        if(DEFINED CMAKE_${_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                CMAKE_${_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_lang}_FLAGS_RELWITHDEBINFO}")
        endif()
    endforeach()
else()
    # GCC's Release is CMake's -O3. Its Debug build checks what MSVC's Debug library checks - an index
    # past the end - with libstdc++'s assertions, in libdesktop too.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

# The application and the static platform layer use the same CRT.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# libdesktop's pin is in cmake/dd-dependencies.json. A sibling ../libdesktop checkout is built in its place when there
# is one, so a local edit there reaches this build at once; CI and a fresh clone build the pin.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

# Warnings are /W4 with MSVC and -Wall -Wextra with GCC, and every target builds without one.
function(ergo_active_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 ${ARGN})
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# Each system reports activity its own way. Linux also takes the window's icon from a bitmap the icon
# generator writes beside the ICO.
if(WIN32)
    set(ergo_active_platform_sources src/win-services.h)
elseif(APPLE)
    set(ergo_active_platform_sources src/macos-services.h src/macos-services.mm)
    set_source_files_properties(src/macos-services.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
else()
    set(ergo_active_platform_sources src/linux-services.h src/linux-services.cpp)
endif()

libdesktop_add_app(ergo-active
    SOURCES
        src/main.cpp
        src/app-services.h
        src/data.h
        src/dashboard-layout.h
        src/dashboard-policy.h
        src/desktop-services.h
        src/ui-frame.h
        ${ergo_active_platform_sources}
    ICON        src/res/ergo-active.ico
    DESCRIPTION "ergo-active break reminder"
    VERSION     1.1.0.0
    OUTPUT_NAME ergo-active-64
)

target_include_directories(ergo-active PRIVATE src)
target_link_libraries(ergo-active PRIVATE libdesktop::ui)
ergo_active_options(ergo-active /MP /EHsc /utf-8)
if(APPLE)
    target_link_libraries(ergo-active PRIVATE "-framework CoreGraphics")
elseif(NOT WIN32)
    # libX11 and libXss are loaded when the session has an X server, not linked.
    target_link_libraries(ergo-active PRIVATE ${CMAKE_DL_LIBS})
endif()

set_target_properties(ergo-active PROPERTIES DEBUG_POSTFIX d)
# Windows binaries land in exe\. Linux ones stay in the build tree, so neither they nor the log each
# writes beside itself meet the Windows ones.
if(WIN32)
    set_target_properties(ergo-active PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/exe"
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(ergo_active_tests tests/smoke.cpp)
    target_compile_features(ergo_active_tests PRIVATE cxx_std_23)
    ergo_active_options(ergo_active_tests)
    add_test(NAME ergo_active_unit COMMAND ergo_active_tests)
    set_tests_properties(ergo_active_unit PROPERTIES TIMEOUT 30 LABELS "ergo-active;headless")

    add_executable(ergo_active_usage_tests tests/usage.cpp)
    target_compile_features(ergo_active_usage_tests PRIVATE cxx_std_23)
    target_include_directories(ergo_active_usage_tests PRIVATE src)
    ergo_active_options(ergo_active_usage_tests /EHsc /utf-8)
    add_test(NAME ergo_active_usage COMMAND ergo_active_usage_tests)
    set_tests_properties(ergo_active_usage PROPERTIES TIMEOUT 30 LABELS "ergo-active;headless")

    add_executable(ergo_active_dashboard_tests tests/dashboard.cpp)
    target_compile_features(ergo_active_dashboard_tests PRIVATE cxx_std_23)
    target_include_directories(ergo_active_dashboard_tests PRIVATE src)
    target_compile_definitions(ergo_active_dashboard_tests PRIVATE ERGO_ACTIVE_TESTS)
    target_link_libraries(ergo_active_dashboard_tests PRIVATE libdesktop::ui)
    ergo_active_options(ergo_active_dashboard_tests /EHsc /utf-8)
    add_test(NAME ergo_active_dashboard COMMAND ergo_active_dashboard_tests)
    set_tests_properties(ergo_active_dashboard PROPERTIES TIMEOUT 30 LABELS "ergo-active;headless")

    # The app's agent session (docs/mcp.md and libdesktop's docs/mcp.md), driven as an agent drives it with its window out of sight.
    # A session takes no instance lock and saves nothing, so it neither meets a running reminder nor changes its data.
    libdesktop_add_agent_test(ergo-active NAME ergo_active_agent LABELS "ergo-active;headless")
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME ergo_active_mcp
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/test_mcp_session.py"
                    "${libdesktop_SOURCE_DIR}/tools" "$<TARGET_FILE:ergo-active>")
        set_tests_properties(ergo_active_mcp PROPERTIES LABELS "ergo-active;headless" TIMEOUT 120)
    endif()

    if(WIN32)
        add_test(NAME ergo_active_manifest COMMAND "${CMAKE_COMMAND}"
            "-DEXE=$<TARGET_FILE:ergo-active>" -P "${PROJECT_SOURCE_DIR}/tests/manifest.cmake")
        set_tests_properties(ergo_active_manifest PROPERTIES TIMEOUT 30 LABELS "ergo-active;headless")
    else()
        # The dashboard over SDL's offscreen driver, sent SIGTERM two seconds after it handles it, as
        # the end of a desktop session sends it: it comes up and quits cleanly. Runtime, settings and
        # data folders of its own keep it from a running reminder, which a second instance would
        # signal, and from its history.
        set(home "${CMAKE_CURRENT_BINARY_DIR}/offscreen-home")
        file(MAKE_DIRECTORY "${home}/runtime" "${home}/config" "${home}/data" "${home}/cache")
        file(CHMOD "${home}/runtime" DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
        add_test(NAME ergo_active_offscreen
            COMMAND sh "${PROJECT_SOURCE_DIR}/tests/run-until-term.sh" $<TARGET_FILE:ergo-active>)
        set_tests_properties(ergo_active_offscreen PROPERTIES TIMEOUT 90 LABELS "ergo-active;headless"
            ENVIRONMENT "SDL_VIDEODRIVER=offscreen;XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        if(TEST ergo_active_agent)
            set_property(TEST ergo_active_agent APPEND PROPERTY ENVIRONMENT
                "XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        endif()
        if(TEST ergo_active_mcp)
            set_tests_properties(ergo_active_mcp PROPERTIES ENVIRONMENT
                "SDL_VIDEODRIVER=offscreen;XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        endif()
    endif()
endif()
