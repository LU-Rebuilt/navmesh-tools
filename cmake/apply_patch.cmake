# cmake -DPATCH=<file> -P apply_patch.cmake, run in the sources to patch: apply the patch
# unless it is already there. A plain "git apply --check || git apply" fails on Windows,
# where MSBuild takes the check's "error: patch failed" text for a build error.
execute_process(COMMAND git apply --reverse --check --ignore-whitespace "${PATCH}"
                RESULT_VARIABLE not_applied OUTPUT_QUIET ERROR_QUIET)
if(not_applied)
    execute_process(COMMAND git apply --ignore-whitespace "${PATCH}"
                    RESULT_VARIABLE failed OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(failed)
        message(FATAL_ERROR "cannot apply ${PATCH}:\n${log}")
    endif()
endif()
