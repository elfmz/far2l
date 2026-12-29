# Resolve both pieces at install time, including packaging under DESTDIR.
function(remove_disabled_plugin name abi)
    install(CODE "
        file(REMOVE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/far2l/Plugins/${name}/plug/${name}.far-plug-${abi}\")
        " COMPONENT system)
endfunction()
