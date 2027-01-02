# Every tests/<module>/test_<name>.cpp becomes its own program and CTest entry
# called <module>.<name>. Add a file and it is picked up; no edit needed here.
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*/test_*.cpp)

foreach(source IN LISTS TEST_SOURCES)
  get_filename_component(stem ${source} NAME_WE)
  get_filename_component(directory ${source} DIRECTORY)
  get_filename_component(module ${directory} NAME)
  string(REGEX REPLACE "^test_" "" name ${stem})

  set(target test_${module}_${name})
  add_executable(${target} ${source})
  target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
  target_link_libraries(${target} PRIVATE tileforge_core)
  add_test(NAME ${module}.${name} COMMAND ${target})
  set_tests_properties(${module}.${name} PROPERTIES TIMEOUT 60)
endforeach()

add_test(NAME integration.cli
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/integration/check_cli.sh" "$<TARGET_FILE:tileforge>")
set_tests_properties(integration.cli PROPERTIES TIMEOUT 60)
