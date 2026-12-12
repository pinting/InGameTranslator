# igt_forward_exports(<target> <system-dll-stem> <list-file>)
#
# Makes <target> re-export every function listed in <list-file> as a forwarder to
# C:\Windows\System32\<stem>.dll. Lines are "<name>" or "<ordinal> <name>"; keeping the system
# ordinals matters because import libraries such as d3d12.lib import by ordinal, and
# "<ordinal> NONAME" forwards an ordinal-only export. '#' starts a comment. Implemented with /EXPORT directives in a generated source file
# (forwarders written in .def files are rejected by recent MSVC linkers). WOW64 file system
# redirection makes the same forwarders resolve to SysWOW64 in 32-bit processes.
function(igt_forward_exports target stem list_file)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${list_file})
    file(STRINGS ${list_file} lines REGEX "^[0-9A-Za-z_]")
    set(target_dll "C:\\\\Windows\\\\System32\\\\${stem}")
    set(body "// Generated from ${list_file}: forward every export to the system ${stem}.dll.\n")
    foreach(line IN LISTS lines)
        if(line MATCHES "^([0-9]+) +NONAME$")
            set(export "__ordinal${CMAKE_MATCH_1}=${target_dll}.#${CMAKE_MATCH_1},@${CMAKE_MATCH_1},NONAME")
        elseif(line MATCHES "^([0-9]+) +([A-Za-z0-9_]+)$")
            set(export "${CMAKE_MATCH_2}=${target_dll}.${CMAKE_MATCH_2},@${CMAKE_MATCH_1}")
        elseif(line MATCHES "^([A-Za-z0-9_]+)$")
            set(export "${CMAKE_MATCH_1}=${target_dll}.${CMAKE_MATCH_1}")
        else()
            message(FATAL_ERROR "${list_file}: cannot parse '${line}'")
        endif()
        string(APPEND body "#pragma comment(linker, \"/EXPORT:${export}\")\n")
    endforeach()
    set(out ${CMAKE_CURRENT_BINARY_DIR}/${target}_forwards.cpp)
    file(CONFIGURE OUTPUT ${out} CONTENT "${body}" @ONLY)
    target_sources(${target} PRIVATE ${out})
endfunction()
