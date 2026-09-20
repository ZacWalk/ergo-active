cmake_minimum_required(VERSION 3.21)

project(ergo-active LANGUAGES C VERSION 1.2.0)

# ergo-active, the break reminder: C17 on libdesktop's platform and views (src/app.h). The suites, C on
# tests/dd_test.h, test the usage store, the dashboard's model and its view's block in one program.

if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "ergo-active builds with MSVC on Windows; no other Windows toolchain is supported.")
endif()
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "ergo-active builds on Windows, Linux, and macOS.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ergo-active is 64-bit only; configure with an x64 toolchain.")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# dd's C settings, the same script in every repository: dd_c_target(target) on every first-party C target.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

option(DD_SANITIZE "Instrument the application, tests and dependencies with AddressSanitizer" OFF)
if(DD_SANITIZE)
    if(MSVC)
        # ASan cannot be combined with the run-time checks CMake's Debug flags ask for.
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        set(CMAKE_MSVC_RUNTIME_CHECKS "")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

# Release builds are compiled for speed. A release preset that builds RelWithDebInfo for its PDBs would otherwise have
# CMake downgrade /O2's implied /Ob2 to /Ob1. Replaced rather than appended, which would report D9025.
if(MSVC AND DEFINED CMAKE_C_FLAGS_RELWITHDEBINFO)
    string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

# The application and the static platform layer use the same CRT.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# libdesktop's pin is in cmake/dd-dependencies.json. A sibling ../libdesktop checkout is built in its place when there
# is one, so a local edit there reaches this build at once; CI and a fresh clone build the pin.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

# The platform's own calls - idle input, the screen's lock - are in one fenced file per system, named for it, where
# sys and platform have nothing. Linux loads libX11 and libXss by name, so only the dynamic loader is linked there.
set(ergo_active_native_sources src/native.h)
if(WIN32)
    list(APPEND ergo_active_native_sources src/native_win.c)
    set(ergo_active_native_libraries wtsapi32)
elseif(APPLE)
    list(APPEND ergo_active_native_sources src/native_macos.c)
    set(ergo_active_native_libraries "-framework CoreFoundation" "-framework CoreGraphics")
else()
    list(APPEND ergo_active_native_sources src/native_linux.c)
    set(ergo_active_native_libraries ${CMAKE_DL_LIBS})
endif()

# Everything but main.c, which the tests replace with their own.
set(ergo_active_sources
    src/agent.c
    src/app.c
    src/app.h
    src/chart.c
    src/chart.h
    src/dashboard.c
    src/dashboard.h
    src/model.c
    src/model.h
    src/saver.c
    src/saver.h
    src/services.c
    src/services.h
    src/views.c
    ${ergo_active_native_sources})

# The window's icon off Windows, src/res/app-icon.bmp, and the bundle's app-icon.icns are taken from beside the ICO.
libdesktop_add_app(ergo-active
    SOURCES
        src/main.c
        ${ergo_active_sources}
    ICON        src/res/ergo-active.ico
    DESCRIPTION "ergo-active break reminder"
    OUTPUT_NAME ergo-active-64
)
dd_c_target(ergo-active)
target_include_directories(ergo-active PRIVATE src)
target_link_libraries(ergo-active PRIVATE libdesktop::ui ${ergo_active_native_libraries})

set_target_properties(ergo-active PROPERTIES DEBUG_POSTFIX d)
# Windows binaries land in exe\. Linux ones stay in the build tree, so neither they nor the log each
# writes beside itself meet the Windows ones.
if(WIN32)
    set_target_properties(ergo-active PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/exe"
    )
endif()
if(DD_SANITIZE)
    set_target_properties(ergo-active PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_BINARY_DIR}/exe")
endif()

include(CTest)
if(BUILD_TESTING)
    # One program runs the suites: the application's sources without main.c, and the tests' memory host.
    add_executable(ergo-active_tests
        ${ergo_active_sources}
        tests/dashboard_tests.c
        tests/dd_test.h
        tests/ergo-active_tests.h
        tests/ergo-active_tests_main.c
        tests/input_tests.c
        tests/memory_host.h
        tests/usage_tests.c)
    dd_c_target(ergo-active_tests)
    target_include_directories(ergo-active_tests PRIVATE src tests)
    target_link_libraries(ergo-active_tests PRIVATE libdesktop::ui libdesktop::platform ${ergo_active_native_libraries})
    foreach(suite IN ITEMS usage dashboard input)
        add_test(NAME ergo-active-${suite}
            COMMAND ergo-active_tests --data "${PROJECT_SOURCE_DIR}/tests" "${suite}.*")
        set_tests_properties(ergo-active-${suite} PROPERTIES LABELS "ergo-active;headless" TIMEOUT 60)
    endforeach()

    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME dd-h COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake)
    set_tests_properties(dd-h PROPERTIES LABELS "ergo-active;headless")

    # dd's docs/build.md, "The checks": the application allocates through the allocator main makes, so no file
    # calls the C runtime's, but for dd_test.h, the test runner's own counting allocator.
    add_test(NAME alloc-sites COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} "-DDIRS=src;tests"
        "-DALLOWED=tests/dd_test.h" -P ${PROJECT_SOURCE_DIR}/cmake/alloc-sites.cmake)
    # A scan that finds no files still exits 0, so the output must report that it checked at least one.
    set_tests_properties(alloc-sites PROPERTIES LABELS "ergo-active;headless" TIMEOUT 30
        PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")

    # The app's agent session (docs/mcp.md and libdesktop's docs/mcp.md), driven as an agent drives it with its window out of sight.
    # A session takes no instance lock and saves nothing, so it neither meets a running reminder nor changes its data.
    libdesktop_add_agent_test(ergo-active NAME ergo-active-agent LABELS "ergo-active;headless")
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME ergo-active-mcp
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/test_mcp_session.py"
                    "${LIBDESKTOP_CMAKE_DIR}/../tools" "$<TARGET_FILE:ergo-active>")
        set_tests_properties(ergo-active-mcp PROPERTIES LABELS "ergo-active;headless" TIMEOUT 120)
    endif()

    if(WIN32)
        add_test(NAME ergo-active-manifest COMMAND "${CMAKE_COMMAND}"
            "-DEXE=$<TARGET_FILE:ergo-active>" -P "${PROJECT_SOURCE_DIR}/tests/manifest.cmake")
        set_tests_properties(ergo-active-manifest PROPERTIES TIMEOUT 30 LABELS "ergo-active;headless")
    else()
        # The dashboard over SDL's offscreen driver, sent SIGTERM two seconds after it handles it, as
        # the end of a desktop session sends it: it comes up and quits cleanly. Runtime, settings and
        # data folders of its own keep it from a running reminder, which a second instance would
        # signal, and from its history.
        set(home "${CMAKE_CURRENT_BINARY_DIR}/offscreen-home")
        file(MAKE_DIRECTORY "${home}/runtime" "${home}/config" "${home}/data" "${home}/cache")
        file(CHMOD "${home}/runtime" DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
        add_test(NAME ergo-active-offscreen
            COMMAND sh "${PROJECT_SOURCE_DIR}/tests/run-until-term.sh" $<TARGET_FILE:ergo-active>)
        set_tests_properties(ergo-active-offscreen PROPERTIES TIMEOUT 90 LABELS "ergo-active;headless"
            ENVIRONMENT "SDL_VIDEODRIVER=offscreen;XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        if(TEST ergo-active-agent)
            set_property(TEST ergo-active-agent APPEND PROPERTY ENVIRONMENT
                "XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        endif()
        if(TEST ergo-active-mcp)
            set_tests_properties(ergo-active-mcp PROPERTIES ENVIRONMENT
                "SDL_VIDEODRIVER=offscreen;XDG_RUNTIME_DIR=${home}/runtime;XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        endif()
    endif()
endif()
