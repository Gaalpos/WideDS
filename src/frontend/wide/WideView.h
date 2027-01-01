/*
    WideDS (GPLv3+): what makes a DS game fit one wide screen. Shared by the
    Windows program and the libretro core.
*/
#pragma once
#include <string>
#include <vector>
#include "PlatformOGL.h"
#include "NDS.h"
#include "GPU.h"

namespace Wide
{
using namespace melonDS;

enum { Overlay_Corner, Overlay_Large, Overlay_Off, Overlay_Swapped, Overlay_Count };
enum { Side_Auto, Side_Edge, Side_Inside };   // elements at a side: as the profile says, at the edge, where the game puts them
enum Scene { Scene_Menu, Scene_World, Scene_DualWorld };

struct Rect { float x, y, w, h; };

struct Settings
{
    int Margin = 43;            // extra pixels on each side. 43: 342x192 = 16:9
    int Scale = 4;
    int Overlay = Overlay_Corner;
    float OverlayAlpha = 0.85f;
    int HUD[4] = {0, 256, 192, 192};
    int Side[2] = {Side_Auto, Side_Auto};        // left, right
    float PlaceX = -1, PlaceY = -1;              // the small screen, from 0 (left, top) to 1. -1: as the profile says
    float OverlaySize = 0;                       // its height when small, as a part of the picture's. 0: the usual
    bool HUDSet = false, NoPatch = false;
    int WideBG = -1;
    bool Crop = false;          // show only the original 4:3 part
    bool EveryFrame = false;    // look at the pictures every frame, so results don't depend on timing
};

extern Settings Cfg;
extern NDS* DS;                 // the running console, owned by the frontend
extern int WinW, WinH;          // output size
extern Rect TouchArea;          // where the touch screen is in the output. w is 0 if it isn't shown
extern Scene CurScene;

// at startup of a game, before the first frame
void LoadProfile(const char* gamecode);
void ResetScene();

// needs an OpenGL context. DropGL: forget everything, because the context is gone
bool InitGL();
void DropGL();
void FreeGL();

void ApplyVideo();              // after changing Cfg
void ApplyHUD();                // after changing just Cfg.Side
void ApplyGamePatches();        // before every frame
void UpdateScene();             // after every frame
void Present(GLuint target);    // draws the picture into a framebuffer

// a small cross on the touch screen, for playing without a mouse or a touch screen. DS pixels
void DrawCursor(GLuint target, float x, float y, bool pressed);
}
