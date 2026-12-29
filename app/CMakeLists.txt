# SPDX-License-Identifier: BSL-1.0

# The app (docs/SPEC.md 13) with vspk inside, for the daemon's job. CMake's Makefile generator does not know
# Swift, so swiftc is called here, once for each architecture.

set(app_sources AppCatalog.swift AppDelegate.swift Control.swift DaemonControl.swift LevelsModel.swift
  Licenses.swift LicensesView.swift MainView.swift NumberField.swift RadioRow.swift SettingsModel.swift
  SpeakerCircle.swift SpeakersSection.swift SpeakersView.swift Texts.swift)
list(TRANSFORM app_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/src/")
set(fake_source "${CMAKE_CURRENT_SOURCE_DIR}/fake/FakeControl.swift")

# Swift needs all architectures of its own, while the clang ones are in CMAKE_OSX_ARCHITECTURES already.
function(vspk_swift_executable output module)
  set(thin)
  foreach(arch IN LISTS CMAKE_OSX_ARCHITECTURES)
    set(one "${CMAKE_CURRENT_BINARY_DIR}/swift/${module}-${arch}")
    add_custom_command(OUTPUT "${one}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/swift"
      COMMAND xcrun --sdk macosx swiftc -swift-version 6 -O -whole-module-optimization
        -warnings-as-errors -target "${arch}-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}"
        -module-name "${module}" -module-cache-path "${CMAKE_CURRENT_BINARY_DIR}/swift/modules"
        -I "${CMAKE_SOURCE_DIR}/control/include" -I "${CMAKE_SOURCE_DIR}/router/include"
        -L "$<TARGET_FILE_DIR:vspk-control>" -o "${one}" ${ARGN}
      DEPENDS ${ARGN} vspk-control "${CMAKE_SOURCE_DIR}/control/include/vspk/control.h"
        "${CMAKE_SOURCE_DIR}/control/include/module.modulemap"
        "${CMAKE_SOURCE_DIR}/router/include/vspk/types.h"
        "${CMAKE_SOURCE_DIR}/router/include/module.modulemap"
      COMMENT "Compiling ${module} for ${arch}"
      VERBATIM)
    list(APPEND thin "${one}")
  endforeach()
  add_custom_command(OUTPUT "${output}"
    COMMAND xcrun lipo -create ${thin} -output "${output}"
    DEPENDS ${thin}
    VERBATIM)
endfunction()

vspk_swift_executable("${CMAKE_CURRENT_BINARY_DIR}/swift/app" VirtualSpeakers ${app_sources}
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main.swift")
vspk_swift_executable("${CMAKE_CURRENT_BINARY_DIR}/swift/demo" VirtualSpeakersDemo ${app_sources}
  "${fake_source}" "${CMAKE_CURRENT_SOURCE_DIR}/demo/main.swift")
vspk_swift_executable("${CMAKE_CURRENT_BINARY_DIR}/swift/app_test" VirtualSpeakersTest ${app_sources}
  "${fake_source}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/main.swift")

# ---- Resources

# The icon for macOS 26 and later, with its glass. Older systems take the .icns.
set(icon "${PROJECT_SOURCE_DIR}/design/icons/VirtualSpeakers")
file(GLOB icon_parts CONFIGURE_DEPENDS "${icon}.icon/*.json" "${icon}.icon/Assets/*")
set(icon_dir "${CMAKE_CURRENT_BINARY_DIR}/icon")
add_custom_command(OUTPUT "${icon_dir}/Assets.car"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${icon_dir}"
  COMMAND xcrun actool "${icon}.icon" --compile "${icon_dir}" --app-icon VirtualSpeakers
    --platform macosx --minimum-deployment-target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    --output-partial-info-plist "${icon_dir}/partial.plist" --errors --warnings
    --output-format human-readable-text
  DEPENDS ${icon_parts}
  COMMENT "Compiling the icon"
  VERBATIM)

# Files for Contents/Resources, and for hrtf in it, where the daemon looks (daemon/src/daemon.cpp).
set(app_resources "${icon_dir}/Assets.car" "${icon}.icns" "${PROJECT_SOURCE_DIR}/LICENSE")
set(shipped_hrtfs "${PROJECT_SOURCE_DIR}/dsp/data/KU100.vhrtf")
file(GLOB licenses CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/LICENSES/*")

# ---- Bundles

# vspk_app_bundle(TARGET NAME IDENTIFIER EXECUTABLE [CODE...]): CODE is copied next to the executable and has its
# own signature already.
function(vspk_app_bundle target app_name app_identifier executable)
  set(bundle "${CMAKE_CURRENT_BINARY_DIR}/${app_name}.app")
  configure_file(Info.plist.in "${target}.plist")
  set(copy_code)
  if(ARGN)
    set(copy_code COMMAND ${CMAKE_COMMAND} -E copy ${ARGN} "${bundle}/Contents/MacOS")
  endif()
  add_custom_command(OUTPUT "${target}.stamp"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${bundle}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/MacOS"
      "${bundle}/Contents/Resources/LICENSES" "${bundle}/Contents/Resources/hrtf"
    COMMAND ${CMAKE_COMMAND} -E copy "${target}.plist" "${bundle}/Contents/Info.plist"
    COMMAND ${CMAKE_COMMAND} -E copy "${executable}" "${bundle}/Contents/MacOS/${app_name}"
    ${copy_code}
    COMMAND ${CMAKE_COMMAND} -E copy ${app_resources} "${bundle}/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy ${licenses} "${bundle}/Contents/Resources/LICENSES"
    COMMAND ${CMAKE_COMMAND} -E copy ${shipped_hrtfs} "${bundle}/Contents/Resources/hrtf"
    COMMAND /usr/bin/codesign --force --sign - --options runtime --timestamp=none
      --identifier "${app_identifier}" "${bundle}"
    COMMAND ${CMAKE_COMMAND} -E touch "${target}.stamp"
    DEPENDS "${executable}" ${ARGN} ${app_resources} ${licenses} ${shipped_hrtfs}
      "${CMAKE_CURRENT_BINARY_DIR}/${target}.plist"
    COMMENT "Building ${app_name}.app"
    VERBATIM)
  add_custom_target(${target} ALL DEPENDS "${target}.stamp")
endfunction()

vspk_app_bundle(vspk-app "Virtual Speakers" "${VSPK_BASE_ID}.app"
  "${CMAKE_CURRENT_BINARY_DIR}/swift/app" "$<TARGET_FILE:vspk-cli>")
add_dependencies(vspk-app vspk-cli)
set(VSPK_APP_DIR "${CMAKE_CURRENT_BINARY_DIR}/Virtual Speakers.app")
set(VSPK_APP_DIR "${VSPK_APP_DIR}" PARENT_SCOPE)

# The same windows with a stand-in for the daemon, to look at (docs/TESTING.md 3).
vspk_app_bundle(vspk-app-demo "Virtual Speakers Demo" "${VSPK_BASE_ID}.app.demo"
  "${CMAKE_CURRENT_BINARY_DIR}/swift/demo")
# Both use the same compiled files; one after the other, so that they are not made twice at a time.
add_custom_target(vspk-app-test ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/swift/app_test")
add_dependencies(vspk-app-demo vspk-app)
add_dependencies(vspk-app-test vspk-app-demo)

# ---- Tests

add_test(NAME signature.vspk-app
  COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tests/check-signature.sh"
    "${VSPK_APP_DIR}/Contents/MacOS/Virtual Speakers" "${VSPK_BASE_ID}.app"
    "${CMAKE_OSX_DEPLOYMENT_TARGET}" ${CMAKE_OSX_ARCHITECTURES})
add_test(NAME signature.vspk-in-app
  COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tests/check-signature.sh"
    "${VSPK_APP_DIR}/Contents/MacOS/vspk" "${VSPK_BASE_ID}.cli" "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    ${CMAKE_OSX_ARCHITECTURES})
add_test(NAME app.model COMMAND "${CMAKE_CURRENT_BINARY_DIR}/swift/app_test" "${CMAKE_SOURCE_DIR}")
add_test(NAME app.bundle COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_bundle.sh"
  "${VSPK_APP_DIR}" "${CMAKE_SOURCE_DIR}")
set_tests_properties(app.model app.bundle PROPERTIES TIMEOUT 120)
