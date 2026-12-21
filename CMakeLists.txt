cmake_minimum_required(VERSION 3.28)
project(btd VERSION 1.0.1 DESCRIPTION "Better Than DNF, an RPM helper" LANGUAGES C)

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
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_definitions(_GNU_SOURCE)
add_compile_options(-Wall -Wextra -Wshadow)
if(BTD_SANITIZE)
  add_compile_options(-fsanitize=${BTD_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${BTD_SANITIZE})
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(CURL REQUIRED) # only its header: libcurl is loaded when used
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)

# Everything but main(), so the tests can load it too.
add_library(btdcore OBJECT
  src/cli.c
  src/copr.c
  src/deps.c
  src/dnfconf.c
  src/evr.c
  src/i18n.c
  src/install.c
  src/menu.c
  src/output.c
  src/queries.c
  src/rpmdb.c
  src/run.c
  src/sack.c
  src/search.c
  src/settings.c
  src/sha256.c
  src/solv.c
  src/sqlite.c
  src/util.c
)
target_compile_options(btdcore PRIVATE -Wconversion)
target_compile_definitions(btdcore PRIVATE
  BTD_VERSION="${BTD_VERSION}"
  LOCALEDIR="${CMAKE_INSTALL_FULL_LOCALEDIR}"
)
target_include_directories(btdcore PUBLIC src PRIVATE ${CURL_INCLUDE_DIRS})
target_link_libraries(btdcore PUBLIC Threads::Threads PkgConfig::JSONC ${CMAKE_DL_LIBS})
set_target_properties(btdcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(btd src/main.c)
target_link_libraries(btd PRIVATE btdcore)
install(TARGETS btd)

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
  file(GLOB format_sources CONFIGURE_DEPENDS src/*.[ch] src/*.cpp tests/native/*.[ch])
  add_custom_target(format COMMAND ${CLANG_FORMAT} -i ${format_sources} VERBATIM)
  add_custom_target(format-check COMMAND ${CLANG_FORMAT} --dry-run -Werror ${format_sources} VERBATIM)
endif()
