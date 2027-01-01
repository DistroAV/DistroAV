# A module for the integration tests only: it lets them use the plugin's dialogs over obs-websocket.
# Built with -DENABLE_UI_TEST_DRIVER=ON, and never installed or packaged. See ../README.md.

add_library(distroav-ui-driver MODULE ui-driver.cpp)
target_include_directories(distroav-ui-driver PRIVATE "${CMAKE_SOURCE_DIR}/src/obs-support")
target_link_libraries(distroav-ui-driver PRIVATE OBS::libobs Qt6::Core Qt6::Widgets)
target_compile_options(
  distroav-ui-driver
  PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
)
set_target_properties(
  distroav-ui-driver
  PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ui_driver/$<CONFIG>"
)
if(APPLE)
  set_target_properties(
    distroav-ui-driver
    PROPERTIES
      BUNDLE TRUE
      BUNDLE_EXTENSION plugin
      XCODE_ATTRIBUTE_PRODUCT_NAME distroav-ui-driver
      XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER org.distroav.ui-test-driver
      XCODE_ATTRIBUTE_GENERATE_INFOPLIST_FILE YES
      XCODE_ATTRIBUTE_INFOPLIST_FILE ""
  )
endif()
