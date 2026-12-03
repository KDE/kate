include(ECMMarkAsTest)

add_executable(gitdecorations_test "")
target_include_directories(gitdecorations_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)

find_package(Qt6Test ${QT_MIN_VERSION} QUIET REQUIRED)
target_link_libraries(
  gitdecorations_test
  PRIVATE
    KF6::TextEditor
    kateprivate
    Qt::Test
    $<TARGET_OBJECTS:gitdecorationsplugin>
)

target_sources(
  gitdecorations_test
  PRIVATE
    gitannotationmodeltest.cpp
)

if(ENABLE_PCH)
    # plugin objects were compiled with katepch, MSVC needs its PCH object
    target_link_libraries(gitdecorations_test PRIVATE katepch)
    target_precompile_headers(gitdecorations_test REUSE_FROM katepch_tests)
endif()

add_test(NAME plugin-gitdecorations_test COMMAND gitdecorations_test ${OFFSCREEN_QPA})
ecm_mark_as_test(gitdecorations_test)
