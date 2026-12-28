# SPDX-License-Identifier: BSL-1.0

# The app's bundle. Until there is an app (docs/ROADMAP.md, M10) it only holds vspk, which is also its main
# executable and therefore signed together with it, under its own identifier.
set(VSPK_APP_DIR "${CMAKE_CURRENT_BINARY_DIR}/Virtual Speakers.app")
configure_file(Info.plist.in Info.plist)
# What the daemon looks for (daemon/src/rendering.cpp).
set(VSPK_HRTFS "${CMAKE_SOURCE_DIR}/dsp/data/KU100.vhrtf")
add_custom_command(OUTPUT app.stamp
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${VSPK_APP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VSPK_APP_DIR}/Contents/MacOS"
  COMMAND ${CMAKE_COMMAND} -E copy Info.plist "${VSPK_APP_DIR}/Contents/Info.plist"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:vspk-cli>" "${VSPK_APP_DIR}/Contents/MacOS/vspk"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VSPK_APP_DIR}/Contents/Resources/hrtf"
  COMMAND ${CMAKE_COMMAND} -E copy ${VSPK_HRTFS} "${VSPK_APP_DIR}/Contents/Resources/hrtf"
  COMMAND /usr/bin/codesign --force --sign - --options runtime --timestamp=none
    --identifier "${VSPK_BASE_ID}.cli" "${VSPK_APP_DIR}"
  COMMAND ${CMAKE_COMMAND} -E touch app.stamp
  DEPENDS vspk-cli ${VSPK_HRTFS} "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
  COMMENT "Building Virtual Speakers.app"
  VERBATIM)
add_custom_target(vspk-app ALL DEPENDS app.stamp)
set(VSPK_APP_DIR "${VSPK_APP_DIR}" PARENT_SCOPE)

add_test(NAME signature.vspk-app
  COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tests/check-signature.sh"
    "${VSPK_APP_DIR}/Contents/MacOS/vspk" "${VSPK_BASE_ID}.cli" "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    ${CMAKE_OSX_ARCHITECTURES})
