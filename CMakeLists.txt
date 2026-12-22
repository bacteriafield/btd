cmake_minimum_required(VERSION 3.28)
project(btd VERSION 1.0.1 DESCRIPTION "Better Than DNF, an RPM helper" LANGUAGES C)

include(GNUInstallDirs)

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
add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
if(BTD_SANITIZE)
  add_compile_options(-fsanitize=${BTD_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${BTD_SANITIZE})
endif()

find_package(Threads REQUIRED)

# Everything but main(), so the tests can load it too.
add_library(btdcore OBJECT
  src/util.c
)
target_compile_options(btdcore PRIVATE -Wconversion)
target_include_directories(btdcore PUBLIC src)
target_link_libraries(btdcore PUBLIC Threads::Threads)
set_target_properties(btdcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(btd src/main.c)
target_link_libraries(btd PRIVATE btdcore)
target_compile_definitions(btd PRIVATE BTD_VERSION="${BTD_VERSION}")
install(TARGETS btd)

# `cmake --build build --target format` rewrites the sources in the style of
# .clang-format; format-check only reports what it would change.
find_program(CLANG_FORMAT clang-format)
if(CLANG_FORMAT)
  file(GLOB format_sources CONFIGURE_DEPENDS src/*.[ch] src/*.cpp)
  add_custom_target(format COMMAND ${CLANG_FORMAT} -i ${format_sources} VERBATIM)
  add_custom_target(format-check COMMAND ${CLANG_FORMAT} --dry-run -Werror ${format_sources} VERBATIM)
endif()
