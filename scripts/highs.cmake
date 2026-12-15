# Build the solver separately so its compiler options don't affect the launcher.
include(ExternalProject)
set(highs_url "https://codeload.github.com/ERGO-Code/HiGHS/tar.gz/ae2dc9ee986af5687dc9c0bf2759f3d5e8b558da")
set(OP2_HIGHS_ARCHIVE "" CACHE FILEPATH "Optional offline copy of the pinned HiGHS 1.16.1 archive")
if(OP2_HIGHS_ARCHIVE)
    set(highs_url "${OP2_HIGHS_ARCHIVE}")
endif()
set(hs "${CMAKE_BINARY_DIR}/solver")
set(lib "${hs}/build/$<CONFIG>/bin/highs.lib")
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
ExternalProject_Add(build_highs
    URL "${highs_url}"
    URL_HASH SHA256=81142211554D2BD0C78E4BB10096FD2B017D85A8043F6825E012FD54D2F07DE0
    SOURCE_DIR "${hs}/src" BINARY_DIR "${hs}/build"
    CMAKE_ARGS -DBUILD_SHARED_LIBS=OFF -DBUILD_CXX_EXE=OFF -DBUILD_EXAMPLES=OFF
        -DBUILD_TESTING=OFF -DZLIB=OFF -DHIGHS_NO_DEFAULT_THREADS=ON
        -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>"
    BUILD_COMMAND "${CMAKE_COMMAND}" -E env "CL=/MP6" "${CMAKE_COMMAND}" --build <BINARY_DIR>
        --config $<CONFIG> --target highs
    BUILD_BYPRODUCTS "${lib}"
    INSTALL_COMMAND "")
add_library(op2_highs INTERFACE)
add_dependencies(op2_highs build_highs)
target_include_directories(op2_highs SYSTEM INTERFACE "${hs}/src/highs" "${hs}/build")
target_link_libraries(op2_highs INTERFACE "${lib}")
install(FILES "${hs}/src/LICENSE.txt" DESTINATION licenses RENAME HiGHS.txt)
install(FILES "${hs}/src/THIRD_PARTY_NOTICES.md" DESTINATION licenses RENAME HiGHS-notices.md)
install(FILES "${hs}/src/highs/pdlp/cupdlp/LICENSE" DESTINATION licenses RENAME cuPDLP.txt)
install(FILES "${hs}/src/extern/pdqsort/license.txt" DESTINATION licenses RENAME pdqsort.txt)
install(FILES "${hs}/src/extern/rcm/LICENSE" DESTINATION licenses RENAME rcm.txt)
