find_package(Qt6 6.8 REQUIRED COMPONENTS Core Quick QuickControls2 Test)
qt_standard_project_setup(REQUIRES 6.8)

# The view models need only Qt Core, so they can be tested without a window.
qt_add_library(dupes_viewmodels STATIC
  viewmodels/duplicates_model.cpp viewmodels/duplicates_model.hpp
  viewmodels/reveal.hpp viewmodels/reveal_win32.cpp
  viewmodels/scan_view_model.cpp viewmodels/scan_view_model.hpp
  viewmodels/text.hpp)
target_include_directories(dupes_viewmodels PUBLIC viewmodels)
target_link_libraries(dupes_viewmodels PUBLIC dupe_engine Qt6::Core
  PRIVATE $<BUILD_INTERFACE:dupe_warnings> ole32 shell32)
qt_extract_metatypes(dupes_viewmodels) # for qml_types.hpp

qt_add_executable(dupes_gui WIN32 main.cpp)
qt_add_qml_module(dupes_gui URI Dupes
  QML_FILES Main.qml ResultRow.qml
  SOURCES qml_types.hpp)
target_include_directories(dupes_gui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dupes_gui PRIVATE
  dupes_viewmodels Qt6::Quick Qt6::QuickControls2 dupe_warnings)
if(MINGW)
  target_link_options(dupes_gui PRIVATE $<$<CONFIG:Release>:-s>) # no symbol table
endif()

# Starts the app with the preset's PATH, so that it finds the right Qt DLLs.
add_custom_target(run COMMAND dupes_gui USES_TERMINAL)

if(BUILD_TESTING)
  qt_add_executable(test_viewmodels ${PROJECT_SOURCE_DIR}/tests/test_viewmodels.cpp)
  target_link_libraries(test_viewmodels PRIVATE dupes_viewmodels Qt6::Test dupe_warnings)
  add_test(NAME viewmodels COMMAND test_viewmodels)
  set_tests_properties(viewmodels PROPERTIES ENVIRONMENT_MODIFICATION "${dupe_test_path}")
endif()
