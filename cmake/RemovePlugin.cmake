# Resolve both pieces at install time, including packaging under DESTDIR.
function(remove_disabled_plugin name abi)
    set(module "Plugins/${name}/plug/${name}.far-plug-${abi}")
    # Reconfiguring an existing build can leave the old module in the
    # directory that the base component copies after the system cleanup.
    if(INSTALL_DIR)
        file(REMOVE "${INSTALL_DIR}/${module}")
    endif()
    install(CODE "
        file(REMOVE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/far2l/${module}\")
        " COMPONENT system)
endfunction()
