#pragma once
#ifndef MANGOHUD_GL_IMGUI_HUD_H
#define MANGOHUD_GL_IMGUI_HUD_H

#include "overlay.h"
#include "gl_renderer.h"

namespace MangoHud { namespace GL {

enum gl_wsi
{
    GL_WSI_UNKNOWN,
    GL_WSI_GLX,
    GL_WSI_EGL,
};

void imgui_init();
void imgui_create(gl_context *ctx, const gl_wsi plat);
void imgui_shutdown(gl_context *ctx, bool last);
void imgui_render(gl_context *ctx, unsigned int width, unsigned int height);

/* 当前帧判定出来的引擎（EngineTypes 的值）。
 *
 * 给安卓侧 HUD 的节点读的：那边只想知道「这帧是谁画的」，不参与 MangoHud 的判定，
 * 所以这里只开一个只读出口，不提供 setter。imgui_init() 之前调会拿到 UNKNOWN。 */
int GetGLStatsEngine();
const char *GetGLStatsGpuName();

}} // namespace

#endif //MANGOHUD_GL_IMGUI_HUD_H
