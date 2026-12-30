find_program(CARGO_EXECUTABLE cargo REQUIRED)

# Terminal color schemes are one JSON file per scheme, embedded as
# :/resources/color-schemes/<file>.json.  CONFIGURE_DEPENDS re-runs CMake when
# schemes are added or removed; scripts/split-color-schemes.py regenerates them.
file(GLOB COLOR_SCHEME_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/color-schemes/*.json")
if(NOT COLOR_SCHEME_FILES)
    message(FATAL_ERROR
        "No terminal color schemes found in resources/color-schemes")
endif()
list(SORT COLOR_SCHEME_FILES)

# Packaging builds with CMAKE_BUILD_TYPE=None (makepkg owns CXXFLAGS) but still
# needs an optimized Rust bridge, hence the explicit override.
option(SCAMPI_RUST_RELEASE "Build the Rust crates with cargo --release" OFF)

if(CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel" OR SCAMPI_RUST_RELEASE)
    set(RUST_CARGO_ARGS --release)
    set(RUST_TARGET_DIR "${CMAKE_SOURCE_DIR}/target/release")
else()
    set(RUST_CARGO_ARGS)
    set(RUST_TARGET_DIR "${CMAKE_SOURCE_DIR}/target/debug")
endif()
if(MSVC)
    set(RUST_LIBRARY "${RUST_TARGET_DIR}/scampi_bridge.lib")
else()
    set(RUST_LIBRARY "${RUST_TARGET_DIR}/libscampi_bridge.a")
endif()

add_custom_target(scampi_rust_bridge ALL
    COMMAND "${CARGO_EXECUTABLE}" build -p scampi-bridge ${RUST_CARGO_ARGS}
    BYPRODUCTS "${RUST_LIBRARY}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Building the Scampi Rust bridge"
    VERBATIM)

add_library(scampi_bridge STATIC IMPORTED)
set_target_properties(scampi_bridge PROPERTIES
    IMPORTED_LOCATION "${RUST_LIBRARY}")

add_executable(scampi
    main.cpp
    main_window.cpp
    main_window.hpp
    connection_list.cpp
    connection_list.hpp
    connection_dialog.cpp
    connection_dialog.hpp
    key_manager_dialog.cpp
    key_manager_dialog.hpp
    command_palette.cpp
    command_palette.hpp
    dashboard.cpp
    dashboard.hpp
    terminal_widget.cpp
    terminal_widget.hpp
    terminal_tab.cpp
    terminal_tab.hpp
    terminal_schemes.cpp
    terminal_schemes.hpp
    terminal_scheme_dialog.cpp
    terminal_scheme_dialog.hpp
    crash_dialog.cpp
    crash_dialog.hpp
    crash_reporter.cpp
    crash_reporter.hpp
    explorer_format.hpp
    explorer_rsync.cpp
    explorer_rsync.hpp
    explorer_sftp.cpp
    explorer_transfer.cpp
    explorer_ui.cpp
    explorer_widget.cpp
    explorer_widget.hpp
    sftp_dav_server.cpp
    sftp_dav_server.hpp
    tunnel_dialog.cpp
    tunnel_dialog.hpp
    rdp_widget.cpp
    rdp_widget.hpp
    bitwarden_dialog.cpp
    bitwarden_dialog.hpp
    passphrase_dialog.cpp
    passphrase_dialog.hpp
    xpipe_import_dialog.cpp
    xpipe_import_dialog.hpp
    toast.cpp
    toast.hpp
    tooltip.cpp
    tooltip.hpp
    resources.qrc
    flow_layout.cpp
    flow_layout.hpp
    rust_bridge.cpp
    rust_bridge.hpp
    rust_api.h
    theme.cpp
    theme.hpp)

qt_add_resources(scampi "terminal_color_schemes"
    PREFIX "/resources/color-schemes"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/color-schemes"
    FILES ${COLOR_SCHEME_FILES})

add_dependencies(scampi scampi_rust_bridge)

add_custom_target(scampi_cli ALL
    COMMAND "${CARGO_EXECUTABLE}" build -p scampi-cli ${RUST_CARGO_ARGS}
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Building the Scampi CLI"
    VERBATIM)
add_dependencies(scampi scampi_cli)

target_compile_definitions(scampi PRIVATE SCAMPI_VERSION="${PROJECT_VERSION}")
target_include_directories(scampi PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(scampi PRIVATE -Wall -Wextra -Wpedantic)
    # Named frames in crash reports (backtrace_symbols_fd uses the dynamic
    # symbol table when the executable exports its own symbols).
    target_link_options(scampi PRIVATE -rdynamic)
endif()

target_link_libraries(scampi PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Svg
    Qt6::Network
    QCoro6::Core
    scampi_bridge
    ${CMAKE_DL_LIBS}
    Threads::Threads)

if(WIN32)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/resources/scampi.rc.in"
                   "${CMAKE_CURRENT_BINARY_DIR}/scampi.rc" @ONLY)
    target_sources(scampi PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/scampi.rc")
    set_target_properties(scampi PROPERTIES WIN32_EXECUTABLE TRUE)
    target_link_libraries(scampi PRIVATE
        ws2_32 userenv bcrypt ntdll advapi32 crypt32 secur32)
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(scampi PRIVATE m ${DBUS_LIBRARIES})
    target_include_directories(scampi PRIVATE ${DBUS_INCLUDE_DIRS})
endif()

install(TARGETS scampi RUNTIME DESTINATION bin)
if(WIN32)
    install(PROGRAMS "${RUST_TARGET_DIR}/scampi-cli.exe" DESTINATION bin)
    # The MSVC runtime DLLs, so Scampi runs without the VC++ redistributable.
    include(InstallRequiredSystemLibraries)
else()
    install(PROGRAMS "${RUST_TARGET_DIR}/scampi-cli" DESTINATION bin)
endif()
if(UNIX)
    install(FILES "${CMAKE_SOURCE_DIR}/packaging/linux/scampi.desktop"
            DESTINATION share/applications)
    install(FILES "${CMAKE_SOURCE_DIR}/packaging/linux/scampi.metainfo.xml"
            DESTINATION share/metainfo
            RENAME io.github.milkyicedtea.Scampi.metainfo.xml)
    install(FILES "${CMAKE_SOURCE_DIR}/assets/scampi.svg"
            DESTINATION share/icons/hicolor/scalable/apps)
endif()
install(FILES
        "${CMAKE_SOURCE_DIR}/LICENSE"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/licenses/OFL-Inter.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/licenses/OFL-JetBrainsMono.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/licenses/LICENSE-NerdFonts.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/licenses/COLOR-SCHEMES.txt"
        DESTINATION share/licenses/scampi)

if(BUILD_TESTING)
    add_executable(scampi_ui_tests
        tests/ui_tests.cpp
        main_window.cpp
        main_window.hpp
        command_palette.cpp
        command_palette.hpp
        key_manager_dialog.cpp
        key_manager_dialog.hpp
        rdp_widget.cpp
        rdp_widget.hpp
        explorer_format.hpp
        explorer_rsync.cpp
        explorer_rsync.hpp
        explorer_sftp.cpp
        explorer_transfer.cpp
        explorer_ui.cpp
        explorer_widget.cpp
        explorer_widget.hpp
        sftp_dav_server.cpp
        sftp_dav_server.hpp
        tunnel_dialog.cpp
        tunnel_dialog.hpp
        connection_dialog.cpp
        connection_dialog.hpp
        connection_list.cpp
        connection_list.hpp
        bitwarden_dialog.cpp
        bitwarden_dialog.hpp
        passphrase_dialog.cpp
        passphrase_dialog.hpp
        xpipe_import_dialog.cpp
        xpipe_import_dialog.hpp
        toast.cpp
        toast.hpp
        dashboard.cpp
        dashboard.hpp
        terminal_widget.cpp
        terminal_widget.hpp
        terminal_tab.cpp
        terminal_tab.hpp
        terminal_schemes.cpp
        terminal_schemes.hpp
        terminal_scheme_dialog.cpp
        terminal_scheme_dialog.hpp
        crash_dialog.cpp
        crash_dialog.hpp
        crash_reporter.cpp
        crash_reporter.hpp
        flow_layout.cpp
        flow_layout.hpp
        rust_bridge.cpp
        rust_bridge.hpp
        theme.cpp
        theme.hpp
        resources.qrc)

    qt_add_resources(scampi_ui_tests "terminal_color_schemes"
        PREFIX "/resources/color-schemes"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/color-schemes"
        FILES ${COLOR_SCHEME_FILES})

    target_include_directories(scampi_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(scampi_ui_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    target_link_libraries(scampi_ui_tests PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Svg
        Qt6::Network
        Qt6::Test
        QCoro6::Core
        QCoro6::Test
        scampi_bridge
        ${CMAKE_DL_LIBS}
        Threads::Threads)
    if(UNIX AND NOT APPLE)
        target_link_libraries(scampi_ui_tests PRIVATE m ${DBUS_LIBRARIES})
    endif()
    add_dependencies(scampi_ui_tests scampi_rust_bridge)

    add_test(NAME scampi_ui_tests COMMAND scampi_ui_tests)
    set_tests_properties(scampi_ui_tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
