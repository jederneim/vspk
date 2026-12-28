# SPDX-License-Identifier: BSL-1.0

# All that needs neither coreaudiod nor a broker, for the unit tests.
add_library(vspk-driver-core STATIC device.c io.c properties.c)
set_target_properties(vspk-driver-core PROPERTIES C_VISIBILITY_PRESET hidden)
target_include_directories(vspk-driver-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vspk-driver-core PUBLIC vspk-protocol
  "-framework CoreAudio" "-framework CoreFoundation")

set(icon "${PROJECT_SOURCE_DIR}/design/icons/VirtualSpeakers.icns")
set_source_files_properties("${icon}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
add_library(vspk-driver MODULE driver.c "${icon}")
set_target_properties(vspk-driver PROPERTIES
  OUTPUT_NAME VirtualSpeakers
  BUNDLE ON
  BUNDLE_EXTENSION driver
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
  # The signature covers Info.plist and the icon, so a changed one needs a new link and signature.
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in;${icon}"
  C_VISIBILITY_PRESET hidden)
target_link_libraries(vspk-driver PRIVATE vspk-driver-core)
vspk_sign(vspk-driver "${VSPK_BASE_ID}.driver")

add_executable(driver-load-test load_test.c)
target_link_libraries(driver-load-test PRIVATE "-framework CoreAudio" "-framework CoreFoundation")
add_test(NAME driver.load COMMAND driver-load-test "$<TARGET_BUNDLE_DIR:vspk-driver>")

add_subdirectory(tests)
