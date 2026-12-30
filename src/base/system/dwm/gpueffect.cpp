/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The pictures and shaders of DirectComposition filter effects
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windows.h>
#include <d3d11.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif

#include "gpueffect.h"
#include "gpud3d_internal.h"

namespace
{

const LONG kMaxExtent = 16384;
const LONG kNoiseSize = 256;
const FLOAT kMaxDeviation = 250.0f;
const DXGI_FORMAT kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

struct Slot
{
    DwmGpuTexture Image;
    ULONG References;
};

struct NoiseTable
{
    DwmGpuTexture Image;
    ULONG Seed;
};

Slot g_Slots[24];
NoiseTable g_Noise[4];
ULONG g_NextNoise;
DwmGpuTexture g_Tables;

LONG WidthOf(const RECT &Rect)
{
    return Rect.right - Rect.left;
}

LONG HeightOf(const RECT &Rect)
{
    return Rect.bottom - Rect.top;
}

DwmGpuTexture *ImageOf(const DWM_EFFECT_IMAGE *Image)
{
    if (Image->Slot < 0)
        return NULL;
    assert(Image->Slot < (LONG)ARRAYSIZE(g_Slots));
    assert(g_Slots[Image->Slot].References != 0);
    return &g_Slots[Image->Slot].Image;
}

ID3D11ShaderResourceView *ViewOf(const DWM_EFFECT_IMAGE *Image)
{
    DwmGpuTexture *Texture = ImageOf(Image);
    return Texture != NULL ? Texture->View : NULL;
}

BOOL Empty(DWM_EFFECT_IMAGE *Out)
{
    Out->Slot = -1;
    SetRectEmpty(&Out->Rect);
    return TRUE;
}

/* Takes the free slot whose texture fits best */
BOOL Acquire(const RECT &Rect, DWM_EFFECT_IMAGE *Out)
{
    LONG Width = (WidthOf(Rect) + 63) & ~63, Height = (HeightOf(Rect) + 63) & ~63, Best = -1;

    Empty(Out);
    if (IsRectEmpty(&Rect))
        return TRUE;
    if (Width > kMaxExtent || Height > kMaxExtent)
        return FALSE;
    for (LONG Index = 0; Index < (LONG)ARRAYSIZE(g_Slots); ++Index)
    {
        if (g_Slots[Index].References != 0)
            continue;
        const DwmGpuTexture &Image = g_Slots[Index].Image;
        if (Image.Width == Width && Image.Height == Height && Image.Format == kFormat)
        {
            Best = Index;
            break;
        }
        if (Best < 0 || Image.Resource == NULL)
            Best = Index;
    }
    if (Best < 0 || !DwmGpuInternalEnsureTexture(g_Slots[Best].Image, Width, Height, TRUE, kFormat))
        return FALSE;
    g_Slots[Best].References = 1;
    Out->Slot = Best;
    Out->Rect = Rect;
    return TRUE;
}

/* Where the target is in the input, and the size of the input */
void Place(FLOAT Out[4], const DWM_EFFECT_IMAGE *In, const RECT &Target)
{
    Out[0] = (FLOAT)(Target.left - In->Rect.left);
    Out[1] = (FLOAT)(Target.top - In->Rect.top);
    Out[2] = (FLOAT)WidthOf(In->Rect);
    Out[3] = (FLOAT)HeightOf(In->Rect);
}

BOOL Run(DWM_EFFECT_IMAGE *Out, DwmGpuShader Program, DwmGpuConstants &Data, ID3D11ShaderResourceView *Source,
         ID3D11ShaderResourceView *Backdrop = NULL, ID3D11ShaderResourceView *Aux = NULL)
{
    const RECT Clip = {0, 0, WidthOf(Out->Rect), HeightOf(Out->Rect)};
    DwmGpuTexture *Target = ImageOf(Out);

    if (Target == NULL)
        return TRUE;
    Data.Rectangle[0] = Data.Rectangle[1] = 0.0f;
    Data.Rectangle[2] = (FLOAT)Clip.right;
    Data.Rectangle[3] = (FLOAT)Clip.bottom;
    if (DwmGpuInternalDraw(*Target, Program, Clip, Data, Source, Backdrop, FALSE, FALSE, Aux))
        return TRUE;
    DwmEffectDrop(Out);
    return FALSE;
}

/* The generator, the lattice and the gradients of the reference code of feTurbulence in SVG 1.1 */
LONG NextRandom(LONG Seed)
{
    LONG Result = 16807 * (Seed % 127773) - 2836 * (Seed / 127773);
    return Result <= 0 ? Result + 2147483647 : Result;
}

DwmGpuTexture *NoiseFor(ULONG Seed)
{
    static FLOAT Texels[3][kNoiseSize][4];
    LONG Lattice[kNoiseSize];
    LONG Random = (LONG)Seed;

    for (ULONG Index = 0; Index < ARRAYSIZE(g_Noise); ++Index)
        if (g_Noise[Index].Image.View != NULL && g_Noise[Index].Seed == Seed)
            return &g_Noise[Index].Image;

    if (Random <= 0)
        Random = -(Random % 2147483646) + 1;
    if (Random > 2147483646)
        Random = 2147483646;
    ZeroMemory(Texels, sizeof(Texels));
    for (LONG Channel = 0; Channel < 4; ++Channel)
    {
        for (LONG Index = 0; Index < kNoiseSize; ++Index)
        {
            FLOAT *Gradient = &Texels[Channel / 2][Index][2 * (Channel % 2)];
            FLOAT Length;

            Lattice[Index] = Index;
            for (LONG Axis = 0; Axis < 2; ++Axis)
            {
                Random = NextRandom(Random);
                Gradient[Axis] = (FLOAT)(Random % (2 * kNoiseSize) - kNoiseSize) / kNoiseSize;
            }
            Length = sqrtf(Gradient[0] * Gradient[0] + Gradient[1] * Gradient[1]);
            if (Length > 0.0f)
            {
                Gradient[0] /= Length;
                Gradient[1] /= Length;
            }
        }
    }
    for (LONG Index = kNoiseSize - 1; Index > 0; --Index)
    {
        LONG Kept = Lattice[Index], Other;

        Random = NextRandom(Random);
        Other = Random % kNoiseSize;
        Lattice[Index] = Lattice[Other];
        Lattice[Other] = Kept;
    }
    for (LONG Index = 0; Index < kNoiseSize; ++Index)
        Texels[2][Index][0] = (FLOAT)Lattice[Index];

    NoiseTable &Table = g_Noise[g_NextNoise];
    g_NextNoise = (g_NextNoise + 1) % ARRAYSIZE(g_Noise);
    if (!DwmGpuInternalCreateTexture(Table.Image, kNoiseSize, 3, FALSE, (const BYTE *)Texels, sizeof(Texels[0]),
                                     DXGI_FORMAT_R32G32B32A32_FLOAT))
        return NULL;
    Table.Seed = Seed;
    return &Table.Image;
}

/* A stitched noise repeats a whole number of times in its size */
FLOAT StitchedFrequency(FLOAT Frequency, FLOAT Size)
{
    FLOAT Low, High;

    if (Frequency == 0.0f)
        return Frequency;
    Low = floorf(Size * Frequency) / Size;
    High = ceilf(Size * Frequency) / Size;
    return Low > 0.0f && Frequency / Low < High / Frequency ? Low : High;
}

FLOAT FilmDensity(FLOAT Exposure)
{
    const FLOAT A = 42.0f, B = 380.0f, C = B * B / (4.0f * A);
    return (A * Exposure * Exposure + B * Exposure + C) / 255.0f;
}

FLOAT FilmExposure(FLOAT Density)
{
    const FLOAT A = 42.0f, B = 380.0f;
    return -B / (2.0f * A) + sqrtf(max(255.0f * Density / A, 0.0f));
}

BOOL RunPair(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, FLOAT Kind, ULONG Mode,
             const FLOAT *Factors, BOOL Clamp, const RECT *Rect, DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};

    if (!Acquire(*Rect, Out))
        return FALSE;
    Place(Data.ClientRect, Backdrop, *Rect);
    Place(Data.CaptureRect, Source, *Rect);
    Data.Taps[0][0] = Kind;
    Data.Taps[0][1] = (FLOAT)Mode;
    Data.Taps[0][2] = (FLOAT)(Clamp != FALSE);
    if (Factors != NULL)
        memcpy(Data.Taps[1], Factors, sizeof(Data.Taps[1]));
    Data.Taps[2][0] = (FLOAT)Rect->left;
    Data.Taps[2][1] = (FLOAT)Rect->top;
    return Run(Out, DwmShaderEffectPair, Data, ViewOf(Backdrop), ViewOf(Source));
}

} // namespace

extern "C" void
DwmEffectHold(const DWM_EFFECT_IMAGE *Image)
{
    if (ImageOf(Image) != NULL)
        ++g_Slots[Image->Slot].References;
}

extern "C" void
DwmEffectDrop(DWM_EFFECT_IMAGE *Image)
{
    if (ImageOf(Image) != NULL)
        --g_Slots[Image->Slot].References;
    Empty(Image);
}

extern "C" void
DwmEffectResetResources(void)
{
    for (ULONG Index = 0; Index < ARRAYSIZE(g_Slots); ++Index)
    {
        assert(g_Slots[Index].References == 0);
        g_Slots[Index].Image.Reset();
    }
    for (ULONG Index = 0; Index < ARRAYSIZE(g_Noise); ++Index)
        g_Noise[Index].Image.Reset();
    g_Tables.Reset();
}

extern "C" BOOL
DwmEffectTakeLayer(DWM_EFFECT_IMAGE *Out)
{
    RECT Bounds;
    LONG Free = -1;

    Empty(Out);
    /* A slot that held the texture of a layer before spares both a new one each frame */
    for (LONG Index = 0; Index < (LONG)ARRAYSIZE(g_Slots); ++Index)
        if (g_Slots[Index].References == 0 &&
            (Free < 0 || (g_Slots[Free].Image.Format == kFormat && g_Slots[Index].Image.Format != kFormat)))
            Free = Index;
    if (!DwmGpuInternalTakeLayer(Free < 0 ? NULL : &g_Slots[Free].Image, &Bounds))
        return FALSE;
    g_Slots[Free].References = 1;
    Out->Slot = Free;
    Out->Rect = Bounds;
    return TRUE;
}

extern "C" BOOL
DwmEffectFill(const RECT *Rect, const FLOAT Color[4], DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};

    if (!Acquire(*Rect, Out))
        return FALSE;
    memcpy(Data.Brush, Color, sizeof(Data.Brush));
    return Run(Out, DwmShaderSolid, Data, NULL);
}

extern "C" BOOL
DwmEffectBlur(const DWM_EFFECT_IMAGE *In, FLOAT Deviation, BOOL HardBorder, const FLOAT *Color, const RECT *Limit,
              DWM_EFFECT_IMAGE *Out)
{
    DWM_EFFECT_IMAGE Steps[3];
    DwmGpuConstants Data = {};
    RECT Rect = In->Rect, Near = *Limit, Small;
    LONG Scale, Reach;
    BOOL Ok;

    Empty(Out);
    if (IsRectEmpty(&Rect) || !(Deviation >= 0.0f))
        return TRUE;
    Deviation = min(Deviation, kMaxDeviation);
    Reach = (LONG)ceilf(3.0f * Deviation);
    if (!HardBorder)
        InflateRect(&Rect, Reach, Reach);
    InflateRect(&Near, Reach, Reach);
    if (!IntersectRect(&Rect, &Rect, &Near))
        return TRUE;
    if (Deviation == 0.0f && Color == NULL)
    {
        DwmEffectHold(In);
        *Out = *In;
        return TRUE;
    }

    /* A wide blur runs on a smaller picture; making it and enlarging the result blur by Scale / 2 */
    Scale = max((LONG)(Deviation / 3.0f), 1);
    if (Scale > 1)
        Deviation = sqrtf(Deviation * Deviation - Scale * Scale / 4.0f) / Scale;
    SetRect(&Small, 0, 0, (WidthOf(Rect) + Scale - 1) / Scale, (HeightOf(Rect) + Scale - 1) / Scale);
    for (ULONG Index = 0; Index < ARRAYSIZE(Steps); ++Index)
        Empty(&Steps[Index]);

    const DWM_EFFECT_IMAGE *From = In;
    Place(Data.ClientRect, In, Rect);
    Data.Taps[1][0] = (FLOAT)Scale;
    Data.Taps[1][1] = (FLOAT)(HardBorder != FALSE);
    if (Color != NULL)
        memcpy(Data.Taps[2], Color, sizeof(Data.Taps[2]));
    Ok = TRUE;
    if (Scale > 1)
    {
        Data.Taps[1][3] = 1.0f;
        Ok = Acquire(Small, &Steps[0]) && Run(&Steps[0], DwmShaderEffectBlur, Data, ViewOf(In));
        From = &Steps[0];
        Data.Taps[1][3] = 0.0f;
        Place(Data.ClientRect, From, Small);
    }
    Data.Taps[0][0] = 1.0f;
    Data.Taps[0][2] = ceilf(3.0f * Deviation);
    Data.Taps[0][3] = Deviation;
    assert(Data.Taps[0][2] <= 32.0f);
    Ok = Ok && Acquire(Small, &Steps[1]) && Run(&Steps[1], DwmShaderEffectBlur, Data, ViewOf(From));
    Data.Taps[0][0] = 0.0f;
    Data.Taps[0][1] = 1.0f;
    if (Ok)
        Place(Data.ClientRect, &Steps[1], Small);
    if (Scale > 1)
    {
        Ok = Ok && Acquire(Small, &Steps[2]) && Run(&Steps[2], DwmShaderEffectBlur, Data, ViewOf(&Steps[1]));
        Data.Taps[0][1] = 0.0f;
        Data.Taps[1][3] = 2.0f;
        From = &Steps[2];
    }
    else
    {
        From = &Steps[1];
    }
    Data.Taps[1][2] = (FLOAT)(Color != NULL);
    Ok = Ok && Acquire(Rect, Out) && Run(Out, DwmShaderEffectBlur, Data, ViewOf(From));
    for (ULONG Index = 0; Index < ARRAYSIZE(Steps); ++Index)
        DwmEffectDrop(&Steps[Index]);
    return Ok;
}

extern "C" BOOL
DwmEffectMatrix(const DWM_EFFECT_IMAGE *In, const FLOAT Matrix[20], BOOL Straight, BOOL Clamp, DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};

    if (!Acquire(In->Rect, Out))
        return FALSE;
    Place(Data.ClientRect, In, In->Rect);
    Data.Taps[0][1] = (FLOAT)(Straight != FALSE);
    Data.Taps[0][2] = (FLOAT)(Clamp != FALSE);
    memcpy(Data.Taps[1], Matrix, 20 * sizeof(FLOAT));
    return Run(Out, DwmShaderEffectColor, Data, ViewOf(In));
}

extern "C" BOOL
DwmEffectBrightness(const DWM_EFFECT_IMAGE *In, const FLOAT White[2], const FLOAT Black[2], DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};
    const FLOAT Shift = FilmExposure(White[1]) - FilmExposure(White[0]);
    const FLOAT Elbow = 0.37f * FilmDensity(FilmExposure(1.0f) - Shift);
    const FLOAT Slope = Elbow > 0.0f ? FilmDensity(FilmExposure(Elbow) + Shift) / Elbow : 1.0f;
    const FLOAT Low = Black[0] >= Elbow ? FilmDensity(FilmExposure(Black[0]) + Shift) : Black[0] * Slope;
    const FLOAT Range = Low - White[1];

    if (!Acquire(In->Rect, Out))
        return FALSE;
    Place(Data.ClientRect, In, In->Rect);
    Data.Taps[0][0] = 2.0f;
    Data.Taps[0][1] = 1.0f;
    Data.Taps[1][0] = Shift;
    Data.Taps[1][1] = Elbow;
    Data.Taps[1][2] = Slope;
    Data.Taps[1][3] = fabsf(Range) > 1e-5f ? (Black[1] - White[1]) / Range : 1.0f;
    Data.Taps[2][0] = White[1];
    return Run(Out, DwmShaderEffectColor, Data, ViewOf(In));
}

extern "C" BOOL
DwmEffectTable(const DWM_EFFECT_IMAGE *In, const FLOAT *const Tables[4], const ULONG Counts[4], const BOOL Disabled[4],
               BOOL Clamp, DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};
    ULONG Width = 2;
    FLOAT *Texels;
    BOOL Ok;

    Empty(Out);
    for (ULONG Channel = 0; Channel < 4; ++Channel)
    {
        assert(Counts[Channel] >= 2);
        Width = max(Width, Counts[Channel]);
        Data.Taps[1][Channel] = (FLOAT)Counts[Channel];
        Data.Taps[2][Channel] = (FLOAT)(Disabled[Channel] != FALSE);
    }
    Texels = (FLOAT *)calloc(Width, 4 * sizeof(FLOAT));
    if (Texels == NULL)
        return FALSE;
    for (ULONG Channel = 0; Channel < 4; ++Channel)
        for (ULONG Index = 0; Index < Counts[Channel]; ++Index)
            Texels[4 * Index + Channel] = Tables[Channel][Index];
    Ok = DwmGpuInternalCreateTexture(g_Tables, Width, 1, FALSE, (const BYTE *)Texels, Width * 4 * sizeof(FLOAT),
                                     DXGI_FORMAT_R32G32B32A32_FLOAT);
    free(Texels);
    if (!Ok || !Acquire(In->Rect, Out))
        return FALSE;
    Place(Data.ClientRect, In, In->Rect);
    Data.Taps[0][0] = 1.0f;
    Data.Taps[0][1] = 1.0f;
    Data.Taps[0][2] = (FLOAT)(Clamp != FALSE);
    return Run(Out, DwmShaderEffectColor, Data, ViewOf(In), NULL, g_Tables.View);
}

extern "C" BOOL
DwmEffectComposite(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, ULONG Mode, const RECT *Rect,
                   DWM_EFFECT_IMAGE *Out)
{
    return RunPair(Backdrop, Source, 0.0f, Mode, NULL, FALSE, Rect, Out);
}

extern "C" BOOL
DwmEffectBlend(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, ULONG Mode, const RECT *Rect,
               DWM_EFFECT_IMAGE *Out)
{
    return RunPair(Backdrop, Source, 1.0f, Mode, NULL, FALSE, Rect, Out);
}

extern "C" BOOL
DwmEffectArithmetic(const DWM_EFFECT_IMAGE *Backdrop, const DWM_EFFECT_IMAGE *Source, const FLOAT Factors[4], BOOL Clamp,
                    const RECT *Rect, DWM_EFFECT_IMAGE *Out)
{
    return RunPair(Backdrop, Source, 2.0f, 0, Factors, Clamp, Rect, Out);
}

extern "C" BOOL
DwmEffectAffine(const DWM_EFFECT_IMAGE *In, const FLOAT Inverse[9], BOOL Nearest, BOOL HardBorder, const RECT *Rect,
                DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};

    if (!Acquire(*Rect, Out))
        return FALSE;
    Place(Data.ClientRect, In, In->Rect);
    Data.Taps[0][0] = (FLOAT)Rect->left;
    Data.Taps[0][1] = (FLOAT)Rect->top;
    Data.Taps[0][2] = (FLOAT)(Nearest != FALSE);
    Data.Taps[0][3] = (FLOAT)(HardBorder != FALSE);
    for (ULONG Row = 0; Row < 3; ++Row)
        memcpy(Data.Taps[1 + Row], &Inverse[3 * Row], 3 * sizeof(FLOAT));
    Data.Taps[4][0] = (FLOAT)In->Rect.left;
    Data.Taps[4][1] = (FLOAT)In->Rect.top;
    return Run(Out, DwmShaderEffectAffine, Data, ViewOf(In));
}

extern "C" BOOL
DwmEffectNoise(const DWM_EFFECT_NOISE *Noise, const RECT *Rect, DWM_EFFECT_IMAGE *Out)
{
    DwmGpuConstants Data = {};
    FLOAT Frequency[2] = {Noise->Frequency[0], Noise->Frequency[1]};
    DwmGpuTexture *Table = NoiseFor(Noise->Seed);

    Empty(Out);
    if (Table == NULL || !Acquire(*Rect, Out))
        return FALSE;
    if (Noise->Stitchable && Noise->Size[0] > 0.0f && Noise->Size[1] > 0.0f)
    {
        Data.Taps[1][2] = 1.0f;
        for (ULONG Axis = 0; Axis < 2; ++Axis)
        {
            Frequency[Axis] = StitchedFrequency(Frequency[Axis], Noise->Size[Axis]);
            Data.Taps[2][Axis] = floorf(Noise->Size[Axis] * Frequency[Axis] + 0.5f);
            Data.Taps[2][2 + Axis] = floorf(Noise->Offset[Axis] * Frequency[Axis]) + Data.Taps[2][Axis];
        }
    }
    Data.Taps[0][0] = (FLOAT)(Rect->left - Noise->OriginX);
    Data.Taps[0][1] = (FLOAT)(Rect->top - Noise->OriginY);
    Data.Taps[0][2] = Frequency[0];
    Data.Taps[0][3] = Frequency[1];
    Data.Taps[1][0] = (FLOAT)min(max(Noise->Octaves, 1u), 16u);
    Data.Taps[1][1] = (FLOAT)(Noise->FractalSum != FALSE);
    return Run(Out, DwmShaderEffectNoise, Data, NULL, NULL, Table->View);
}

extern "C" BOOL
DwmEffectShow(const DWM_EFFECT_IMAGE *Image, const DWM_VISUAL_CLIP_STACK *Clips, const RECT *Scissor, FLOAT Opacity,
              FLOAT Z, ULONG Options)
{
    DwmGpuTexture *Texture = ImageOf(Image);

    return Texture == NULL ||
           DwmGpuInternalShowPicture(*Texture, Image->Rect, Clips, *Scissor, Opacity, Z, Options);
}
