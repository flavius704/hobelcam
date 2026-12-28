# SPDX-License-Identifier: EUPL-1.2
# Installs the BUILD into a FOLDER and looks whether a desktop would find everything.
cmake_minimum_required(VERSION 3.25)

function(run)
  execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "${ARGV}: ${output}")
  endif()
endfunction()

file(REMOVE_RECURSE "${FOLDER}")
unset(ENV{DESTDIR})
run(${CMAKE_COMMAND} --install "${BUILD}" --prefix "${FOLDER}")

set(share "${FOLDER}/share")
set(expected bin/hobel bin/hobelcam share/applications/hobelcam.desktop share/mime/packages/hobelcam.xml
    share/icons/hicolor/scalable/apps/hobelcam.svg
    share/icons/hicolor/scalable/mimetypes/application-x-hobelcam.svg)
foreach(size IN ITEMS 16 24 32 48 64 128 256 512)
  list(APPEND expected share/icons/hicolor/${size}x${size}/apps/hobelcam.png
      share/icons/hicolor/${size}x${size}/mimetypes/application-x-hobelcam.png)
endforeach()
foreach(file IN LISTS expected)
  if(NOT EXISTS "${FOLDER}/${file}")
    message(FATAL_ERROR "${file} is not installed")
  endif()
endforeach()

# The names that tie the three together.
file(READ "${share}/applications/hobelcam.desktop" entry)
file(READ "${share}/mime/packages/hobelcam.xml" type)
if(NOT entry MATCHES "\nExec=hobelcam %F\n" OR NOT entry MATCHES "\nIcon=hobelcam\n"
   OR NOT entry MATCHES "\nMimeType=application/x-hobelcam;\n")
  message(FATAL_ERROR "hobelcam.desktop names something else")
endif()
if(NOT type MATCHES "type=\"application/x-hobelcam\"" OR NOT type MATCHES "pattern=\"\\*\\.hbl\"")
  message(FATAL_ERROR "hobelcam.xml names something else")
endif()

find_program(check desktop-file-validate)
if(check)
  run(${check} "${share}/applications/hobelcam.desktop")
endif()
find_program(update update-mime-database)
if(update)
  run(${update} "${share}/mime")
  file(READ "${share}/mime/globs2" globs)
  if(NOT globs MATCHES ":application/x-hobelcam:\\*\\.hbl")
    message(FATAL_ERROR ".hbl is no known type after installing")
  endif()
endif()

# A project that the installed program writes begins as the type describes it, so that a file with
# another ending is still recognised.
run("${FOLDER}/bin/hobel" project new "${FOLDER}/some project.hbl")
file(READ "${FOLDER}/some project.hbl" magic LIMIT 4 HEX)
file(READ "${FOLDER}/some project.hbl" name OFFSET 30 LIMIT 31 HEX)
string(HEX "mimetypeapplication/x-hobelcam" wanted)
string(FIND "${name}" "${wanted}" place)
if(NOT magic STREQUAL "504b0304" OR NOT place EQUAL 0)
  message(FATAL_ERROR "A new project does not begin as hobelcam.xml says: ${magic} ${name}")
endif()
