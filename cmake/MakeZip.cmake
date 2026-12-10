# Called by the `zip` target (cmake/Package.cmake) in script mode:
#   cmake -DCONFIG=<config> -DPACKAGE_PARENT=<build/package> -DZIP=<out.zip>
#         -DDOCS=<file;file;...> -P MakeZip.cmake
# Zips PACKAGE_PARENT/vrchatrecal/ (the driver folder, kept as a folder in the
# archive) plus the given documentation files at the top level. Release only:
# the release build has no debug commands (`activate`, overlay --test-click).

if(NOT CONFIG STREQUAL "Release")
    message(FATAL_ERROR "The zip is made from a Release build only (this is ${CONFIG}). "
                        "Build with: scripts/build.ps1 -Config Release -Zip")
endif()
if(NOT EXISTS "${PACKAGE_PARENT}/vrchatrecal/driver.vrdrivermanifest")
    message(FATAL_ERROR "package folder missing: ${PACKAGE_PARENT}/vrchatrecal")
endif()

set(stage "${PACKAGE_PARENT}/zip-staging")
file(REMOVE_RECURSE "${stage}")
file(MAKE_DIRECTORY "${stage}")
file(COPY "${PACKAGE_PARENT}/vrchatrecal" DESTINATION "${stage}")
set(entries vrchatrecal)
foreach(doc IN LISTS DOCS)
    if(EXISTS "${doc}")
        get_filename_component(name "${doc}" NAME)
        file(COPY "${doc}" DESTINATION "${stage}")
        list(APPEND entries "${name}")
    endif()
endforeach()

file(REMOVE "${ZIP}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${ZIP}" --format=zip ${entries}
    WORKING_DIRECTORY "${stage}"
    RESULT_VARIABLE rc)
file(REMOVE_RECURSE "${stage}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "creating ${ZIP} failed (${rc})")
endif()
message(STATUS "Created ${ZIP} (${entries})")
