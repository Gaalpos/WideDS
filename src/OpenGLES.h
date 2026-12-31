/*
    WideDS: lets the OpenGL renderer run on OpenGL ES 3.x.

    The renderer is written for desktop OpenGL. On OpenGL ES the few functions
    that don't exist there are replaced with equivalents, and the shaders are
    translated when they are compiled.
*/
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace melonDS::OpenGL
{

/// Whether the current context is OpenGL ES. Set by LoadFunctions.
extern bool IsES;

/// Loads the OpenGL functions of the current context, desktop or ES.
/// Returns an empty string, or the reason why the renderer can't work here.
std::string LoadFunctions(void* (*getProcAddress)(const char*));

/// Turns a desktop shader into an OpenGL ES one. outputs: the fragment shader's outputs and their locations.
std::string TranslateShader(const std::string& source, const std::vector<std::pair<const char*, unsigned>>& outputs);

}
