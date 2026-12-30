/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Retained server-side DirectComposition visual tree engine
 * COPYRIGHT:   Copyright 2026 Earzu Chan <contact@earzuchan.me>
 */

#pragma once

#include <windows.h>
#include <libernt/dwmframe.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DWM_VISUAL_MAX_SHADER_CLIPS 2u

/* How to draw the content of a visual */
#define DWM_VISUAL_NEAREST      0x1u
#define DWM_VISUAL_SOFT_BORDER  0x2u
#define DWM_VISUAL_BLEND_INVERT 0x4u
#define DWM_VISUAL_BLEND_MIN    0x8u

typedef struct _DWM_VISUAL_CLIP
{
    BOOL Enabled;
    FLOAT Left;
    FLOAT Top;
    FLOAT Right;
    FLOAT Bottom;
    FLOAT RadiiX[4];
    FLOAT RadiiY[4];
} DWM_VISUAL_CLIP;

typedef struct _DWM_VISUAL_CLIP_PLANE
{
    FLOAT Left;
    FLOAT Top;
    FLOAT Right;
    FLOAT Bottom;
    FLOAT RadiiX[4];
    FLOAT RadiiY[4];
    FLOAT InvMatrix[16];
} DWM_VISUAL_CLIP_PLANE;

typedef struct _DWM_VISUAL_CLIP_STACK
{
    ULONG Count;
    DWM_VISUAL_CLIP_PLANE Planes[DWM_VISUAL_MAX_SHADER_CLIPS];
} DWM_VISUAL_CLIP_STACK;

typedef struct _DWM_VISUAL_SURFACE_DESC
{
    ULONGLONG SurfaceToken;
    LUID AdapterLuid;
    ULONG GlobalShare;
    ULONG Generation;
    ULONGLONG UpdateId;
    ULONG Width;
    ULONG Height;
    ULONG Format;
    ULONG Flags;
    ULONG SourceWidth;
    ULONG SourceHeight;
} DWM_VISUAL_SURFACE_DESC;

BOOL DwmVisualTreePull(ULONGLONG *OutBatchSeq, BOOL *OutTreeChanged, BOOL *OutAnimating);
void DwmVisualTreeAcknowledge(ULONGLONG BatchSeq);
void DwmVisualTreeShutdown(void);
BOOL DwmVisualTreeHasWindow(ULONGLONG WindowHandle);
BOOL DwmVisualTreeHasTarget(ULONGLONG WindowHandle, BOOL Topmost);
BOOL DwmVisualTreeRenderWindow(ULONGLONG WindowHandle, BOOL Topmost,
                               LONG ClientScreenX, LONG ClientScreenY,
                               const RECT *ClientScreenClip, FLOAT WindowAlpha);

/* A piece of the content of a visual */
#define DWM_VISUAL_EDGE_LEFT   0x1u
#define DWM_VISUAL_EDGE_TOP    0x2u
#define DWM_VISUAL_EDGE_RIGHT  0x4u
#define DWM_VISUAL_EDGE_BOTTOM 0x8u

typedef struct _DWM_VISUAL_PART
{
    RECT Source;  /* texels of the surface */
    LONG X;       /* where the visual shows them */
    LONG Y;
    ULONG Edges;  /* sides that are the border of the content, not the seam to another piece */
} DWM_VISUAL_PART;

/* Implemented by gpud3d.cpp */
BOOL DwmD3dVisualDrawSurface(const DWM_VISUAL_SURFACE_DESC *Surface,
                             const DWM_VISUAL_PART *Part,
                             const FLOAT WorldMatrix[16],
                             const DWM_VISUAL_CLIP_STACK *Clips,
                             const RECT *ScissorClip,
                             FLOAT Opacity,
                             BOOL Premultiplied,
                             ULONG Options);
BOOL DwmD3dVisualDrawThumbnail(ULONG Id, const FLOAT WorldMatrix[16], const DWM_VISUAL_CLIP_STACK *Clips,
                               const RECT *ScissorClip, FLOAT Opacity, ULONG Options);
/* FALSE when it shows nothing */
BOOL DwmD3dVisualThumbnailSize(ULONG Id, SIZE *Size);
BOOL DwmD3dVisualDrawBackdrop(const FLOAT WorldMatrix[16],
                              FLOAT Width, FLOAT Height,
                              const DWM_VISUAL_CLIP_STACK *Clips,
                              const RECT *ScissorClip,
                              FLOAT BlurRadius,
                              const FLOAT TintRGBA[4],
                              FLOAT Saturation,
                              FLOAT Opacity);
BOOL DwmD3dVisualBeginLayer(const RECT *Bounds);
BOOL DwmD3dVisualEndLayer(const RECT *Bounds,
                          const DWM_VISUAL_CLIP_STACK *Clips,
                          const RECT *ScissorClip,
                          FLOAT Opacity,
                          FLOAT BlurRadius,
                          FLOAT Z,
                          ULONG Options);
/* Between the two, a visual hides what lies behind it whatever the order of drawing */
BOOL DwmD3dVisualBeginDepth(void);
void DwmD3dVisualEndDepth(void);
void DwmD3dVisualDropSurface(ULONGLONG SurfaceToken);
BOOL DwmD3dVisualRetainSurface(ULONGLONG FromToken, ULONGLONG ToToken);

#ifdef __cplusplus
}
#endif
