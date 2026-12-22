# btd's translations: the catalogs it is installed with, and the template
# translators start from. Included by the top-level CMakeLists.txt after the
# btdcore target, whose sources are where the messages are collected from.
#
#   cmake --build build                 # compiles every po/<lang>.po
#   cmake --build build --target pot    # collects the messages into po/btd.pot

# Every po/<lang>.po becomes <build>/locale/<lang>/LC_MESSAGES/btd.mo, the
# layout gettext looks for under the locale directory. msgfmt -c also checks
# that each translation keeps the format directives (%s, %zu...) of its
# message, so a broken one fails the build instead of crashing btd.
find_program(MSGFMT msgfmt REQUIRED)
file(GLOB po_files CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/po/*.po)
foreach(po IN LISTS po_files)
  cmake_path(GET po STEM lang)
  set(mo ${CMAKE_BINARY_DIR}/locale/${lang}/LC_MESSAGES/btd.mo)
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/locale/${lang}/LC_MESSAGES)
  add_custom_command(OUTPUT ${mo} COMMAND ${MSGFMT} -c -o ${mo} ${po} DEPENDS ${po} VERBATIM)
  list(APPEND mo_files ${mo})
endforeach()

# Built with everything else, and installed to <prefix>/share/locale.
add_custom_target(translations ALL DEPENDS ${mo_files})
install(DIRECTORY ${CMAKE_BINARY_DIR}/locale/ DESTINATION ${CMAKE_INSTALL_LOCALEDIR})

# The pot target rewrites po/btd.pot from the strings btd's sources mark with
# _() and N_(). TRANSLATORS: comments above a message go along with it.
# Afterwards, `msgmerge -U po/<lang>.po po/btd.pot` brings each language up to
# date. Optional: without xgettext there is just no pot target.
find_program(XGETTEXT xgettext)
if(XGETTEXT)
  add_custom_target(pot
    COMMAND ${XGETTEXT} --from-code=UTF-8 --add-comments=TRANSLATORS --keyword=_ --keyword=N_
      --package-name=btd --sort-by-file --no-wrap -o po/btd.pot $<TARGET_PROPERTY:btdcore,SOURCES>
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} COMMAND_EXPAND_LISTS VERBATIM)
endif()
