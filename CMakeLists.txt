cmake_minimum_required(VERSION 3.28)

project(Scampi VERSION 0.1.0 LANGUAGES CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Svg Network)
if(BUILD_TESTING)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
endif()
find_package(Threads REQUIRED)
qt_standard_project_setup()

# QCoro: the system package when present, otherwise built from source as a
# static library with only the Core and Test modules.
include(FetchContent)
set(QCORO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QCORO_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QTDBUS OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QTNETWORK OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QTWEBSOCKETS OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QTQUICK OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QML OFF CACHE BOOL "" FORCE)
set(QCORO_WITH_QTTEST ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
FetchContent_Declare(QCoro6
    GIT_REPOSITORY https://github.com/qcoro/qcoro.git
    GIT_TAG v0.13.0
    GIT_SHALLOW TRUE
    # 3.28+: with a source build, keep QCoro's headers/libraries out of our
    # install tree; the static link is enough. The system package is used as is.
    EXCLUDE_FROM_ALL
    FIND_PACKAGE_ARGS 0.13 COMPONENTS Core Test)
FetchContent_MakeAvailable(QCoro6)
qcoro_enable_coroutines()

if(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DBUS REQUIRED dbus-1)
endif()

add_subdirectory(apps/desktop)
