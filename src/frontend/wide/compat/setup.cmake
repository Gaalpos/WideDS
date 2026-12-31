# What the melonDS core needs to be built for the WideDS frontends
get_filename_component(WIDEDS_SRC "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(WIDEDS_COMPAT "/FI${CMAKE_CURRENT_LIST_DIR}/msvc_compat.h")

get_property(done TARGET core PROPERTY WIDEDS_SETUP)
if (NOT done)
    set_property(TARGET core PROPERTY WIDEDS_SETUP TRUE)
    target_compile_definitions(core PUBLIC "MELONDS_GL_HEADER=\"frontend/glad/glad.h\"")
    if (MSVC)
        set_property(TARGET core PROPERTY CXX_STANDARD 20)
        # these two rely on C++17 rules
        set_property(SOURCE ${WIDEDS_SRC}/FATStorage.cpp TARGET_DIRECTORY core PROPERTY COMPILE_OPTIONS /Zc:char8_t-)
        set_property(SOURCE ${WIDEDS_SRC}/GPU3D_Compute.cpp TARGET_DIRECTORY core PROPERTY COMPILE_OPTIONS /std:c++17)
        target_compile_options(core PRIVATE ${WIDEDS_COMPAT} /utf-8 /wd4244 /wd4267 /wd4018 /wd4146 /wd4334)
    endif()
endif()

# for the frontend in the folder that includes this
if (MSVC)
    set(CMAKE_CXX_STANDARD 20)
    add_compile_options(${WIDEDS_COMPAT} /utf-8 /wd4244 /wd4267)
endif()
