# Runs at install time: adds everything Dupes.exe needs to run on a computer
# without Qt or MSYS2, plus the licences of what was added.
# Set by CMakeLists.txt: mingw_bin, gui_dir, blake3_dir.

if(POLICY CMP0207)
  cmake_policy(SET CMP0207 NEW) # forward slashes in the dependency paths
endif()

set(app "${CMAKE_INSTALL_PREFIX}")
cmake_path(GET mingw_bin PARENT_PATH mingw)
cmake_path(GET mingw PARENT_PATH msys)

# ---- Qt ----

# windeployqt needs qmlimportscanner, which MSYS2 keeps in another folder.
set(ENV{PATH} "${mingw_bin};${mingw}/share/qt6/bin;$ENV{PATH}")
execute_process(
  COMMAND "${mingw_bin}/windeployqt6.exe" --release --qmldir "${gui_dir}"
    --no-patchqt --no-translations --no-compiler-runtime --no-opengl-sw
    --no-system-d3d-compiler --no-system-dxc-compiler
    --skip-plugin-types qmltooling,generic,networkinformation,tls,imageformats
    "${app}/Dupes.exe"
  OUTPUT_VARIABLE log ERROR_VARIABLE log RESULT_VARIABLE result)
if(result)
  message(FATAL_ERROR "windeployqt failed:\n${log}")
endif()

# Styles the app does not use. FluentWinUI3 itself builds on Fusion and Basic.
foreach(style Imagine Material Universal)
  file(GLOB unused "${app}/Qt6QuickControls2${style}*.dll")
  file(REMOVE_RECURSE ${unused} "${app}/qml/QtQuick/Controls/${style}")
endforeach()

# MSYS2's Qt looks for these in share/qt6 unless told otherwise.
file(WRITE "${app}/qt.conf" "[Paths]\nPrefix = .\nPlugins = .\nQmlImports = qml\n")

# ---- other DLLs ----

file(GLOB_RECURSE libraries "${app}/*.dll")
file(GET_RUNTIME_DEPENDENCIES
  EXECUTABLES "${app}/Dupes.exe"
  LIBRARIES ${libraries}
  DIRECTORIES "${mingw_bin}"
  RESOLVED_DEPENDENCIES_VAR found
  UNRESOLVED_DEPENDENCIES_VAR missing
  CONFLICTING_DEPENDENCIES_PREFIX conflict
  PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
  POST_EXCLUDE_REGEXES "[/\\\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\\\]")
if(missing)
  message(FATAL_ERROR "DLLs not found: ${missing}")
endif()
# A plugin's Qt DLLs are found both in the app's folder and in MSYS2's.
foreach(name IN LISTS conflict_FILENAMES)
  list(APPEND found ${conflict_${name}})
endforeach()
foreach(dll IN LISTS found)
  cmake_path(GET dll FILENAME name)
  if(NOT EXISTS "${app}/${name}")
    if(NOT EXISTS "${mingw_bin}/${name}")
      message(FATAL_ERROR "Refusing to ship ${dll}: it is not from MSYS2.")
    endif()
    file(COPY "${mingw_bin}/${name}" DESTINATION "${app}")
  endif()
endforeach()

# ---- licences ----

# Ask pacman which package each DLL belongs to, so that none is forgotten.
file(GLOB dlls RELATIVE "${app}" "${app}/*.dll")
cmake_path(GET mingw FILENAME prefix) # pacman knows it as /ucrt64
list(TRANSFORM dlls PREPEND "/${prefix}/bin/")
execute_process(COMMAND "${msys}/usr/bin/pacman.exe" -Qqo ${dlls}
  OUTPUT_VARIABLE packages OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(REGEX REPLACE "[\r\n]+" ";" packages "${packages}")
list(REMOVE_DUPLICATES packages)
list(SORT packages)

set(list "Dupes includes the following components, each under its own licence. The\n")
string(APPEND list "licence texts are in this folder. All DLLs are unmodified builds from MSYS2\n")
string(APPEND list "(https://www.msys2.org) and can be replaced with compatible versions.\n")
string(APPEND list "Source code: https://packages.msys2.org/base/ and the sites listed here.\n\n")
string(APPEND list "BLAKE3 1.8.9 - https://github.com/BLAKE3-team/BLAKE3\n")
execute_process(COMMAND "${msys}/usr/bin/pacman.exe" -Qi ${packages}
  OUTPUT_VARIABLE all_info COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${msys}/usr/bin/pacman.exe" -Ql ${packages} # "package path" lines
  OUTPUT_VARIABLE all_files COMMAND_ERROR_IS_FATAL ANY)
foreach(package IN LISTS packages)
  string(REGEX REPLACE "([+.])" "\\\\\\1" pattern "${package}")
  if(NOT all_info MATCHES "Name +: ${pattern}\r?\nVersion +: ([^\r\n]+)")
    message(FATAL_ERROR "pacman gave no version for ${package}.")
  endif()
  set(version "${CMAKE_MATCH_1}")
  string(FIND "${all_info}" "${CMAKE_MATCH_0}" start)
  string(SUBSTRING "${all_info}" ${start} -1 info)
  string(REGEX MATCH "URL +: ([^\r\n]+)" _ "${info}")
  set(url "${CMAKE_MATCH_1}")
  string(REPLACE "mingw-w64-ucrt-x86_64-" "" name "${package}")
  string(APPEND list "${name} ${version} - ${url}\n")

  string(REGEX MATCHALL "${pattern} /${prefix}/share/(licenses|icu)/[^\r\n]*[^\r\n/]" files
    "${all_files}")
  set(copied FALSE)
  foreach(path IN LISTS files)
    string(REPLACE "${package} " "" path "${path}")
    cmake_path(GET path FILENAME file)
    if(IS_DIRECTORY "${msys}${path}" OR (path MATCHES "/icu/" AND NOT file STREQUAL "LICENSE"))
      continue()
    endif()
    file(COPY "${msys}${path}" DESTINATION "${app}/licenses/${name}")
    set(copied TRUE)
  endforeach()
  if(NOT copied)
    message(FATAL_ERROR "No licence text found for ${package}.")
  endif()
endforeach()
file(WRITE "${app}/licenses/THIRD-PARTY.txt" "${list}")
file(COPY "${blake3_dir}/LICENSE_A2" "${blake3_dir}/LICENSE_A2LLVM" "${blake3_dir}/LICENSE_CC0"
  DESTINATION "${app}/licenses/blake3")
