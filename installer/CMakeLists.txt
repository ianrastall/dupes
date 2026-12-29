# Builds the Windows installer:
#   cmake --build --preset gui-release --target installer
if(NOT MINGW)
  message(STATUS "No installer target: it is only set up for the MSYS2 build of Qt.")
  return()
endif()

cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH mingw_bin)
install(PROGRAMS $<TARGET_FILE:dupes_gui> DESTINATION . RENAME Dupes.exe COMPONENT app)
install(CODE "
  set(mingw_bin \"${mingw_bin}\")
  set(gui_dir \"${PROJECT_SOURCE_DIR}/gui\")
  set(blake3_dir \"${PROJECT_SOURCE_DIR}/third_party/blake3\")
" COMPONENT app)
install(SCRIPT stage.cmake COMPONENT app)

find_program(ISCC ISCC DOC "Inno Setup 6 command-line compiler" PATHS
  "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6" "$ENV{ProgramFiles\(x86\)}/Inno Setup 6")
if(NOT ISCC)
  message(STATUS "No installer target: Inno Setup 6 was not found.")
  return()
endif()

# Inno Setup cannot read paths over 260 characters, and Qt's own files need up
# to 110 of them, so do not stage in a deeply nested build folder.
set(stage "${CMAKE_CURRENT_BINARY_DIR}/stage")
string(LENGTH "${stage}" length)
if(length GREATER 140)
  cmake_path(SET stage NORMALIZE "$ENV{TEMP}/dupes-installer-stage")
endif()
add_custom_target(installer
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${stage}"
  COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" --prefix "${stage}" --component app
  COMMAND ${ISCC} /Qp "/DAppVersion=${PROJECT_VERSION}" "/DStageDir=${stage}"
          "/O${CMAKE_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/dupes.iss"
  DEPENDS dupes_gui
  VERBATIM USES_TERMINAL)
