# Debian Qt6 ships Qt6::GuiPrivate inside the Qt6Gui package; it does not emit
# a standalone Qt6GuiPrivateConfig.cmake. Bridge the package name used by
# Snow Shot's snow_find_qt_private() to the real Qt6Gui config.
if(NOT TARGET Qt6::GuiPrivate)
  if(NOT TARGET Qt6::Gui)
    find_package(Qt6Gui REQUIRED CONFIG)
  endif()
endif()
set(Qt6GuiPrivate_VERSION "${Qt6Gui_VERSION}")
if(NOT Qt6GuiPrivate_VERSION)
  set(Qt6GuiPrivate_VERSION "${Qt6_VERSION}")
endif()
set(Qt6GuiPrivate_FOUND TRUE)
