cmake_minimum_required(VERSION 3.28)
project(btd VERSION 1.0.3 DESCRIPTION "Better Than DNF, An RPM package manager for Fedora" LANGUAGES C CXX)

include(GNUInstallDirs)
include(CTest) # defines BUILD_TESTING

# What `btd --version` prints: the project's version, unless packages pass
# the one they build (-DBTD_VERSION=1.2.3). The cache holds only what was
# passed: caching PROJECT_VERSION itself would keep a build directory at the
# version it was first configured with, through every later bump.
set(BTD_VERSION "" CACHE STRING "Version btd reports; empty for the project's version")
if(NOT BTD_VERSION)
  set(BTD_VERSION "${PROJECT_VERSION}")
endif()
set(BTD_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined or thread")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20) # for the libdnf5 module, the only part that is not C
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_definitions(_GNU_SOURCE)
add_compile_options(-Wall -Wextra $<$<COMPILE_LANGUAGE:C>:-Wshadow>)
if(BTD_SANITIZE)
  add_compile_options(-fsanitize=${BTD_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${BTD_SANITIZE})
endif()

# Where btd looks for its modules.
set(BTD_LIBDIR "${CMAKE_INSTALL_FULL_LIBDIR}/btd")

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(LIBSOLV REQUIRED IMPORTED_TARGET libsolv>=0.7.30)
pkg_check_modules(LIBDNF5 REQUIRED IMPORTED_TARGET libdnf5>=5.4)

# Reading what the system has: shared by btd and libbtd.
add_library(btddata OBJECT
  # The installed packages, from the rpmdb.
  btd/rpmdb/rpmdb.c
  # Queries on dnf5's data: its configuration, caches, versions and the
  # dependency graph autoremove and leaves walk.
  btd/sack/deps.c
  btd/sack/dnfconf.c
  btd/sack/evr.c
  btd/sack/sack.c
  # Reading dnf5's .solv cache files.
  btd/solv/solv.c
  # Generic code in lib/, nothing btd-specific: allocation, arrays, strings
  # and maps; SHA-256; reading tables from an SQLite file.
  lib/util/util.c
  lib/sha256/sha256.c
  lib/sqlite/sqlite.c
)
target_compile_options(btddata PRIVATE -Wconversion)
target_link_libraries(btddata PUBLIC Threads::Threads)
set_target_properties(btddata PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Everything else but main(), so the tests can load it too.
add_library(btdcore OBJECT
  # The commands: parsing them, and the ones btd answers or runs itself.
  btd/cli/cli.c
  btd/cli/install.c
  btd/cli/preview.c
  btd/cli/queries.c
  btd/cli/search.c
  btd/cli/transact.c
  # Translations, btd's own and dnf5's.
  btd/i18n/i18n.c
  # Numbered results and the answers picking them.
  btd/menu/menu.c
  # Printing packages, transactions and their progress like dnf5.
  btd/output/output.c
  btd/output/plan.c
  btd/output/progress.c
  # Running dnf5, and btd itself as root; loading the modules.
  btd/run/run.c
  # config.json and the flags that override it.
  btd/settings/settings.c
)
target_compile_options(btdcore PRIVATE -Wconversion)
target_compile_definitions(btdcore PRIVATE
  BTD_VERSION="${BTD_VERSION}"
  BTD_LIBDIR="${BTD_LIBDIR}"
  LOCALEDIR="${CMAKE_INSTALL_FULL_LOCALEDIR}"
)
target_link_libraries(btdcore PUBLIC Threads::Threads PkgConfig::JSONC ${CMAKE_DL_LIBS})
set_target_properties(btdcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(btd btd/main.c)
target_link_libraries(btd PRIVATE btdcore btddata)
install(TARGETS btd)

# libdnf5 behind a C interface, loaded only for transactions.
add_library(btd-dnf MODULE lib/bridge/bridge.cpp)
target_link_libraries(btd-dnf PRIVATE PkgConfig::LIBDNF5)
set_target_properties(btd-dnf PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
install(TARGETS btd-dnf DESTINATION ${CMAKE_INSTALL_LIBDIR}/btd)

# Planning transactions with libsolv, loaded only for that too.
set(LIBBTD_SOURCES
  lib/libbtd/installed.c
  lib/libbtd/planner.c
  lib/libbtd/universe.c
)
add_library(libbtd MODULE ${LIBBTD_SOURCES})
target_compile_options(libbtd PRIVATE -Wconversion)
target_link_libraries(libbtd PRIVATE btddata PkgConfig::LIBSOLV)
target_link_options(libbtd PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/lib/libbtd/libbtd.sym)
set_target_properties(libbtd PROPERTIES PREFIX "" LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/lib/libbtd/libbtd.sym)
install(TARGETS libbtd DESTINATION ${CMAKE_INSTALL_LIBDIR}/btd)

# Translations: compiling po/ into catalogs, and collecting the messages into
# po/btd.pot (cmake/Translations.cmake).
list(APPEND CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR}/cmake)
include(Translations)

# The modules plus the tests' own entry points as a shared library, which the
# Python tests load. `ctest` runs them all through uv.
if(BUILD_TESTING)
  add_library(btdtest SHARED
    tests/native/cli.c
    tests/native/deps.c
    tests/native/dnfconf.c
    tests/native/libbtd.c
    tests/native/rpmdb.c
    tests/native/solv.c
    tests/native/util.c
    ${LIBBTD_SOURCES}
  )
  target_link_libraries(btdtest PRIVATE btdcore btddata PkgConfig::LIBSOLV)
  find_program(UV uv)
  if(UV)
    add_test(NAME pytest COMMAND ${UV} run pytest WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    set_tests_properties(pytest PROPERTIES ENVIRONMENT BTD_BUILD_DIR=${CMAKE_BINARY_DIR})
  endif()
endif()

# `cmake --build build --target format` rewrites the sources in the style of
# .clang-format; format-check only reports what it would change.
find_program(CLANG_FORMAT clang-format)
if(CLANG_FORMAT)
  file(GLOB_RECURSE format_sources CONFIGURE_DEPENDS btd/*.c lib/*.c lib/*.cpp includes/*.h tests/native/*.[ch])
  add_custom_target(format COMMAND ${CLANG_FORMAT} -i ${format_sources} VERBATIM)
  add_custom_target(format-check COMMAND ${CLANG_FORMAT} --dry-run -Werror ${format_sources} VERBATIM)
endif()
