# WideDS as a libretro core, for RetroArch and other programs
include(../wide/compat/setup.cmake)

add_library(wideds_libretro SHARED
    libretro.cpp
    ../wide/WideView.cpp
    ../wide/Platform.cpp
    ../glad/glad.c)
set_target_properties(wideds_libretro PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
if (ANDROID)
    # the name RetroArch expects there
    set_target_properties(wideds_libretro PROPERTIES OUTPUT_NAME "wideds_libretro_android")
endif()
target_include_directories(wideds_libretro PRIVATE ../glad ../..)
target_link_libraries(wideds_libretro PRIVATE core)
set(WIDEDS_VERSION "dev" CACHE STRING "Version that the core shows")
target_compile_definitions(wideds_libretro PRIVATE "WIDEDS_VERSION=\"${WIDEDS_VERSION}\"")
if (NOT MSVC)
    target_compile_options(wideds_libretro PRIVATE -Wno-attributes)
endif()

if (ANDROID)
    target_link_libraries(wideds_libretro PRIVATE log dl)
    # 16 KB memory pages, as on new devices
    target_link_options(wideds_libretro PRIVATE -static-libstdc++ -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL -Wl,--no-undefined)
elseif (MINGW)
    target_link_options(wideds_libretro PRIVATE -static -static-libgcc -static-libstdc++)
elseif (UNIX AND NOT APPLE)
    target_link_libraries(wideds_libretro PRIVATE dl pthread)
    target_link_options(wideds_libretro PRIVATE -static-libgcc -static-libstdc++ -Wl,--exclude-libs,ALL -Wl,--no-undefined)
endif()

option(BUILD_CORETEST "Build the program that tests the core without a frontend" OFF)
if (BUILD_CORETEST)
    add_executable(coretest coretest.cpp ../glad/glad.c)
    target_compile_features(coretest PRIVATE cxx_std_17)
    target_include_directories(coretest PRIVATE ../glad)
    if (WIN32)
        target_link_libraries(coretest PRIVATE opengl32 gdi32 user32)
    else()
        target_link_libraries(coretest PRIVATE dl EGL)
    endif()
endif()
