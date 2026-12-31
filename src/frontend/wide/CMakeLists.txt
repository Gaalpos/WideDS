# Widescreen single-window frontend (Windows only, no external dependencies)
if (NOT WIN32)
    message(FATAL_ERROR "The widescreen frontend only supports Windows for now")
endif()

include(compat/setup.cmake)

add_executable(wideds main.cpp WideView.cpp Platform.cpp ../glad/glad.c)
target_compile_features(wideds PRIVATE cxx_std_20)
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
