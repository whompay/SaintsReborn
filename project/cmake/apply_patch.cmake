# Applies PATCH to the current directory with GIT, once. FetchContent runs it as
# a PATCH_COMMAND, which runs again when the declaration changes, so a patch
# that is already in place is left alone.
#   cmake -DGIT=<git> -DPATCH=<file> -P apply_patch.cmake
execute_process(COMMAND "${GIT}" apply --reverse --check "${PATCH}"
    RESULT_VARIABLE not_applied OUTPUT_QUIET ERROR_QUIET)
if(NOT not_applied)
    return()
endif()
execute_process(COMMAND "${GIT}" apply --whitespace=nowarn "${PATCH}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "Could not apply ${PATCH}")
endif()
