# require_version(<checkout> <cmake project name> <label> <oldest>): fail unless the checkout
# declares project(<name> VERSION 1.x.y), <oldest> or newer.
function(require_version root name label oldest)
    file(STRINGS "${root}/CMakeLists.txt" line REGEX "^project\\(${name} VERSION ")
    string(REGEX MATCH "VERSION ([0-9]+\\.[0-9]+\\.[0-9]+)" found "${line}")
    set(version "${CMAKE_MATCH_1}")
    if(NOT version OR version VERSION_LESS oldest OR NOT version VERSION_LESS 2.0.0)
        message(FATAL_ERROR "${label} 1.x (${oldest} or newer) is required in ${root}; found '${version}'")
    endif()
    message(STATUS "${label} ${version}: ${root}")
endfunction()
