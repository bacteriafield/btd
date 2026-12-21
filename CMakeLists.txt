cmake_minimum_required(VERSION 3.28)
project(btd VERSION 1.0.1 DESCRIPTION "Better Than DNF, an RPM helper" LANGUAGES C CXX)

include(GNUInstallDirs)
include(CTest) # defines BUILD_TESTING

# What `btd --version` prints; packages pass the version they build.
set(BTD_VERSION "${PROJECT_VERSION}" CACHE STRING "Version btd reports")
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

# Where btd looks for the libdnf5 module.
set(BTD_LIBDIR "${CMAKE_INSTALL_FULL_LIBDIR}/btd")

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(CURL REQUIRED) # only its header: libcurl is loaded when used
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(LIBDNF5 REQUIRED IMPORTED_TARGET libdnf5>=5.4)

# Everything but main(), so the tests can load it too.
add_library(btdcore OBJECT
  # The commands: parsing them, and the ones btd answers or runs itself.
  btd/cli/cli.c
  btd/cli/install.c
  btd/cli/queries.c
  btd/cli/search.c
  btd/cli/transact.c
  # The Copr API.
  btd/copr/copr.c
  # Translations, btd's own and dnf5's.
  btd/i18n/i18n.c
  # Numbered results and the answers picking them.
  btd/menu/menu.c
  # Printing packages, transactions and their progress like dnf5.
  btd/output/output.c
  btd/output/plan.c
  btd/output/progress.c
  # The installed packages, from the rpmdb.
  btd/rpmdb/rpmdb.c
  # Running dnf5, and btd itself as root.
  btd/run/run.c
  # Queries on dnf5's data: its configuration, caches, versions and the
  # dependency graph autoremove and leaves walk.
  btd/sack/deps.c
  btd/sack/dnfconf.c
  btd/sack/evr.c
  btd/sack/sack.c
  # config.json and the flags that override it.
  btd/settings/settings.c
  # Reading dnf5's .solv cache files.
  btd/solv/solv.c
  # Generic code in lib/, nothing btd-specific: allocation, arrays, strings
  # and maps; SHA-256; reading tables from an SQLite file.
  lib/util/util.c
  lib/sha256/sha256.c
  lib/sqlite/sqlite.c
)
target_compile_options(btdcore PRIVATE -Wconversion)
target_compile_definitions(btdcore PRIVATE
  BTD_VERSION="${BTD_VERSION}"
  BTD_LIBDIR="${BTD_LIBDIR}"
  LOCALEDIR="${CMAKE_INSTALL_FULL_LOCALEDIR}"
)
target_include_directories(btdcore PUBLIC includes PRIVATE ${CURL_INCLUDE_DIRS})
target_link_libraries(btdcore PUBLIC Threads::Threads PkgConfig::JSONC ${CMAKE_DL_LIBS})
set_target_properties(btdcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(btd btd/main.c)
target_link_libraries(btd PRIVATE btdcore)
install(TARGETS btd)

# libdnf5 behind a C interface, loaded only for transactions.
add_library(btd-dnf MODULE lib/bridge/bridge.cpp)
target_include_directories(btd-dnf PRIVATE includes)
target_link_libraries(btd-dnf PRIVATE PkgConfig::LIBDNF5)
set_target_properties(btd-dnf PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
install(TARGETS btd-dnf DESTINATION ${CMAKE_INSTALL_LIBDIR}/btd)

# Translations: po/<lang>.po becomes <localedir>/<lang>/LC_MESSAGES/btd.mo.
find_program(MSGFMT msgfmt REQUIRED)
file(GLOB po_files CONFIGURE_DEPENDS po/*.po)
foreach(po IN LISTS po_files)
  cmake_path(GET po STEM lang)
  set(mo ${CMAKE_BINARY_DIR}/locale/${lang}/LC_MESSAGES/btd.mo)
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/locale/${lang}/LC_MESSAGES)
  add_custom_command(OUTPUT ${mo} COMMAND ${MSGFMT} -c -o ${mo} ${po} DEPENDS ${po} VERBATIM)
  list(APPEND mo_files ${mo})
endforeach()
add_custom_target(translations ALL DEPENDS ${mo_files})
install(DIRECTORY ${CMAKE_BINARY_DIR}/locale/ DESTINATION ${CMAKE_INSTALL_LOCALEDIR})

# `cmake --build build --target pot` collects the messages into po/btd.pot.
find_program(XGETTEXT xgettext)
if(XGETTEXT)
  add_custom_target(pot
    COMMAND ${XGETTEXT} --from-code=UTF-8 --add-comments=TRANSLATORS --keyword=_ --keyword=N_
      --package-name=btd --sort-output --no-wrap -o po/btd.pot $<TARGET_PROPERTY:btdcore,SOURCES>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR} COMMAND_EXPAND_LISTS VERBATIM)
endif()

# The modules plus the tests' own entry points as a shared library, which the
# Python tests load. `ctest` runs them all through uv.
if(BUILD_TESTING)
  add_library(btdtest SHARED
    tests/native/cli.c
    tests/native/deps.c
    tests/native/dnfconf.c
    tests/native/rpmdb.c
    tests/native/solv.c
    tests/native/util.c
  )
  target_link_libraries(btdtest PRIVATE btdcore)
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
