# minizip-ng upstream installs as package "minizip" with target MINIZIP::minizip,
# but Snow Shot expects package "minizip-ng" / MINIZIP::minizip-ng (vcpkg naming).
if(NOT TARGET MINIZIP::minizip-ng)
  if(NOT TARGET MINIZIP::minizip)
    find_package(minizip REQUIRED CONFIG)
  endif()
  add_library(MINIZIP::minizip-ng INTERFACE IMPORTED)
  target_link_libraries(MINIZIP::minizip-ng INTERFACE MINIZIP::minizip)
endif()
set(minizip-ng_FOUND TRUE)
set(minizip-ng_VERSION "4.0.7")
