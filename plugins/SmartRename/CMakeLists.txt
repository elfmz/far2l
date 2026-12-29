project(SmartRename)

set(SOURCES
src/SmartRename.cpp
)

add_library (SmartRename MODULE ${SOURCES})

target_link_libraries(SmartRename utils far2l)

target_compile_definitions(SmartRename PRIVATE -DWINPORT_DIRECT -DUNICODE -DFAR_DONT_USE_INTERNALS)

target_include_directories(SmartRename PRIVATE .)
target_include_directories(SmartRename PRIVATE ${CMAKE_SOURCE_DIR}/WinPort)
target_include_directories(SmartRename PRIVATE ${CMAKE_SOURCE_DIR}/far2l/far2sdk)
target_include_directories(SmartRename PRIVATE ${CMAKE_SOURCE_DIR}/utils/include)

set_target_properties(SmartRename
    PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${INSTALL_DIR}/Plugins/SmartRename/plug"
        PREFIX ""
        SUFFIX ".far-plug-wide")

# copy language files next to the plugin module
set(CURRENT_TARGET "SmartRename")
file(GLOB_RECURSE RESOURCE_FILES
        RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/configs
        "${CMAKE_CURRENT_SOURCE_DIR}/configs/*"
)
setup_target_auxiliary_files(${CURRENT_TARGET}
        RESOURCE_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/configs
        "${INSTALL_DIR}/Plugins/${CURRENT_TARGET}/"
)
add_dependencies(${CURRENT_TARGET} copy_aux_files_for_${CURRENT_TARGET})
