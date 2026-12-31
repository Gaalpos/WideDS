# Widescreen single-window frontend (Windows only, no external dependencies)
if (NOT WIN32)
    message(FATAL_ERROR "The widescreen frontend only supports Windows for now")
endif()

if (MSVC)
    set(COMPAT "/FI${CMAKE_CURRENT_SOURCE_DIR}/compat/msvc_compat.h")
    set_property(TARGET core PROPERTY CXX_STANDARD 20)
    # these two rely on C++17 rules
    set_property(SOURCE ../../FATStorage.cpp TARGET_DIRECTORY core PROPERTY COMPILE_OPTIONS /Zc:char8_t-)
    set_property(SOURCE ../../GPU3D_Compute.cpp TARGET_DIRECTORY core PROPERTY COMPILE_OPTIONS /std:c++17)
    target_compile_options(core PRIVATE ${COMPAT} /utf-8 /wd4244 /wd4267 /wd4018 /wd4146 /wd4334)
    target_compile_definitions(core PUBLIC "MELONDS_GL_HEADER=\"frontend/glad/glad.h\"")
endif()

add_executable(wideds main.cpp Platform.cpp ../glad/glad.c)
target_compile_features(wideds PRIVATE cxx_std_20)
if (MSVC)
    target_compile_options(wideds PRIVATE ${COMPAT} /utf-8 /wd4244 /wd4267)
endif()
target_include_directories(wideds PRIVATE ../glad ../..)
target_link_libraries(wideds PRIVATE core opengl32 gdi32 user32 winmm xinput9_1_0 shell32 comdlg32)
if (MSVC)
    # no console window
    target_link_options(wideds PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
endif()

# the program lives outside the build folder because it keeps saves next to itself
add_custom_command(TARGET wideds POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/WideDS"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:wideds> "${CMAKE_SOURCE_DIR}/WideDS/WideDS.exe")
