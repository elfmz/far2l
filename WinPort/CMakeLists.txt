project(WinPort)

add_subdirectory(wineguts)

set(SOURCES
src/APIClipboard.cpp
src/APIPrinterSupport.cpp
src/APIConsole.cpp
src/APIFiles.cpp
src/NativeFileOperations.cpp
src/APIKeyboard.cpp
src/APIOther.cpp
src/APIPrintFormat.cpp
src/APIRegistry.cpp
src/APIStringCodepages.cpp
src/APIStringMap.cpp
src/APITime.cpp
src/APIThread.cpp
src/APIMemory.cpp
src/ConsoleBuffer.cpp
src/ConsoleInput.cpp
src/ConsoleOutput.cpp
src/WinPortHandle.cpp
src/CustomPanic.cpp
src/PathHelpers.cpp
src/sudo/sudo_common.cpp
src/sudo/sudo_client.cpp
src/sudo/sudo_client_api.cpp
src/sudo/sudo_dispatcher.cpp
src/sudo/sudo_askpass.cpp
src/sudo/sudo_askpass_ipc.cpp
src/Backend/WinPortMain.cpp
src/Backend/WinPortRGB.cpp
src/Backend/SudoAskpassImpl.cpp
src/Backend/FSClipboardBackend.cpp
src/Backend/ExtClipboardBackend.cpp
src/Backend/NotifySh.cpp
src/Backend/TTY/TTYBackend.cpp
src/Backend/TTY/TTYRevive.cpp
src/Backend/TTY/TTYInput.cpp
src/Backend/TTY/TTYInputSequenceParser.cpp
src/Backend/TTY/TTYInputSequenceParserExts.cpp
src/Backend/TTY/TTYOutput.cpp
src/Backend/TTY/TTYFar2lClipboardBackend.cpp
src/Backend/TTY/OSC52ClipboardBackend.cpp
src/Backend/TTY/TTYCaps.cpp
src/Backend/TTY/TTYXGlue.cpp
src/Backend/TTY/TTYPrinterSupport.cpp
)

if(TESTING)
    message(STATUS "Building with smoke tests support due to TESTING=${TESTING}")
    set(SOURCES
        ${SOURCES}
        src/Backend/TestController.cpp
    )
else()
    message(STATUS "Building without smoke tests support due to TESTING=${TESTING}")
endif()

add_library (WinPort STATIC ${SOURCES})

include(CheckCXXSymbolExists)
if(APPLE)
    check_cxx_symbol_exists(renameatx_np "stdio.h;fcntl.h" WINPORT_HAVE_RENAMEATX_NP)
    check_cxx_symbol_exists(RENAME_EXCL "stdio.h" WINPORT_HAVE_RENAME_EXCL)
    if(WINPORT_HAVE_RENAMEATX_NP AND WINPORT_HAVE_RENAME_EXCL)
        target_compile_definitions(WinPort PRIVATE WINPORT_HAVE_RENAMEATX_NP)
    endif()
else()
    check_cxx_symbol_exists(renameat2 "stdio.h;fcntl.h" WINPORT_HAVE_RENAMEAT2)
    check_cxx_symbol_exists(RENAME_NOREPLACE "stdio.h" WINPORT_HAVE_RENAME_NOREPLACE)
    if(WINPORT_HAVE_RENAMEAT2 AND WINPORT_HAVE_RENAME_NOREPLACE)
        target_compile_definitions(WinPort PRIVATE WINPORT_HAVE_RENAMEAT2)
    endif()
endif()

check_cxx_symbol_exists(dirfd "dirent.h" WINPORT_HAVE_DIRFD)
check_cxx_symbol_exists(fstatat "sys/stat.h;fcntl.h" WINPORT_HAVE_FSTATAT)
check_cxx_symbol_exists(AT_SYMLINK_NOFOLLOW "fcntl.h" WINPORT_HAVE_AT_SYMLINK_NOFOLLOW)
if(WINPORT_HAVE_DIRFD AND WINPORT_HAVE_FSTATAT AND WINPORT_HAVE_AT_SYMLINK_NOFOLLOW)
    target_compile_definitions(WinPort PRIVATE WINPORT_HAVE_DIRFD_FSTATAT)
endif()

check_cxx_symbol_exists(openat "fcntl.h" WINPORT_HAVE_OPENAT)
check_cxx_symbol_exists(linkat "unistd.h" WINPORT_HAVE_LINKAT)
check_cxx_symbol_exists(unlinkat "unistd.h" WINPORT_HAVE_UNLINKAT)
check_cxx_symbol_exists(futimens "sys/stat.h" WINPORT_HAVE_FUTIMENS)
if(WINPORT_HAVE_OPENAT AND WINPORT_HAVE_LINKAT AND WINPORT_HAVE_UNLINKAT AND WINPORT_HAVE_FUTIMENS
        AND WINPORT_HAVE_FSTATAT AND WINPORT_HAVE_AT_SYMLINK_NOFOLLOW)
    target_sources(WinPort PRIVATE src/SmallFileCopy.cpp)
    target_compile_definitions(WinPort PUBLIC WINPORT_HAVE_SMALL_FILE_COPY)
endif()

if(APPLE AND WINPORT_HAVE_DIRFD AND WINPORT_HAVE_FSTATAT AND WINPORT_HAVE_AT_SYMLINK_NOFOLLOW)
    check_cxx_symbol_exists(getattrlistbulk "sys/attr.h;unistd.h" WINPORT_HAVE_GETATTRLISTBULK)
    if(WINPORT_HAVE_GETATTRLISTBULK)
        target_sources(WinPort PRIVATE src/DarwinDirReader.cpp)
        target_compile_definitions(WinPort PRIVATE WINPORT_HAVE_GETATTRLISTBULK)
    endif()
endif()

target_include_directories(WinPort PRIVATE .)
target_include_directories(WinPort PRIVATE src)
target_include_directories(WinPort PRIVATE src/Backend)

target_link_libraries(WinPort wineguts utils)

find_package(Threads REQUIRED)
if(THREADS_HAVE_PTHREAD_ARG)
    target_compile_options(WinPort PUBLIC "-pthread")
endif()
if(CMAKE_THREAD_LIBS_INIT)
    target_link_libraries(WinPort "${CMAKE_THREAD_LIBS_INIT}")
endif()
if(TESTING)
    target_compile_options(WinPort PUBLIC -DTESTING)
    if(WINPORT_HAVE_DIRFD AND WINPORT_HAVE_FSTATAT AND WINPORT_HAVE_AT_SYMLINK_NOFOLLOW)
        add_executable(WinPortDirectoryTest EXCLUDE_FROM_ALL tests/DirectoryEnumeration.cpp)
        target_include_directories(WinPortDirectoryTest PRIVATE .)
        target_link_libraries(WinPortDirectoryTest WinPort)
        if(CMAKE_COMPILER_IS_GNUCXX AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
            target_link_libraries(WinPortDirectoryTest stdc++fs)
        endif()
        if(APPLE AND WINPORT_HAVE_GETATTRLISTBULK)
            target_compile_definitions(WinPortDirectoryTest PRIVATE WINPORT_HAVE_GETATTRLISTBULK)
        endif()
    endif()
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Haiku")
    target_link_libraries(WinPort root)
endif()
