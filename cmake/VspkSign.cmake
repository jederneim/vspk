# SPDX-License-Identifier: BSL-1.0

# Ad-hoc signs a target after linking, with the hardened runtime and a fixed identifier. The
# broker and the devctl wrapper check the identifier and the code directory hashes. Also adds a
# test that inspects the result. What belongs into a bundle has to be there before: copy it with a command after the
# link that is added before this call.
function(vspk_sign target identifier)
  get_target_property(is_bundle ${target} BUNDLE)
  if(is_bundle)
    set(what "$<TARGET_BUNDLE_DIR:${target}>")
  else()
    set(what "$<TARGET_FILE:${target}>")
  endif()
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - --options runtime --timestamp=none
      --identifier "${identifier}" "${what}"
    COMMENT "Signing ${target} (ad-hoc, hardened runtime)"
    VERBATIM)
  add_test(NAME signature.${target}
    COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tests/check-signature.sh"
      "$<TARGET_FILE:${target}>" "${identifier}" "${CMAKE_OSX_DEPLOYMENT_TARGET}"
      ${CMAKE_OSX_ARCHITECTURES})
endfunction()
