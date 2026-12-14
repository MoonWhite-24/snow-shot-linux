cmake_minimum_required(VERSION 3.20)
project(snowshot_gestures LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GNUInstallDirs)
find_package(Qt6 REQUIRED COMPONENTS Core DBus Widgets)
find_package(KWin REQUIRED)
add_library(snowshot_gestures MODULE snowshot_gestures.cpp)
set_target_properties(snowshot_gestures PROPERTIES PREFIX "" OUTPUT_NAME "snowshot_gestures")
target_link_libraries(snowshot_gestures PRIVATE Qt6::Core Qt6::DBus KWin::kwin)
# KWin discovers binary plugins below <Qt plugin dir>/kwin/plugins. GNUInstallDirs
# yields the distro's multiarch libdir when configured with -DCMAKE_INSTALL_PREFIX=/usr.
install(TARGETS snowshot_gestures LIBRARY DESTINATION
    "${CMAKE_INSTALL_LIBDIR}/qt6/plugins/kwin/plugins")
