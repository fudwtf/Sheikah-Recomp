cmake_policy(VERSION 3.24)
if(POLICY CMP0207)
  cmake_policy(SET CMP0207 NEW)
endif()
file(GET_RUNTIME_DEPENDENCIES
  EXECUTABLES "${EXE}"
  RESOLVED_DEPENDENCIES_VAR _deps
  UNRESOLVED_DEPENDENCIES_VAR _unresolved
  CONFLICTING_DEPENDENCIES_PREFIX _conflict
  DIRECTORIES "${DIRS}"
  PRE_EXCLUDE_REGEXES "api-ms-.*" "ext-ms-.*"
  POST_EXCLUDE_REGEXES ".*[Ss][Yy][Ss][Tt][Ee][Mm]32.*")
get_filename_component(_dst "${EXE}" DIRECTORY)
foreach(_name ${_conflict_FILENAMES})
  list(GET _conflict_${_name} 0 _first)
  list(APPEND _deps "${DIRS}/${_name}")
endforeach()
foreach(_d ${_deps})
  if(EXISTS "${_d}")
    file(COPY "${_d}" DESTINATION "${_dst}")
  endif()
endforeach()
