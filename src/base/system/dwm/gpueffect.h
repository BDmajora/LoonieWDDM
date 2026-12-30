/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The pictures and shaders of DirectComposition filter effects
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "visualtree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A premultiplied picture of a part of the screen, transparent outside it. Slot is negative when all of it is. */
typedef struct _DWM_EFFECT_IMAGE
{
    LONG Slot;
    RECT Rect;
} DWM_EFFECT_IMAGE;

void DwmEffectHold(const DWM_EFFECT_IMAGE *Image);
void DwmEffectDrop(DWM_EFFECT_IMAGE *Image);
void DwmEffectResetResources(void);

/* Ends the innermost layer and keeps its picture */
BOOL DwmEffectTakeLayer(DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectFill(const RECT *Rect, const FLOAT Color[4], DWM_EFFECT_IMAGE *Out);
/* With a color the result is a shadow */
BOOL DwmEffectBlur(const DWM_EFFECT_IMAGE *In, FLOAT Deviation, BOOL HardBorder, const FLOAT *Color,
                   const RECT *Limit, DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectMatrix(const DWM_EFFECT_IMAGE *In, const FLOAT Matrix[20], BOOL Straight, BOOL Clamp,
                     DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectBrightness(const DWM_EFFECT_IMAGE *In, const FLOAT White[2], const FLOAT Black[2], DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectTable(const DWM_EFFECT_IMAGE *In, const FLOAT *const Tables[4], const ULONG Counts[4],
                    const BOOL Disabled[4], BOOL Clamp, DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectComposite(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, ULONG Mode, const RECT *Rect,
                        DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectBlend(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, ULONG Mode, const RECT *Rect,
                    DWM_EFFECT_IMAGE *Out);
BOOL DwmEffectArithmetic(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, const FLOAT Factors[4],
                         BOOL Clamp, const RECT *Rect, DWM_EFFECT_IMAGE *Out);
/* Inverse takes a point of the result to one of the input */
BOOL DwmEffectAffine(const DWM_EFFECT_IMAGE *In, const FLOAT Inverse[9], BOOL Nearest, BOOL HardBorder,
                     const RECT *Rect, DWM_EFFECT_IMAGE *Out);

typedef struct _DWM_EFFECT_NOISE
{
    LONG OriginX, OriginY; /* where the coordinates of the noise are 0 */
    FLOAT Offset[2], Frequency[2], Size[2];
    ULONG Octaves, Seed;
    BOOL FractalSum, Stitchable;
} DWM_EFFECT_NOISE;

BOOL DwmEffectNoise(const DWM_EFFECT_NOISE *Noise, const RECT *Rect, DWM_EFFECT_IMAGE *Out);

/* Draws the picture where the visuals go */
BOOL DwmEffectShow(const DWM_EFFECT_IMAGE *Image, const DWM_VISUAL_CLIP_STACK *Clips, const RECT *Scissor,
                   FLOAT Opacity, FLOAT Z, ULONG Options);

#ifdef __cplusplus
}
#endif
