# Plugin version module, shared by the main build and the standalone cmake/source-package project

include_guard(GLOBAL)

# parse_plugin_version: Split the buildspec.json version ("6.3.0" or "6.3.0-rc1")
#
# CMake, macOS bundles and Windows binary versions only accept numbers, so they get <numeric_var> ("6.3.0").
# <debian_var> uses "~" ("6.3.0~rc1"): Debian sorts "6.3.0-rc1" after "6.3.0", but "6.3.0~rc1" before it.
function(parse_plugin_version version numeric_var debian_var)
  # Same pre-release names as the release tags accepted by .github/workflows/push.yaml
  if(NOT version MATCHES "^([0-9]+\\.[0-9]+\\.[0-9]+)(-(beta|rc)[0-9]+)?$")
    message(
      FATAL_ERROR
      "Invalid version '${version}' in buildspec.json: expected <major>.<minor>.<patch>, "
      "optionally followed by -beta<N> or -rc<N> (e.g. 6.3.0 or 6.3.0-rc1)."
    )
  endif()
  set(${numeric_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)

  string(REPLACE "-" "~" _debian_version "${version}")
  set(${debian_var} "${_debian_version}" PARENT_SCOPE)
endfunction()
