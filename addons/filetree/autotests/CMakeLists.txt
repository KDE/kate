include(ECMMarkAsTest)

add_executable(filetree_model_test "")
target_include_directories(filetree_model_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)

find_package(Qt6Test ${QT_MIN_VERSION} QUIET REQUIRED)
target_link_libraries(
  filetree_model_test
  PRIVATE
    kateprivate
    KF6::I18n
    KF6::TextEditor
    Qt::Test
    $<TARGET_OBJECTS:katefiletreeplugin>
)

target_sources(
  filetree_model_test
  PRIVATE
    filetree_model_test.cpp
    document_dummy.cpp
)

if(ENABLE_PCH)
    # plugin objects were compiled with katepch, MSVC needs its PCH object
    target_link_libraries(filetree_model_test PRIVATE katepch)
    target_precompile_headers(filetree_model_test REUSE_FROM katepch_tests)
endif()

add_test(NAME kateapp-filetree_model_test COMMAND filetree_model_test ${OFFSCREEN_QPA})
ecm_mark_as_test(filetree_model_test)

kate_add_app_test(FileTreePluginTest
  SOURCES FileTreePluginTest.cpp
  PLUGINS katefiletreeplugin
  LIBRARIES KF6::ConfigCore KF6::TextEditor
)
