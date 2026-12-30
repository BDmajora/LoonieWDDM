/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Retained server-side DirectComposition visual tree engine
 * COPYRIGHT:   Copyright 2026 Earzu Chan <contact@earzuchan.me>
 */

#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <libernt/dwmframe.h>
#include <libernt/ntdcomp.h>
#include <dcomptypes.h>

#include "visualtree.h"
#include "gpueffect.h"
#include "dcompdetach.h"

extern "C" DWORD_PTR NTAPI NtUserCallOneParam(DWORD_PTR Param, DWORD Routine);

namespace
{

const FLOAT kPi = 3.14159265358979323846f;
const ULONG kMaxVisualDepth = 64;
const ULONG kMaxTransformDepth = 16;
const ULONG kInherit = 0xffffffff;

struct Matrix4x4
{
    FLOAT M[16];
};

Matrix4x4 MatIdentity()
{
    Matrix4x4 R = {};
    R.M[0] = R.M[5] = R.M[10] = R.M[15] = 1.0f;
    return R;
}

Matrix4x4 MatTranslate(FLOAT X, FLOAT Y, FLOAT Z)
{
    Matrix4x4 R = MatIdentity();
    R.M[12] = X;
    R.M[13] = Y;
    R.M[14] = Z;
    return R;
}

Matrix4x4 MatFrom2D(const FLOAT A[6])
{
    Matrix4x4 R = MatIdentity();
    R.M[0] = A[0]; R.M[1] = A[1];
    R.M[4] = A[2]; R.M[5] = A[3];
    R.M[12] = A[4]; R.M[13] = A[5];
    return R;
}

Matrix4x4 MatMul(const Matrix4x4 &A, const Matrix4x4 &B)
{
    Matrix4x4 R = {};
    for (int Row = 0; Row < 4; ++Row)
    {
        for (int Col = 0; Col < 4; ++Col)
        {
            FLOAT Sum = 0.0f;
            for (int K = 0; K < 4; ++K)
                Sum += A.M[Row * 4 + K] * B.M[K * 4 + Col];
            R.M[Row * 4 + Col] = Sum;
        }
    }
    return R;
}

BOOL MatInvertClipHomography(const Matrix4x4 &M, FLOAT Out[16])
{
    FLOAT h00 = M.M[0], h01 = M.M[1], h02 = M.M[3];
    FLOAT h10 = M.M[4], h11 = M.M[5], h12 = M.M[7];
    FLOAT h20 = M.M[12], h21 = M.M[13], h22 = M.M[15];
    FLOAT g00 = h11 * h22 - h12 * h21;
    FLOAT g10 = h12 * h20 - h10 * h22;
    FLOAT g20 = h10 * h21 - h11 * h20;
    FLOAT Det = h00 * g00 + h01 * g10 + h02 * g20;
    if (fabsf(Det) < 1e-8f)
        return FALSE;
    FLOAT InvDet = 1.0f / Det;
    Matrix4x4 Inv = MatIdentity();
    Inv.M[0] = g00 * InvDet;
    Inv.M[1] = (h02 * h21 - h01 * h22) * InvDet;
    Inv.M[2] = (h01 * h12 - h02 * h11) * InvDet;
    Inv.M[4] = g10 * InvDet;
    Inv.M[5] = (h00 * h22 - h02 * h20) * InvDet;
    Inv.M[6] = (h02 * h10 - h00 * h12) * InvDet;
    Inv.M[12] = g20 * InvDet;
    Inv.M[13] = (h01 * h20 - h00 * h21) * InvDet;
    Inv.M[14] = (h00 * h11 - h01 * h10) * InvDet;
    memcpy(Out, Inv.M, sizeof(Inv.M));
    return TRUE;
}

BOOL TransformPoint2D(const Matrix4x4 &M, FLOAT X, FLOAT Y, FLOAT *OutX, FLOAT *OutY)
{
    FLOAT W = X * M.M[3] + Y * M.M[7] + M.M[15];
    if (W <= 1e-4f)
        return FALSE;
    *OutX = (X * M.M[0] + Y * M.M[4] + M.M[12]) / W;
    *OutY = (X * M.M[1] + Y * M.M[5] + M.M[13]) / W;
    return TRUE;
}

RECT TransformBounds(const Matrix4x4 &M, FLOAT L, FLOAT T, FLOAT R, FLOAT B)
{
    FLOAT Xs[4], Ys[4];
    if (!TransformPoint2D(M, L, T, &Xs[0], &Ys[0]) ||
        !TransformPoint2D(M, R, T, &Xs[1], &Ys[1]) ||
        !TransformPoint2D(M, L, B, &Xs[2], &Ys[2]) ||
        !TransformPoint2D(M, R, B, &Xs[3], &Ys[3]))
    {
        RECT Wide = {-32768, -32768, 32767, 32767};
        return Wide;
    }
    FLOAT MinX = Xs[0], MaxX = Xs[0], MinY = Ys[0], MaxY = Ys[0];
    for (int i = 1; i < 4; ++i)
    {
        if (Xs[i] < MinX) MinX = Xs[i];
        if (Xs[i] > MaxX) MaxX = Xs[i];
        if (Ys[i] < MinY) MinY = Ys[i];
        if (Ys[i] > MaxY) MaxY = Ys[i];
    }
    RECT Rect;
    Rect.left = (LONG)floorf(MinX);
    Rect.top = (LONG)floorf(MinY);
    Rect.right = (LONG)ceilf(MaxX);
    Rect.bottom = (LONG)ceilf(MaxY);
    return Rect;
}

struct DCompResource
{
    UINT InternalId;
    UINT Type;

    /* Visual fields */
    FLOAT OffsetX, OffsetY, OffsetZ;
    FLOAT SizeX, SizeY;
    FLOAT Opacity;
    BOOL Visible;
    ULONG CompositeMode;
    ULONG InterpolationMode;
    ULONG BorderMode;
    UINT *Children;
    ULONG ChildCount;
    ULONG ChildCapacity;
    UINT ContentRef;
    UINT ClipRef;
    UINT TransformRef;
    UINT EffectRef;
    UINT TransformParentRef;
    BOOL HasInlineClip;
    FLOAT InlineClip[4];
    UINT InlineTransformCount;
    FLOAT InlineTransform[16];

    /* Target fields */
    ULONGLONG TargetWindow;
    ULONG TargetTopmost;
    ULONG TargetBindingId;
    UINT TargetRootRef;
    BOOL TargetDetached;

    /* Surface fields */
    ULONGLONG SurfaceToken;

    /* Shared visual and shared target fields */
    ULONGLONG SharedToken;

    /* The input sink of a visual */
    ULONGLONG InputSink;

    /* DCOMP_PARAM_* of visuals, clips, transforms and effects */
    UINT *Parameters;
    UINT ParameterCount;

    /* The members of a transform group and the inputs of an effect */
    UINT *List;
    UINT ListCount;

    /* EffectGroup fields */
    FLOAT EffectOpacity;
    FLOAT EffectBlurRadius;
    FLOAT EffectTint[4];
    ULONG EffectMode;
    FLOAT EffectSaturation;
    UINT EffectTransform3DRef;

    /* Animation fields */
    UINT AnimTargetId;
    UINT AnimTargetProp;
    ULONGLONG AnimBeginNs;
    ULONGLONG AnimEndNs;
    UINT AnimFlags;
    UINT AnimSegCount;
    DCOMP_ANIM_SEGMENT AnimSegments[DCOMP_ANIM_MAX_SEGMENTS];
    ULONGLONG AnimStartQpc;
    BOOL AnimActive;
};

struct DCompChannel
{
    UINT ChannelId;
    DCompResource *Resources;
    ULONG Count;
    ULONG Capacity;
};

struct DCompSurfaceEntry
{
    DWM_VISUAL_SURFACE_DESC Desc;
    BOOL HasData;
    BOOL HasRetained;
    BOOL Destroyed;
    BOOL Orphaned;        /* its producer is gone, but a composition surface still shows the last picture */
    ULONGLONG BoundToken; /* the composition surface it is bound to */
    ULONGLONG PendingReleaseUpdateId;
};

struct VisualTreeState
{
    DCompChannel *Channels;
    ULONG ChannelCount;
    ULONG ChannelCapacity;

    DCompSurfaceEntry *Surfaces;
    ULONG SurfaceCount;
    ULONG SurfaceCapacity;

    BYTE *PullBuffer;
    ULONG PullBufferSize;

    /* The input regions the kernel has, and those of the frame in progress */
    DWM_DCOMP_INPUT_REGION *InputRegions;
    ULONG InputRegionCount;
    DWM_DCOMP_INPUT_REGION *NextRegions;
    ULONG NextRegionCount;
    ULONG NextRegionCapacity;
    ULONGLONG QpcFreq;
};

VisualTreeState g_Tree;

FLOAT BitsToFloat(UINT Bits)
{
    FLOAT V;
    memcpy(&V, &Bits, sizeof(V));
    return V;
}

DCompChannel *FindChannel(UINT ChannelId)
{
    for (ULONG i = 0; i < g_Tree.ChannelCount; ++i)
        if (g_Tree.Channels[i].ChannelId == ChannelId)
            return &g_Tree.Channels[i];
    return NULL;
}

DCompChannel *EnsureChannel(UINT ChannelId)
{
    DCompChannel *Ch = FindChannel(ChannelId);
    if (Ch != NULL)
        return Ch;
    if (g_Tree.ChannelCount == g_Tree.ChannelCapacity)
    {
        ULONG NewCap = g_Tree.ChannelCapacity ? g_Tree.ChannelCapacity * 2 : 16;
        DCompChannel *NewArr = (DCompChannel *)realloc(g_Tree.Channels, NewCap * sizeof(DCompChannel));
        if (NewArr == NULL)
            return NULL;
        g_Tree.Channels = NewArr;
        g_Tree.ChannelCapacity = NewCap;
    }
    Ch = &g_Tree.Channels[g_Tree.ChannelCount++];
    ZeroMemory(Ch, sizeof(*Ch));
    Ch->ChannelId = ChannelId;
    return Ch;
}

void FreeResource(DCompResource *Res)
{
    free(Res->Children);
    free(Res->Parameters);
    free(Res->List);
    Res->Children = Res->Parameters = Res->List = NULL;
    Res->ParameterCount = Res->ListCount = 0;
    Res->ChildCount = Res->ChildCapacity = 0;
}

void RemoveChannel(UINT ChannelId)
{
    for (ULONG i = 0; i < g_Tree.ChannelCount; ++i)
    {
        if (g_Tree.Channels[i].ChannelId == ChannelId)
        {
            DCompChannel *Ch = &g_Tree.Channels[i];
            for (ULONG j = 0; j < Ch->Count; ++j)
                FreeResource(&Ch->Resources[j]);
            free(Ch->Resources);
            if (i + 1 < g_Tree.ChannelCount)
                g_Tree.Channels[i] = g_Tree.Channels[g_Tree.ChannelCount - 1];
            --g_Tree.ChannelCount;
            return;
        }
    }
}

DCompResource *FindResource(DCompChannel *Ch, UINT InternalId)
{
    if (Ch == NULL || InternalId == 0)
        return NULL;
    for (ULONG i = 0; i < Ch->Count; ++i)
        if (Ch->Resources[i].InternalId == InternalId)
            return &Ch->Resources[i];
    return NULL;
}

DCompResource *CreateResource(DCompChannel *Ch, UINT InternalId, UINT Type)
{
    DCompResource *Res = FindResource(Ch, InternalId);
    if (Res != NULL)
        return Res;
    if (Ch->Count == Ch->Capacity)
    {
        ULONG NewCap = Ch->Capacity ? Ch->Capacity * 2 : 32;
        DCompResource *NewArr = (DCompResource *)realloc(Ch->Resources, NewCap * sizeof(DCompResource));
        if (NewArr == NULL)
            return NULL;
        Ch->Resources = NewArr;
        Ch->Capacity = NewCap;
    }
    Res = &Ch->Resources[Ch->Count++];
    ZeroMemory(Res, sizeof(*Res));
    Res->InternalId = InternalId;
    Res->Type = Type;
    Res->Opacity = 1.0f;
    Res->Visible = TRUE;
    Res->CompositeMode = Res->InterpolationMode = Res->BorderMode = kInherit;
    Res->EffectOpacity = 1.0f;
    Res->EffectSaturation = 1.0f;
    return Res;
}

FLOAT Parameter(const DCompResource *Res, UINT Index)
{
    return Index < Res->ParameterCount ? BitsToFloat(Res->Parameters[Index]) : 0.0f;
}

UINT ParameterValue(const DCompResource *Res, UINT Index, UINT Missing)
{
    return Index < Res->ParameterCount ? Res->Parameters[Index] : Missing;
}

BOOL SetParameters(DCompResource *Res, UINT First, UINT Count, const UINT *Values)
{
    if (Count == 0 || Count > DCOMP_MAX_PARAMETERS || First > DCOMP_MAX_PARAMETERS - Count)
        return FALSE;
    if (First + Count > Res->ParameterCount)
    {
        UINT *Grown = (UINT *)realloc(Res->Parameters, (First + Count) * sizeof(UINT));
        if (Grown == NULL)
            return FALSE;
        ZeroMemory(Grown + Res->ParameterCount, (First + Count - Res->ParameterCount) * sizeof(UINT));
        Res->Parameters = Grown;
        Res->ParameterCount = First + Count;
    }
    memcpy(&Res->Parameters[First], Values, Count * sizeof(UINT));
    return TRUE;
}

void SetList(DCompResource *Res, UINT Count, const UINT *Members)
{
    UINT *List = NULL;

    if (Count != 0)
    {
        List = (UINT *)malloc(Count * sizeof(UINT));
        if (List == NULL)
            Count = 0;
        else
            memcpy(List, Members, Count * sizeof(UINT));
    }
    free(Res->List);
    Res->List = List;
    Res->ListCount = Count;
}

/* The rotation of a row vector around an axis that need not be normal */
Matrix4x4 MatRotate(FLOAT Degrees, FLOAT X, FLOAT Y, FLOAT Z)
{
    Matrix4x4 R = MatIdentity();
    FLOAT Length = sqrtf(X * X + Y * Y + Z * Z);
    FLOAT Angle = Degrees * (kPi / 180.0f);
    FLOAT C = cosf(Angle), S = sinf(Angle);

    if (!(Length > 0.0f))
    {
        R.M[0] = R.M[5] = R.M[10] = 0.0f;
        return R;
    }
    X /= Length;
    Y /= Length;
    Z /= Length;
    R.M[0] = C + X * X * (1.0f - C);
    R.M[1] = X * Y * (1.0f - C) + Z * S;
    R.M[2] = X * Z * (1.0f - C) - Y * S;
    R.M[4] = X * Y * (1.0f - C) - Z * S;
    R.M[5] = C + Y * Y * (1.0f - C);
    R.M[6] = Y * Z * (1.0f - C) + X * S;
    R.M[8] = X * Z * (1.0f - C) + Y * S;
    R.M[9] = Y * Z * (1.0f - C) - X * S;
    R.M[10] = C + Z * Z * (1.0f - C);
    return R;
}

Matrix4x4 MatAround(const Matrix4x4 &M, FLOAT X, FLOAT Y, FLOAT Z)
{
    return MatMul(MatMul(MatTranslate(-X, -Y, -Z), M), MatTranslate(X, Y, Z));
}

Matrix4x4 EvaluateTransformMatrix(DCompChannel *Ch, const DCompResource *Res, ULONG Depth)
{
    FLOAT P[DCOMP_PARAM_TRANSFORM_COUNT - DCOMP_PARAM_TRANSFORM_VALUES];
    Matrix4x4 R = MatIdentity();

    if (Res == NULL || Depth >= kMaxTransformDepth)
        return R;
    for (UINT i = 0; i < ARRAYSIZE(P); ++i)
        P[i] = Parameter(Res, DCOMP_PARAM_TRANSFORM_VALUES + i);
    switch (ParameterValue(Res, DCOMP_PARAM_TRANSFORM_KIND, 0))
    {
        case DCOMP_TRANSFORM_MATRIX:
            return MatFrom2D(P);
        case DCOMP_TRANSFORM_TRANSLATE:
            return MatTranslate(P[0], P[1], 0.0f);
        case DCOMP_TRANSFORM_SCALE:
            R.M[0] = P[0];
            R.M[5] = P[1];
            return MatAround(R, P[2], P[3], 0.0f);
        case DCOMP_TRANSFORM_ROTATE:
            return MatAround(MatRotate(P[0], 0.0f, 0.0f, 1.0f), P[1], P[2], 0.0f);
        case DCOMP_TRANSFORM_SKEW:
            R.M[4] = tanf(P[0] * (kPi / 180.0f));
            R.M[1] = tanf(P[1] * (kPi / 180.0f));
            return MatAround(R, P[2], P[3], 0.0f);
        case DCOMP_TRANSFORM_MATRIX_3D:
            memcpy(R.M, P, sizeof(R.M));
            return R;
        case DCOMP_TRANSFORM_TRANSLATE_3D:
            return MatTranslate(P[0], P[1], P[2]);
        case DCOMP_TRANSFORM_SCALE_3D:
            R.M[0] = P[0];
            R.M[5] = P[1];
            R.M[10] = P[2];
            return MatAround(R, P[3], P[4], P[5]);
        case DCOMP_TRANSFORM_ROTATE_3D:
            return MatAround(MatRotate(P[0], P[1], P[2], P[3]), P[4], P[5], P[6]);
        case DCOMP_TRANSFORM_GROUP:
        case DCOMP_TRANSFORM_GROUP_3D:
            for (UINT i = 0; i < Res->ListCount; ++i)
            {
                const DCompResource *Member = FindResource(Ch, Res->List[i]);
                if (Member != NULL && (Member->Type == DCOMP_RESOURCE_TRANSFORM_2D ||
                                       Member->Type == DCOMP_RESOURCE_TRANSFORM_3D))
                    R = MatMul(R, EvaluateTransformMatrix(Ch, Member, Depth + 1));
            }
            return R;
        default:
            return R;
    }
}

void CancelTargetAnimations(DCompChannel *Ch, UINT TargetId, UINT PropMin, UINT PropMax)
{
    if (Ch == NULL || TargetId == 0)
        return;
    for (ULONG i = 0; i < Ch->Count; ++i)
    {
        DCompResource *Anim = &Ch->Resources[i];
        if (Anim->Type == DCOMP_RESOURCE_ANIMATION && Anim->AnimActive &&
            Anim->AnimTargetId == TargetId &&
            Anim->AnimTargetProp >= PropMin && Anim->AnimTargetProp <= PropMax)
        {
            Anim->AnimActive = FALSE;
        }
    }
}

void ReleaseResource(DCompChannel *Ch, UINT InternalId)
{
    if (Ch == NULL)
        return;
    for (ULONG i = 0; i < Ch->Count; ++i)
    {
        if (Ch->Resources[i].InternalId == InternalId)
        {
            FreeResource(&Ch->Resources[i]);
            if (i + 1 < Ch->Count)
                Ch->Resources[i] = Ch->Resources[Ch->Count - 1];
            --Ch->Count;
            return;
        }
    }
}

void InsertChild(DCompResource *Parent, UINT ChildId, UINT PrevId, BOOL InsertAfter)
{
    if (Parent == NULL || ChildId == 0)
        return;
    if (Parent->ChildCount == Parent->ChildCapacity)
    {
        ULONG NewCap = Parent->ChildCapacity ? Parent->ChildCapacity * 2 : 8;
        UINT *NewArr = (UINT *)realloc(Parent->Children, NewCap * sizeof(UINT));
        if (NewArr == NULL)
            return;
        Parent->Children = NewArr;
        Parent->ChildCapacity = NewCap;
    }
    ULONG Pos = Parent->ChildCount;
    if (PrevId != 0)
    {
        for (ULONG i = 0; i < Parent->ChildCount; ++i)
        {
            if (Parent->Children[i] == PrevId)
            {
                Pos = InsertAfter ? i + 1 : i;
                break;
            }
        }
    }
    else if (!InsertAfter)
    {
        Pos = 0;
    }
    if (Pos < Parent->ChildCount)
        memmove(&Parent->Children[Pos + 1], &Parent->Children[Pos], (Parent->ChildCount - Pos) * sizeof(UINT));
    Parent->Children[Pos] = ChildId;
    ++Parent->ChildCount;
}

DCompSurfaceEntry *FindSurface(ULONGLONG Token)
{
    for (ULONG i = 0; i < g_Tree.SurfaceCount; ++i)
        if (g_Tree.Surfaces[i].Desc.SurfaceToken == Token)
            return &g_Tree.Surfaces[i];
    return NULL;
}

DCompSurfaceEntry *EnsureSurface(ULONGLONG Token)
{
    DCompSurfaceEntry *S = FindSurface(Token);
    if (S != NULL)
        return S;
    if (g_Tree.SurfaceCount == g_Tree.SurfaceCapacity)
    {
        ULONG NewCap = g_Tree.SurfaceCapacity ? g_Tree.SurfaceCapacity * 2 : 32;
        DCompSurfaceEntry *NewArr = (DCompSurfaceEntry *)realloc(g_Tree.Surfaces, NewCap * sizeof(DCompSurfaceEntry));
        if (NewArr == NULL)
            return NULL;
        g_Tree.Surfaces = NewArr;
        g_Tree.SurfaceCapacity = NewCap;
    }
    S = &g_Tree.Surfaces[g_Tree.SurfaceCount++];
    ZeroMemory(S, sizeof(*S));
    S->Desc.SurfaceToken = Token;
    return S;
}

/* The surface with the picture of a surface resource */
const DCompSurfaceEntry *ShownSurface(const DCompResource *Res)
{
    const DCompSurfaceEntry *Shown = NULL;

    if (Res == NULL || Res->Type != DCOMP_RESOURCE_SURFACE)
        return NULL;
    if (Res->SurfaceToken != 0)
        Shown = FindSurface(Res->SurfaceToken);
    for (ULONG i = 0; Res->SharedToken != 0 && i < g_Tree.SurfaceCount; ++i)
    {
        const DCompSurfaceEntry *S = &g_Tree.Surfaces[i];
        if (S->BoundToken == Res->SharedToken && (S->HasData || S->HasRetained) && !S->Destroyed &&
            (Shown == NULL || Shown->Orphaned))
            Shown = S;
    }
    return Shown != NULL && (Shown->HasData || Shown->HasRetained) && !Shown->Destroyed ? Shown : NULL;
}

BOOL IsBoundTokenShown(ULONGLONG Token)
{
    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
        for (ULONG r = 0; r < g_Tree.Channels[c].Count; ++r)
            if (g_Tree.Channels[c].Resources[r].Type == DCOMP_RESOURCE_SURFACE &&
                g_Tree.Channels[c].Resources[r].SharedToken == Token)
                return TRUE;
    return FALSE;
}

void ApplySurfaceUpdate(const DWM_DCOMP_SURFACE_UPDATE_RECORD *Rec)
{
    DCompSurfaceEntry *S = EnsureSurface(Rec->SurfaceToken);
    if (S == NULL)
        return;
    S->BoundToken = Rec->BoundToken;

    if (Rec->Flags & DWM_DCOMP_SURFACE_DESTROYED)
    {
        S->Orphaned = S->BoundToken != 0 && (S->HasData || S->HasRetained) && IsBoundTokenShown(S->BoundToken) &&
                      DwmD3dVisualRetainSurface(S->Desc.SurfaceToken, S->Desc.SurfaceToken);
        S->Destroyed = !S->Orphaned;
        S->PendingReleaseUpdateId = Rec->UpdateId ? Rec->UpdateId : (S->HasData ? S->Desc.UpdateId : 0);
        S->HasData = FALSE;
        S->HasRetained = S->Orphaned;
        S->Desc.GlobalShare = 0;
        return;
    }

    if (Rec->Flags & DWM_DCOMP_SURFACE_CLEAR)
    {
        if ((S->HasData || S->HasRetained) && !S->Destroyed &&
            DwmD3dVisualRetainSurface(S->Desc.SurfaceToken, S->Desc.SurfaceToken))
        {
            S->HasRetained = TRUE;
        }
        else
        {
            S->HasRetained = FALSE;
        }
        if (S->HasData && S->Desc.UpdateId > S->PendingReleaseUpdateId)
            S->PendingReleaseUpdateId = S->Desc.UpdateId;
        if (Rec->UpdateId > S->PendingReleaseUpdateId)
            S->PendingReleaseUpdateId = Rec->UpdateId;
        S->HasData = FALSE;
        S->Desc.GlobalShare = 0;
        return;
    }

    if (S->HasData && S->Desc.UpdateId != 0 && S->Desc.UpdateId < Rec->UpdateId)
    {
        if (S->Desc.UpdateId > S->PendingReleaseUpdateId)
            S->PendingReleaseUpdateId = S->Desc.UpdateId;
    }
    S->Desc.SurfaceToken = Rec->SurfaceToken;
    S->Desc.AdapterLuid = Rec->AdapterLuid;
    S->Desc.GlobalShare = Rec->GlobalShare;
    S->Desc.Generation = Rec->Generation;
    S->Desc.UpdateId = Rec->UpdateId;
    S->Desc.Width = Rec->Width;
    S->Desc.Height = Rec->Height;
    S->Desc.Format = Rec->Format;
    S->Desc.Flags = Rec->Flags;
    S->Desc.SourceWidth = Rec->SourceWidth;
    S->Desc.SourceHeight = Rec->SourceHeight;
    S->HasData = Rec->GlobalShare != 0 && Rec->Width != 0 && Rec->Height != 0;
    if (S->HasData)
        S->HasRetained = FALSE;
}

void ApplyTargetDetached(const DWM_DCOMP_TARGET_DETACHED_RECORD *Rec)
{
    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
    {
        DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Ch->Count; ++r)
        {
            DCompResource *Res = &Ch->Resources[r];
            if (Res->Type == DCOMP_RESOURCE_HWND_TARGET &&
                DwmDCompDetachMatches(Rec->BindingId, Rec->Window, Rec->Topmost,
                                      Res->TargetBindingId, Res->TargetWindow, Res->TargetTopmost))
            {
                Res->TargetDetached = TRUE;
                Res->TargetWindow = 0;
            }
        }
    }
}

void ApplyCommands(DCompChannel *Ch, const BYTE *Data, ULONG Bytes, ULONGLONG NowQpc)
{
    ULONG Offset = 0;

    while (Offset + 3 * sizeof(UINT) <= Bytes)
    {
        const UINT *Cmd = (const UINT *)(Data + Offset);
        UINT Length = Cmd[0];
        UINT Opcode = Cmd[1];
        UINT ResId = Cmd[2];
        const UINT *Payload = Cmd + 3;
        UINT PayloadCount;

        if (Length < 3 * sizeof(UINT) || (Length & 3u) != 0 || Length > Bytes - Offset)
            break;
        PayloadCount = (Length / sizeof(UINT)) - 3;

        switch (Opcode)
        {
            case DCompMilCreateResource:
                if (PayloadCount >= 1)
                    CreateResource(Ch, ResId, Payload[0]);
                break;

            case DCompMilReleaseResource:
                ReleaseResource(Ch, ResId);
                break;

            case DCompMilVisualRemoveAllChildren:
            {
                DCompResource *Res = FindResource(Ch, ResId);
                if (Res != NULL)
                    Res->ChildCount = 0;
                break;
            }

            case DCompMilVisualInsertChild:
                if (PayloadCount >= 3)
                    InsertChild(FindResource(Ch, ResId), Payload[0], Payload[1], Payload[2] != 0);
                break;

            case DCompMilVisualOffset:
                if (PayloadCount >= 3)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        FLOAT *Offsets[3] = {&Res->OffsetX, &Res->OffsetY, &Res->OffsetZ};
                        UINT Changed = PayloadCount >= 4 ? Payload[3] : 0x7;
                        for (UINT Axis = 0; Axis < ARRAYSIZE(Offsets); ++Axis)
                        {
                            if (!(Changed & (1u << Axis)))
                                continue;
                            CancelTargetAnimations(Ch, ResId, DCOMP_ANIM_PROP_OFFSET_X + Axis, DCOMP_ANIM_PROP_OFFSET_X + Axis);
                            *Offsets[Axis] = BitsToFloat(Payload[Axis]);
                        }
                    }
                }
                break;

            case DCompMilVisualSize:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        Res->SizeX = BitsToFloat(Payload[0]);
                        Res->SizeY = BitsToFloat(Payload[1]);
                    }
                }
                break;

            case DCompMilVisualOpacity:
                if (PayloadCount >= 1)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        CancelTargetAnimations(Ch, ResId, DCOMP_ANIM_PROP_OPACITY, DCOMP_ANIM_PROP_OPACITY);
                        Res->Opacity = BitsToFloat(Payload[0]);
                    }
                }
                break;

            case DCompMilVisualVisible:
                if (PayloadCount >= 1)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                        Res->Visible = Payload[0] != 0;
                }
                break;

            case DCompMilVisualRenderOptions:
                if (PayloadCount >= 9)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        Res->InterpolationMode = (Payload[0] & (1u << 1)) ? Payload[1] : kInherit;
                        Res->BorderMode = (Payload[0] & (1u << 2)) ? Payload[2] : kInherit;
                        Res->CompositeMode = (Payload[0] & (1u << 3)) && Payload[5] != 5 ? Payload[5] / 2 : kInherit;
                    }
                }
                break;

            case DCompMilSetParameters:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        CancelTargetAnimations(Ch, ResId, DCOMP_ANIM_PROP_PARAMETER + Payload[0],
                                               DCOMP_ANIM_PROP_PARAMETER + Payload[0] + PayloadCount - 2);
                        SetParameters(Res, Payload[0], PayloadCount - 1, Payload + 1);
                    }
                }
                break;

            case DCompMilSetList:
            {
                DCompResource *Res = FindResource(Ch, ResId);
                if (Res != NULL)
                    SetList(Res, PayloadCount, Payload);
                break;
            }

            case DCompMilSetReference:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        switch (Payload[0])
                        {
                            case DCOMP_REF_VISUAL_CONTENT:
                                if (Payload[1] != 0 && Payload[1] != Res->ContentRef && Res->ContentRef != 0)
                                {
                                    const DCompResource *OldSurfRes = FindResource(Ch, Res->ContentRef);
                                    const DCompResource *NewSurfRes = FindResource(Ch, Payload[1]);
                                    if (OldSurfRes != NULL && OldSurfRes->Type == DCOMP_RESOURCE_SURFACE &&
                                        OldSurfRes->SurfaceToken != 0 &&
                                        NewSurfRes != NULL && NewSurfRes->Type == DCOMP_RESOURCE_SURFACE &&
                                        NewSurfRes->SurfaceToken != 0 &&
                                        NewSurfRes->SurfaceToken != OldSurfRes->SurfaceToken)
                                    {
                                        const DCompSurfaceEntry *OldSurf = FindSurface(OldSurfRes->SurfaceToken);
                                        if (OldSurf != NULL && (OldSurf->HasData || OldSurf->HasRetained) && !OldSurf->Destroyed)
                                        {
                                            DWM_VISUAL_SURFACE_DESC OldDesc = OldSurf->Desc;
                                            DCompSurfaceEntry *NewSurf = EnsureSurface(NewSurfRes->SurfaceToken);
                                            if (NewSurf != NULL && !NewSurf->HasData && !NewSurf->HasRetained && !NewSurf->Destroyed &&
                                                DwmD3dVisualRetainSurface(OldDesc.SurfaceToken, NewSurf->Desc.SurfaceToken))
                                            {
                                                NewSurf->Desc.AdapterLuid = OldDesc.AdapterLuid;
                                                NewSurf->Desc.GlobalShare = 0;
                                                NewSurf->Desc.Generation = 0;
                                                NewSurf->Desc.UpdateId = 0;
                                                NewSurf->Desc.Width = OldDesc.Width;
                                                NewSurf->Desc.Height = OldDesc.Height;
                                                NewSurf->Desc.SourceWidth = OldDesc.SourceWidth;
                                                NewSurf->Desc.SourceHeight = OldDesc.SourceHeight;
                                                NewSurf->Desc.Format = OldDesc.Format;
                                                NewSurf->Desc.Flags = OldDesc.Flags;
                                                NewSurf->HasRetained = TRUE;
                                            }
                                        }
                                    }
                                }
                                Res->ContentRef = Payload[1];
                                break;
                            case DCOMP_REF_VISUAL_CLIP: Res->ClipRef = Payload[1]; break;
                            case DCOMP_REF_VISUAL_TRANSFORM: Res->TransformRef = Payload[1]; break;
                            case DCOMP_REF_VISUAL_EFFECT: Res->EffectRef = Payload[1]; break;
                            case DCOMP_REF_VISUAL_TRANSFORM_PARENT: Res->TransformParentRef = Payload[1]; break;
                            case DCOMP_REF_TARGET_ROOT: Res->TargetRootRef = Payload[1]; break;
                            case DCOMP_REF_EFFECT_TRANSFORM3D: Res->EffectTransform3DRef = Payload[1]; break;
                            default: break;
                        }
                    }
                }
                break;

            case DCompMilSetTargetWindow:
                if (PayloadCount >= 4)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                    {
                        Res->TargetWindow = (ULONGLONG)Payload[0] | ((ULONGLONG)Payload[1] << 32);
                        Res->TargetTopmost = Payload[2] != 0 ? 1u : 0u;
                        Res->TargetBindingId = Payload[3];
                        Res->TargetDetached = FALSE;
                    }
                }
                break;

            case DCompMilSetSurfaceToken:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                        Res->SurfaceToken = (ULONGLONG)Payload[0] | ((ULONGLONG)Payload[1] << 32);
                }
                break;

            case DCompMilSetSharedToken:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                        Res->SharedToken = (ULONGLONG)Payload[0] | ((ULONGLONG)Payload[1] << 32);
                }
                break;

            case DCompMilSetInputSink:
                if (PayloadCount >= 2)
                {
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL)
                        Res->InputSink = (ULONGLONG)Payload[0] | ((ULONGLONG)Payload[1] << 32);
                }
                break;

            case DCompMilSetFloatArray:
                if (PayloadCount >= 2)
                {
                    UINT Prop = Payload[0];
                    UINT Count = Payload[1];
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL && Count <= 16 && PayloadCount >= 2 + Count)
                    {
                        FLOAT Vals[16];
                        for (UINT k = 0; k < Count; ++k)
                            Vals[k] = BitsToFloat(Payload[2 + k]);
                        switch (Prop)
                        {
                            case DCOMP_FARR_EFFECT_PARAMS:
                                if (Count == 8)
                                {
                                    Res->EffectOpacity = Vals[0];
                                    Res->EffectBlurRadius = Vals[1];
                                    Res->EffectTint[0] = Vals[2];
                                    Res->EffectTint[1] = Vals[3];
                                    Res->EffectTint[2] = Vals[4];
                                    Res->EffectTint[3] = Vals[5];
                                    Res->EffectMode = (ULONG)Vals[6];
                                    Res->EffectSaturation = Vals[7];
                                }
                                break;
                            case DCOMP_FARR_VISUAL_CLIP_RECT:
                                if (Count == 4)
                                {
                                    memcpy(Res->InlineClip, Vals, 4 * sizeof(FLOAT));
                                    Res->HasInlineClip = TRUE;
                                }
                                else
                                {
                                    Res->HasInlineClip = FALSE;
                                }
                                break;
                            case DCOMP_FARR_VISUAL_TRANSFORM:
                                Res->InlineTransformCount = Count;
                                if (Count == 6)
                                    memcpy(Res->InlineTransform, MatFrom2D(Vals).M, 16 * sizeof(FLOAT));
                                else if (Count == 16)
                                    memcpy(Res->InlineTransform, Vals, 16 * sizeof(FLOAT));
                                break;
                            default:
                                break;
                        }
                    }
                }
                break;

            case DCompMilSetAnimation:
                if (PayloadCount >= 8)
                {
                    UINT SegCount = Payload[7];
                    UINT SegUints = SegCount * (sizeof(DCOMP_ANIM_SEGMENT) / sizeof(UINT));
                    DCompResource *Res = FindResource(Ch, ResId);
                    if (Res != NULL && SegCount <= DCOMP_ANIM_MAX_SEGMENTS && PayloadCount >= 8 + SegUints)
                    {
                        Res->AnimTargetId = Payload[0];
                        Res->AnimTargetProp = Payload[1];
                        Res->AnimBeginNs = (ULONGLONG)Payload[2] | ((ULONGLONG)Payload[3] << 32);
                        Res->AnimEndNs = (ULONGLONG)Payload[4] | ((ULONGLONG)Payload[5] << 32);
                        Res->AnimFlags = Payload[6];
                        Res->AnimSegCount = SegCount;
                        if (SegCount != 0)
                            memcpy(Res->AnimSegments, &Payload[8], SegCount * sizeof(DCOMP_ANIM_SEGMENT));
                        Res->AnimStartQpc = NowQpc;
                        Res->AnimActive = Res->AnimTargetId != 0 && SegCount != 0;
                    }
                }
                break;

            default:
                break;
        }

        Offset += Length;
    }
}

FLOAT EvaluateAnimation(const DCompResource *Anim, FLOAT ElapsedSec)
{
    FLOAT T = ElapsedSec;
    const DCOMP_ANIM_SEGMENT *Seg = &Anim->AnimSegments[0];

    for (UINT i = 0; i < Anim->AnimSegCount; ++i)
    {
        const DCOMP_ANIM_SEGMENT *Cur = &Anim->AnimSegments[i];
        if (Cur->Type == DCOMP_ANIM_SEG_REPEAT && T >= Cur->BeginOffset)
        {
            FLOAT Dur = Cur->Param0;
            if (Dur > 1e-5f)
            {
                FLOAT Base = Cur->BeginOffset - Dur;
                if (Base < 0.0f) Base = 0.0f;
                T = Base + fmodf(T - Base, Dur);
            }
            break;
        }
    }

    for (UINT i = 0; i < Anim->AnimSegCount; ++i)
    {
        if (Anim->AnimSegments[i].Type != DCOMP_ANIM_SEG_REPEAT &&
            T >= Anim->AnimSegments[i].BeginOffset)
        {
            Seg = &Anim->AnimSegments[i];
        }
    }

    FLOAT LocalT = T - Seg->BeginOffset;
    if (LocalT < 0.0f)
        LocalT = 0.0f;
    if (Seg->Type == DCOMP_ANIM_SEG_SINUSOIDAL)
    {
        FLOAT Bias = Seg->Param0;
        FLOAT Amp = Seg->Param1;
        FLOAT Freq = Seg->Param2;
        FLOAT PhaseRad = Seg->Param3 * (kPi / 180.0f);
        return Bias + Amp * sinf(2.0f * kPi * Freq * LocalT + PhaseRad);
    }
    return Seg->Param0 + LocalT * (Seg->Param1 + LocalT * (Seg->Param2 + LocalT * Seg->Param3));
}

BOOL StepAnimations(ULONGLONG NowQpc)
{
    BOOL AnyRunning = FALSE;

    if (g_Tree.QpcFreq == 0)
    {
        LARGE_INTEGER F;
        if (QueryPerformanceFrequency(&F) && F.QuadPart > 0)
            g_Tree.QpcFreq = (ULONGLONG)F.QuadPart;
    }
    if (g_Tree.QpcFreq == 0)
        return FALSE;

    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
    {
        DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Ch->Count; ++r)
        {
            DCompResource *Anim = &Ch->Resources[r];
            DCompResource *Target;
            FLOAT ElapsedSec;
            FLOAT Val;

            if (Anim->Type != DCOMP_RESOURCE_ANIMATION || !Anim->AnimActive)
                continue;
            Target = FindResource(Ch, Anim->AnimTargetId);
            if (Target == NULL)
            {
                Anim->AnimActive = FALSE;
                continue;
            }
            ElapsedSec = (FLOAT)((double)(NowQpc - Anim->AnimStartQpc) / (double)g_Tree.QpcFreq);
            FLOAT BeginSec = (FLOAT)((double)Anim->AnimBeginNs / 1e9);
            if (ElapsedSec < BeginSec)
            {
                AnyRunning = TRUE;
                continue;
            }
            FLOAT SampleSec = ElapsedSec - BeginSec;
            if (Anim->AnimEndNs != 0)
            {
                FLOAT EndSec = (FLOAT)((double)Anim->AnimEndNs / 1e9);
                if (SampleSec >= EndSec)
                {
                    SampleSec = EndSec;
                    Anim->AnimActive = FALSE;
                }
            }
            /* The step that reaches the end value still has to be composed. */
            AnyRunning = TRUE;

            Val = EvaluateAnimation(Anim, SampleSec);
            switch (Anim->AnimTargetProp)
            {
                case DCOMP_ANIM_PROP_OFFSET_X: Target->OffsetX = Val; break;
                case DCOMP_ANIM_PROP_OFFSET_Y: Target->OffsetY = Val; break;
                case DCOMP_ANIM_PROP_OFFSET_Z: Target->OffsetZ = Val; break;
                case DCOMP_ANIM_PROP_OPACITY:
                    if (Val < 0.0f) Val = 0.0f;
                    if (Val > 1.0f) Val = 1.0f;
                    Target->Opacity = Val;
                    break;
                case DCOMP_ANIM_PROP_EFFECT_OPACITY:
                    if (Val < 0.0f) Val = 0.0f;
                    if (Val > 1.0f) Val = 1.0f;
                    Target->EffectOpacity = Val;
                    break;
                default:
                    if (Anim->AnimTargetProp >= DCOMP_ANIM_PROP_PARAMETER)
                    {
                        UINT Bits;
                        memcpy(&Bits, &Val, sizeof(Bits));
                        SetParameters(Target, Anim->AnimTargetProp - DCOMP_ANIM_PROP_PARAMETER, 1, &Bits);
                    }
                    break;
            }
        }
    }
    return AnyRunning;
}

void BuildVisualClip(const DCompChannel *Ch, const DCompResource *Visual, DWM_VISUAL_CLIP *OutClip)
{
    ZeroMemory(OutClip, sizeof(*OutClip));
    if (Visual->ClipRef != 0)
    {
        const DCompResource *ClipRes = FindResource(const_cast<DCompChannel *>(Ch), Visual->ClipRef);
        if (ClipRes != NULL && ClipRes->Type == DCOMP_RESOURCE_RECTANGLE_CLIP)
        {
            OutClip->Enabled = TRUE;
            OutClip->Left = Parameter(ClipRes, DCOMP_PARAM_CLIP_RECT);
            OutClip->Top = Parameter(ClipRes, DCOMP_PARAM_CLIP_RECT + 1);
            OutClip->Right = Parameter(ClipRes, DCOMP_PARAM_CLIP_RECT + 2);
            OutClip->Bottom = Parameter(ClipRes, DCOMP_PARAM_CLIP_RECT + 3);
            for (UINT Corner = 0; Corner < 4; ++Corner)
            {
                OutClip->RadiiX[Corner] = max(Parameter(ClipRes, DCOMP_PARAM_CLIP_RADII + 2 * Corner), 0.0f);
                OutClip->RadiiY[Corner] = max(Parameter(ClipRes, DCOMP_PARAM_CLIP_RADII + 2 * Corner + 1), 0.0f);
            }
            return;
        }
    }
    if (Visual->HasInlineClip)
    {
        OutClip->Enabled = TRUE;
        OutClip->Left = Visual->InlineClip[0];
        OutClip->Top = Visual->InlineClip[1];
        OutClip->Right = Visual->InlineClip[2];
        OutClip->Bottom = Visual->InlineClip[3];
    }
}

BOOL HasRoundedRadii(const DWM_VISUAL_CLIP *Clip)
{
    if (!Clip->Enabled)
        return FALSE;
    for (int i = 0; i < 4; ++i)
        if (Clip->RadiiX[i] > 0.0f || Clip->RadiiY[i] > 0.0f)
            return TRUE;
    return FALSE;
}

BOOL IsShaderClipNeeded(const Matrix4x4 &World, const DWM_VISUAL_CLIP *Clip)
{
    if (HasRoundedRadii(Clip))
        return TRUE;
    if (fabsf(World.M[1]) > 1e-6f || fabsf(World.M[4]) > 1e-6f ||
        fabsf(World.M[3]) > 1e-6f || fabsf(World.M[7]) > 1e-6f ||
        fabsf(World.M[15] - 1.0f) > 1e-6f)
    {
        return TRUE;
    }
    return FALSE;
}

/* What a visual hands down to the visuals below it */
struct VisualModes
{
    ULONG Opacity, Interpolation, Border, Composite, BackFace, Depth;
};

const VisualModes kDefaultModes =
{
    DCOMPOSITION_OPACITY_MODE_LAYER, DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR, DCOMPOSITION_BORDER_MODE_HARD,
    DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER, DCOMPOSITION_BACKFACE_VISIBILITY_VISIBLE, DCOMPOSITION_DEPTH_MODE_TREE
};

/* A visual that is being walked and the visuals above it */
struct VisualScope
{
    const VisualScope *Above;
    const DCompResource *Visual;
    Matrix4x4 World;
    VisualModes Modes;
    BOOL InDepth; /* the depth buffer orders the visuals here */
};

ULONG Resolve(ULONG Own, ULONG Inherited)
{
    return Own == kInherit ? Inherited : Own;
}

VisualModes ResolveModes(const DCompResource *Visual, const VisualModes &Inherited)
{
    VisualModes Modes;

    Modes.Opacity = Resolve(ParameterValue(Visual, DCOMP_PARAM_VISUAL_OPACITY_MODE, kInherit), Inherited.Opacity);
    Modes.BackFace = Resolve(ParameterValue(Visual, DCOMP_PARAM_VISUAL_BACK_FACE, kInherit), Inherited.BackFace);
    Modes.Depth = Resolve(ParameterValue(Visual, DCOMP_PARAM_VISUAL_DEPTH_MODE, kInherit), Inherited.Depth);
    Modes.Interpolation = Resolve(Visual->InterpolationMode, Inherited.Interpolation);
    Modes.Border = Resolve(Visual->BorderMode, Inherited.Border);
    Modes.Composite = Resolve(Visual->CompositeMode, Inherited.Composite);
    return Modes;
}

/* A transform parent counts only when it is above the visual in the tree */
const Matrix4x4 &TransformParentWorld(DCompChannel *Ch, const DCompResource *Visual, const VisualScope *Above,
                                      const Matrix4x4 &ParentWorld)
{
    if (Visual->TransformParentRef != 0)
    {
        const DCompResource *Parent = FindResource(Ch, Visual->TransformParentRef);
        for (const VisualScope *Scope = Above; Parent != NULL && Scope != NULL; Scope = Scope->Above)
            if (Scope->Visual == Parent)
                return Scope->World;
    }
    return ParentWorld;
}

const DCompResource *EffectTransform(DCompChannel *Ch, const DCompResource *Effect)
{
    if (Effect != NULL && Effect->Type == DCOMP_RESOURCE_EFFECT_GROUP)
        Effect = FindResource(Ch, Effect->EffectTransform3DRef);
    if (Effect == NULL || (Effect->Type != DCOMP_RESOURCE_TRANSFORM_3D && Effect->Type != DCOMP_RESOURCE_TRANSFORM_2D))
        return NULL;
    return Effect;
}

Matrix4x4 VisualToWorld(DCompChannel *Ch, const DCompResource *Visual, const DCompResource *Effect,
                        const Matrix4x4 &ParentWorld)
{
    Matrix4x4 OffsetMat = MatMul(MatTranslate(Visual->OffsetX, Visual->OffsetY, Visual->OffsetZ), ParentWorld);
    Matrix4x4 LocalTransform = MatIdentity();
    if (Visual->TransformRef != 0)
    {
        const DCompResource *Tr = FindResource(Ch, Visual->TransformRef);
        if (Tr != NULL && (Tr->Type == DCOMP_RESOURCE_TRANSFORM_2D || Tr->Type == DCOMP_RESOURCE_TRANSFORM_3D))
            LocalTransform = EvaluateTransformMatrix(Ch, Tr, 0);
    }
    else if (Visual->InlineTransformCount == 6 || Visual->InlineTransformCount == 16)
    {
        memcpy(LocalTransform.M, Visual->InlineTransform, sizeof(LocalTransform.M));
    }
    if (EffectTransform(Ch, Effect) != NULL)
        LocalTransform = MatMul(LocalTransform, EvaluateTransformMatrix(Ch, EffectTransform(Ch, Effect), 0));
    return MatMul(LocalTransform, OffsetMat);
}

/* The mirrored side is the one that the effect of the visual itself turns to the viewer */
BOOL ShowsHiddenBack(DCompChannel *Ch, const DCompResource *Effect, const VisualModes &Modes)
{
    const DCompResource *Transform = EffectTransform(Ch, Effect);

    if (Modes.BackFace != DCOMPOSITION_BACKFACE_VISIBILITY_HIDDEN || Transform == NULL)
        return FALSE;
    Matrix4x4 M = EvaluateTransformMatrix(Ch, Transform, 0);
    return M.M[0] * M.M[5] - M.M[1] * M.M[4] < 0.0f;
}

ULONG DrawOptions(const VisualModes &Modes)
{
    ULONG Options = 0;

    if (Modes.Interpolation == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR)
        Options |= DWM_VISUAL_NEAREST;
    if (Modes.Border == DCOMPOSITION_BORDER_MODE_SOFT)
        Options |= DWM_VISUAL_SOFT_BORDER;
    if (Modes.Composite == DCOMPOSITION_COMPOSITE_MODE_DESTINATION_INVERT)
        Options |= DWM_VISUAL_BLEND_INVERT;
    if (Modes.Composite == DCOMPOSITION_COMPOSITE_MODE_MIN_BLEND)
        Options |= DWM_VISUAL_BLEND_MIN;
    return Options;
}

BOOL RenderNode(DCompChannel *Ch, const DCompResource *Visual,
                const VisualScope *Above, const RECT &ParentScissor,
                const DWM_VISUAL_CLIP_STACK *ActiveClips,
                FLOAT InheritedOpacity, ULONG Depth);

BOOL RenderSharedTargets(ULONGLONG SharedToken,
                         const VisualScope *Above, const RECT &Scissor,
                         const DWM_VISUAL_CLIP_STACK *Clips,
                         FLOAT Opacity, ULONG Depth)
{
    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
    {
        DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Ch->Count; ++r)
        {
            const DCompResource *Target = &Ch->Resources[r];
            if (Target->Type != DCOMP_RESOURCE_SHARED_TARGET || Target->SharedToken != SharedToken ||
                Target->TargetRootRef == 0)
            {
                continue;
            }
            if (!RenderNode(Ch, FindResource(Ch, Target->TargetRootRef), Above, Scissor, Clips, Opacity, Depth))
                return FALSE;
        }
    }
    return TRUE;
}

/* Draws the part of a tile that Area covers; the border of the content is that of the whole surface */
BOOL DrawTilePart(const DCompSurfaceEntry *Tile, const RECT &Interior, const RECT &Whole, const RECT &Area,
                  const Matrix4x4 &World, const DWM_VISUAL_CLIP_STACK *Clips, const RECT &Scissor, FLOAT Opacity,
                  ULONG Options)
{
    DWM_VISUAL_PART Part = {};
    RECT Place, Shown;

    if (!IntersectRect(&Place, &Interior, &Area) || !IntersectRect(&Place, &Place, &Whole))
        return TRUE;
    Shown = TransformBounds(World, (FLOAT)Place.left, (FLOAT)Place.top, (FLOAT)Place.right, (FLOAT)Place.bottom);
    InflateRect(&Shown, 1, 1);
    if (!IntersectRect(&Shown, &Shown, &Scissor))
        return TRUE;
    Part.X = Place.left;
    Part.Y = Place.top;
    Part.Source = Place;
    OffsetRect(&Part.Source, (LONG)DCOMP_VIRTUAL_BORDER - Interior.left, (LONG)DCOMP_VIRTUAL_BORDER - Interior.top);
    if (Place.left == Whole.left)
        Part.Edges |= DWM_VISUAL_EDGE_LEFT;
    if (Place.top == Whole.top)
        Part.Edges |= DWM_VISUAL_EDGE_TOP;
    if (Place.right == Whole.right)
        Part.Edges |= DWM_VISUAL_EDGE_RIGHT;
    if (Place.bottom == Whole.bottom)
        Part.Edges |= DWM_VISUAL_EDGE_BOTTOM;
    return DwmD3dVisualDrawSurface(&Tile->Desc, &Part, World.M, Clips, &Scissor, Opacity,
                                   (Tile->Desc.Flags & DWM_DCOMP_SURFACE_PREMULTIPLIED) != 0, Options);
}

BOOL DrawVirtualSurface(DCompChannel *Ch, const DCompResource *Surface, const Matrix4x4 &World,
                        const DWM_VISUAL_CLIP_STACK *Clips, const RECT &Scissor, FLOAT Opacity, ULONG Options)
{
    const ULONG TileExtent = DCOMP_VIRTUAL_TILE + 2 * DCOMP_VIRTUAL_BORDER;
    const UINT Drawn = min(ParameterValue(Surface, DCOMP_PARAM_VIRTUAL_DRAWN, 0), DCOMP_VIRTUAL_MAX_DRAWN);
    const RECT Whole = {0, 0, (LONG)min(ParameterValue(Surface, DCOMP_PARAM_VIRTUAL_SIZE, 0), 1u << 24),
                        (LONG)min(ParameterValue(Surface, DCOMP_PARAM_VIRTUAL_SIZE + 1, 0), 1u << 24)};
    BOOL Ok = TRUE;

    for (UINT Index = 0; Ok && Index < Surface->ListCount; ++Index)
    {
        const DCompSurfaceEntry *Tile = ShownSurface(FindResource(Ch, Surface->List[Index]));
        const UINT Column = ParameterValue(Surface, DCOMP_PARAM_VIRTUAL_CELLS + 2 * Index, MAXUINT);
        const UINT Row = ParameterValue(Surface, DCOMP_PARAM_VIRTUAL_CELLS + 2 * Index + 1, MAXUINT);
        RECT Interior;

        if (Tile == NULL || Tile->Desc.Width != TileExtent || Tile->Desc.Height != TileExtent ||
            Column >= (1u << 24) / DCOMP_VIRTUAL_TILE || Row >= (1u << 24) / DCOMP_VIRTUAL_TILE)
            continue;
        SetRect(&Interior, Column * DCOMP_VIRTUAL_TILE, Row * DCOMP_VIRTUAL_TILE, (Column + 1) * DCOMP_VIRTUAL_TILE,
                (Row + 1) * DCOMP_VIRTUAL_TILE);
        if (Drawn == 0)
        {
            Ok = DrawTilePart(Tile, Interior, Whole, Whole, World, Clips, Scissor, Opacity, Options);
            continue;
        }
        for (UINT Area = 0; Ok && Area < Drawn; ++Area)
        {
            const UINT First = DCOMP_PARAM_VIRTUAL_CELLS + 2 * Surface->ListCount + 4 * Area;
            const RECT Part = {(LONG)ParameterValue(Surface, First, 0), (LONG)ParameterValue(Surface, First + 1, 0),
                               (LONG)ParameterValue(Surface, First + 2, 0), (LONG)ParameterValue(Surface, First + 3, 0)};

            Ok = DrawTilePart(Tile, Interior, Whole, Part, World, Clips, Scissor, Opacity, Options);
        }
    }
    return Ok;
}

BOOL DrawContent(DCompChannel *Ch, const DCompResource *Content, const Matrix4x4 &World,
                 const DWM_VISUAL_CLIP_STACK *Clips, const RECT &Scissor, FLOAT Opacity, ULONG Options)
{
    if (Content == NULL)
        return TRUE;
    if (Content->Type == DCOMP_RESOURCE_VIRTUAL_SURFACE)
        return DrawVirtualSurface(Ch, Content, World, Clips, Scissor, Opacity, Options);
    if (Content->Type == DCOMP_RESOURCE_SURFACE && (Content->SurfaceToken & DWM_THUMBNAIL_TOKEN))
        return DwmD3dVisualDrawThumbnail((ULONG)Content->SurfaceToken, World.M, Clips, &Scissor, Opacity, Options);
    const DCompSurfaceEntry *Shown = ShownSurface(Content);
    if (Shown == NULL)
        return TRUE;
    return DwmD3dVisualDrawSurface(&Shown->Desc, NULL, World.M, Clips, &Scissor, Opacity,
                                   (Shown->Desc.Flags & DWM_DCOMP_SURFACE_PREMULTIPLIED) != 0, Options);
}

/* Draws the content of a visual and the visuals below it */
BOOL DrawInside(DCompChannel *Ch, const DCompResource *Visual, const VisualScope &Scope, BOOL Hidden, const RECT &Scissor,
                const DWM_VISUAL_CLIP_STACK *Clips, FLOAT Opacity, ULONG Options, ULONG Depth)
{
    BOOL Drawn = TRUE;

    if (Visual->ContentRef != 0 && !Hidden)
        Drawn = DrawContent(Ch, FindResource(Ch, Visual->ContentRef), Scope.World, Clips, Scissor, Opacity, Options);
    if (Drawn && Visual->SharedToken != 0)
        Drawn = RenderSharedTargets(Visual->SharedToken, &Scope, Scissor, Clips, Opacity, Depth + 1);
    for (ULONG i = 0; Drawn && i < Visual->ChildCount; ++i)
        Drawn = RenderNode(Ch, FindResource(Ch, Visual->Children[i]), &Scope, Scissor, Clips, Opacity, Depth + 1);
    return Drawn;
}

RECT ContentBounds(const DCompResource *Content, const Matrix4x4 &World)
{
    RECT None = {0, 0, 0, 0};
    SIZE Size = {0, 0};

    if (Content == NULL)
        return None;
    if (Content->Type == DCOMP_RESOURCE_VIRTUAL_SURFACE)
    {
        Size.cx = (LONG)min(ParameterValue(Content, DCOMP_PARAM_VIRTUAL_SIZE, 0), 1u << 24);
        Size.cy = (LONG)min(ParameterValue(Content, DCOMP_PARAM_VIRTUAL_SIZE + 1, 0), 1u << 24);
    }
    else if (Content->Type == DCOMP_RESOURCE_SURFACE && (Content->SurfaceToken & DWM_THUMBNAIL_TOKEN))
    {
        if (!DwmD3dVisualThumbnailSize((ULONG)Content->SurfaceToken, &Size))
            return None;
    }
    else if (const DCompSurfaceEntry *Shown = ShownSurface(Content))
    {
        Size.cx = Shown->Desc.Width;
        Size.cy = Shown->Desc.Height;
    }
    if (Size.cx <= 0 || Size.cy <= 0)
        return None;
    return TransformBounds(World, 0.0f, 0.0f, (FLOAT)Size.cx, (FLOAT)Size.cy);
}

/* The evaluation of the effect of one visual */
struct EffectRun
{
    DCompChannel *Channel;
    Matrix4x4 World;
    DWM_EFFECT_IMAGE Source;
    RECT Region;  /* nothing outside it is needed */
    BOOL Measure; /* only the rectangles count */
    ULONG Options;
    ULONG Depth;
    ULONG Left;   /* how many more effects may run */
    const DCompResource *Path[16];
};

struct EffectInput
{
    DWM_EFFECT_IMAGE Image;
    BOOL Unset;
};

struct Matrix3x3
{
    FLOAT M[9];
};

BOOL RunEffect(EffectRun &Run, const DCompResource *Effect, DWM_EFFECT_IMAGE *Out);

BOOL IsNumber(FLOAT Value)
{
    return Value > -1e30f && Value < 1e30f;
}

FLOAT FilterValue(const DCompResource *Effect, UINT Index)
{
    return Parameter(Effect, DCOMP_PARAM_FILTER_VALUES + Index);
}

UINT FilterNumber(const DCompResource *Effect, UINT Index)
{
    return ParameterValue(Effect, DCOMP_PARAM_FILTER_VALUES + Index, 0);
}

BOOL SamePicture(EffectRun &Run, const DWM_EFFECT_IMAGE *From, DWM_EFFECT_IMAGE *Out)
{
    if (!Run.Measure)
        DwmEffectHold(From);
    *Out = *From;
    return TRUE;
}

BOOL SurfacePicture(EffectRun &Run, const DCompResource *Surface, DWM_EFFECT_IMAGE *Out)
{
    DWM_VISUAL_CLIP_STACK Clips = {};
    RECT Rect = ContentBounds(Surface, Run.World);

    if (!IntersectRect(&Rect, &Rect, &Run.Region))
        return TRUE;
    Out->Rect = Rect;
    if (Run.Measure)
        return TRUE;
    if (!DwmD3dVisualBeginLayer(&Rect))
        return FALSE;
    BOOL Drawn = DrawContent(Run.Channel, Surface, Run.World, &Clips, Rect, 1.0f, Run.Options);
    return DwmEffectTakeLayer(Out) && Drawn;
}

BOOL ReadInput(EffectRun &Run, const DCompResource *Effect, UINT Index, EffectInput *Out)
{
    Out->Image.Slot = -1;
    SetRectEmpty(&Out->Image.Rect);
    Out->Unset = Index != 0 && Index >= Effect->ListCount;
    if (Out->Unset)
        return TRUE;
    if (Index >= Effect->ListCount || Effect->List[Index] == 0)
        return SamePicture(Run, &Run.Source, &Out->Image);
    const DCompResource *Input = FindResource(Run.Channel, Effect->List[Index]);
    if (Input == NULL)
        return TRUE;
    if (Input->Type == DCOMP_RESOURCE_FILTER_EFFECT)
        return RunEffect(Run, Input, &Out->Image);
    return SurfacePicture(Run, Input, &Out->Image);
}

Matrix3x3 Multiply(const Matrix3x3 &A, const Matrix3x3 &B)
{
    Matrix3x3 R;

    for (int Row = 0; Row < 3; ++Row)
        for (int Column = 0; Column < 3; ++Column)
            R.M[3 * Row + Column] = A.M[3 * Row] * B.M[Column] + A.M[3 * Row + 1] * B.M[3 + Column] +
                                    A.M[3 * Row + 2] * B.M[6 + Column];
    return R;
}

Matrix3x3 PlaneOf(const Matrix4x4 &World)
{
    Matrix3x3 R = {{World.M[0], World.M[1], World.M[3], World.M[4], World.M[5], World.M[7],
                    World.M[12], World.M[13], World.M[15]}};
    return R;
}

Matrix4x4 SpaceOf(const Matrix3x3 &Plane)
{
    Matrix4x4 R = MatIdentity();

    R.M[0] = Plane.M[0]; R.M[1] = Plane.M[1]; R.M[3] = Plane.M[2];
    R.M[4] = Plane.M[3]; R.M[5] = Plane.M[4]; R.M[7] = Plane.M[5];
    R.M[12] = Plane.M[6]; R.M[13] = Plane.M[7]; R.M[15] = Plane.M[8];
    return R;
}

BOOL Invert(const Matrix3x3 &Plane, Matrix3x3 *Out)
{
    FLOAT Inverse[16];

    if (!MatInvertClipHomography(SpaceOf(Plane), Inverse))
        return FALSE;
    const Matrix3x3 R = {{Inverse[0], Inverse[1], Inverse[2], Inverse[4], Inverse[5], Inverse[6],
                          Inverse[12], Inverse[13], Inverse[14]}};
    *Out = R;
    return TRUE;
}

BOOL RunAffine(EffectRun &Run, const DCompResource *Effect, const DWM_EFFECT_IMAGE *In, DWM_EFFECT_IMAGE *Out)
{
    Matrix3x3 World = PlaneOf(Run.World), Local = {}, FromWorld, Whole, Inverse;
    RECT Rect;

    for (UINT Row = 0; Row < 3; ++Row)
        for (UINT Column = 0; Column < 2; ++Column)
            Local.M[3 * Row + Column] = FilterValue(Effect, 2 * Row + Column);
    Local.M[8] = 1.0f;
    if (IsRectEmpty(&In->Rect) || !Invert(World, &FromWorld))
        return TRUE;
    Whole = Multiply(Multiply(FromWorld, Local), World);
    if (!Invert(Whole, &Inverse))
        return TRUE;
    Rect = TransformBounds(SpaceOf(Whole), (FLOAT)In->Rect.left, (FLOAT)In->Rect.top, (FLOAT)In->Rect.right,
                           (FLOAT)In->Rect.bottom);
    if (!IntersectRect(&Rect, &Rect, &Run.Region))
        return TRUE;
    Out->Rect = Rect;
    return Run.Measure || DwmEffectAffine(In, Inverse.M, FilterNumber(Effect, 6) == 0, FilterNumber(Effect, 7) == 1,
                                          &Rect, Out);
}

BOOL RunNoise(EffectRun &Run, const DCompResource *Effect, DWM_EFFECT_IMAGE *Out)
{
    DWM_EFFECT_NOISE Noise;
    FLOAT X, Y;
    RECT Rect;

    for (UINT Axis = 0; Axis < 2; ++Axis)
    {
        Noise.Offset[Axis] = FilterValue(Effect, Axis);
        Noise.Frequency[Axis] = FilterValue(Effect, 2 + Axis);
        Noise.Size[Axis] = FilterValue(Effect, 4 + Axis);
        if (!IsNumber(Noise.Offset[Axis]) || !IsNumber(Noise.Frequency[Axis]) || !(Noise.Size[Axis] > 0.0f))
            return TRUE;
        Noise.Offset[Axis] = max(min(Noise.Offset[Axis], 65536.0f), -65536.0f);
        Noise.Size[Axis] = min(Noise.Size[Axis], 65536.0f);
    }
    Noise.Octaves = FilterNumber(Effect, 6);
    Noise.Seed = FilterNumber(Effect, 7);
    Noise.FractalSum = FilterNumber(Effect, 8) == 0;
    Noise.Stitchable = FilterNumber(Effect, 9) != 0;
    if (!TransformPoint2D(Run.World, 0.0f, 0.0f, &X, &Y))
        return TRUE;
    Noise.OriginX = (LONG)floorf(X + 0.5f);
    Noise.OriginY = (LONG)floorf(Y + 0.5f);
    Rect.left = Noise.OriginX + (LONG)floorf(Noise.Offset[0]);
    Rect.top = Noise.OriginY + (LONG)floorf(Noise.Offset[1]);
    Rect.right = Noise.OriginX + (LONG)ceilf(Noise.Offset[0] + Noise.Size[0]);
    Rect.bottom = Noise.OriginY + (LONG)ceilf(Noise.Offset[1] + Noise.Size[1]);
    if (!IntersectRect(&Rect, &Rect, &Run.Source.Rect))
        return TRUE;
    Out->Rect = Rect;
    return Run.Measure || DwmEffectNoise(&Noise, &Rect, Out);
}

BOOL RunTable(EffectRun &Run, const DCompResource *Effect, const DWM_EFFECT_IMAGE *In, DWM_EFFECT_IMAGE *Out)
{
    static const FLOAT Identity[2] = {0.0f, 1.0f};
    const FLOAT *Tables[4];
    ULONG Counts[4];
    BOOL Disabled[4];

    for (UINT Channel = 0; Channel < 4; ++Channel)
    {
        const UINT First = DCOMP_PARAM_FILTER_VALUES + DCOMP_FILTER_TABLE_VALUES + Channel * DCOMP_FILTER_MAX_TABLE;

        Counts[Channel] = FilterNumber(Effect, DCOMP_FILTER_TABLE_COUNTS + Channel);
        Disabled[Channel] = FilterNumber(Effect, Channel) != 0;
        Tables[Channel] = Identity;
        if (Counts[Channel] == 0)
        {
            Counts[Channel] = ARRAYSIZE(Identity);
            continue;
        }
        if (Counts[Channel] == 1 || Counts[Channel] > DCOMP_FILTER_MAX_TABLE ||
            First + Counts[Channel] > Effect->ParameterCount)
            return TRUE;
        Tables[Channel] = (const FLOAT *)&Effect->Parameters[First];
    }
    Out->Rect = In->Rect;
    return Run.Measure || DwmEffectTable(In, Tables, Counts, Disabled, FilterNumber(Effect, 4) != 0, Out);
}

BOOL RunPair(EffectRun &Run, const DCompResource *Effect, UINT Kind, DWM_EFFECT_IMAGE *Out)
{
    static const FLOAT Black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const UINT Mode = Kind == DCOMP_FILTER_ARITHMETIC ? 0 : FilterNumber(Effect, 0);
    const UINT Count = Kind == DCOMP_FILTER_COMPOSITE ? min(max(Effect->ListCount, 2u), DCOMP_FILTER_MAX_INPUTS) : 2;
    EffectInput Under, Over;
    BOOL Ok;

    if (Kind == DCOMP_FILTER_COMPOSITE ? Mode > 12 : Kind == DCOMP_FILTER_BLEND && Mode > 25)
        return TRUE;
    if (!ReadInput(Run, Effect, 0, &Under))
        return FALSE;
    Ok = TRUE;
    for (UINT Index = 1; Ok && Index < Count; ++Index)
    {
        DWM_EFFECT_IMAGE Result = {-1, {0, 0, 0, 0}};

        Ok = ReadInput(Run, Effect, Index, &Over);
        if (!Ok)
            break;
        if (Over.Unset)
        {
            Result.Rect = Run.Source.Rect;
            Ok = Run.Measure || DwmEffectFill(&Run.Source.Rect, Black, &Result);
        }
        else if (Kind == DCOMP_FILTER_ARITHMETIC)
        {
            const FLOAT Factors[4] = {FilterValue(Effect, 0), FilterValue(Effect, 1), FilterValue(Effect, 2),
                                      FilterValue(Effect, 3)};
            IntersectRect(&Result.Rect, &Under.Image.Rect, &Over.Image.Rect);
            if (Factors[1] != 0.0f)
                UnionRect(&Result.Rect, &Result.Rect, &Under.Image.Rect);
            if (Factors[2] != 0.0f)
                UnionRect(&Result.Rect, &Result.Rect, &Over.Image.Rect);
            const RECT Rect = Result.Rect;
            Ok = Run.Measure || DwmEffectArithmetic(&Under.Image, &Over.Image, Factors, FilterNumber(Effect, 4) != 0,
                                                    &Rect, &Result);
        }
        else
        {
            UnionRect(&Result.Rect, &Under.Image.Rect, &Over.Image.Rect);
            const RECT Rect = Result.Rect;
            Ok = Run.Measure || (Kind == DCOMP_FILTER_COMPOSITE ? DwmEffectComposite : DwmEffectBlend)
                                    (&Under.Image, &Over.Image, Mode, &Rect, &Result);
        }
        if (!Run.Measure)
        {
            DwmEffectDrop(&Over.Image);
            DwmEffectDrop(&Under.Image);
        }
        Under.Image = Result;
    }
    if (!Ok && !Run.Measure)
        DwmEffectDrop(&Under.Image);
    else
        *Out = Under.Image;
    return Ok;
}

/* The matrices of saturate and hueRotate in the filter effects of the W3C */
void ColorRotation(FLOAT Cosine, FLOAT Sine, FLOAT Matrix[20])
{
    static const FLOAT Light[3] = {0.213f, 0.715f, 0.072f};
    static const FLOAT Turn[3][3] = {{-0.213f, 0.143f, -0.787f}, {-0.715f, 0.140f, 0.715f}, {0.928f, -0.283f, 0.072f}};

    ZeroMemory(Matrix, 20 * sizeof(FLOAT));
    for (UINT In = 0; In < 3; ++In)
        for (UINT To = 0; To < 3; ++To)
            Matrix[4 * In + To] = Light[In] + Cosine * ((In == To ? 1.0f : 0.0f) - Light[In]) + Sine * Turn[In][To];
    Matrix[15] = 1.0f;
}

BOOL RunSingle(EffectRun &Run, const DCompResource *Effect, UINT Kind, const DWM_EFFECT_IMAGE *In, DWM_EFFECT_IMAGE *Out)
{
    FLOAT Values[22];

    for (UINT Index = 0; Index < ARRAYSIZE(Values); ++Index)
        Values[Index] = FilterValue(Effect, Index);
    switch (Kind)
    {
        case DCOMP_FILTER_BLUR:
        case DCOMP_FILTER_SHADOW:
        {
            const BOOL Hard = Kind == DCOMP_FILTER_BLUR && FilterNumber(Effect, 1) == 1;
            if (!(Values[0] >= 0.0f) || (Kind == DCOMP_FILTER_BLUR && FilterNumber(Effect, 1) > 1))
                return TRUE;
            Out->Rect = In->Rect;
            if (Run.Measure && !Hard)
                InflateRect(&Out->Rect, (LONG)ceilf(3.0f * min(Values[0], 250.0f)), (LONG)ceilf(3.0f * min(Values[0], 250.0f)));
            return Run.Measure || DwmEffectBlur(In, Values[0], Hard, Kind == DCOMP_FILTER_SHADOW ? &Values[1] : NULL,
                                                &Run.Region, Out);
        }
        case DCOMP_FILTER_BRIGHTNESS:
            for (UINT Point = 0; Point < 4; Point += 2)
                if (!(Values[Point] >= 0.0f && Values[Point] <= 1.0f && Values[Point + 1] >= 0.0f && Values[Point + 1] <= 1.0f))
                    Values[Point] = Values[Point + 1] = Point == 0 ? 1.0f : 0.0f;
            Out->Rect = In->Rect;
            return Run.Measure || DwmEffectBrightness(In, &Values[0], &Values[2], Out);
        case DCOMP_FILTER_COLOR_MATRIX:
            Out->Rect = In->Rect;
            return Run.Measure || DwmEffectMatrix(In, Values, FilterNumber(Effect, 20) != 2, FilterNumber(Effect, 21) != 0, Out);
        case DCOMP_FILTER_HUE:
        case DCOMP_FILTER_SATURATION:
            if (Kind == DCOMP_FILTER_HUE)
                ColorRotation(cosf(Values[0] * kPi / 180.0f), sinf(Values[0] * kPi / 180.0f), Values);
            else
                ColorRotation(Values[0], 0.0f, Values);
            Out->Rect = In->Rect;
            return Run.Measure || DwmEffectMatrix(In, Values, TRUE, FALSE, Out);
        case DCOMP_FILTER_LINEAR:
        {
            FLOAT Matrix[20] = {};
            for (UINT Channel = 0; Channel < 4; ++Channel)
            {
                const BOOL Disabled = FilterNumber(Effect, 3 * Channel + 2) != 0;
                Matrix[5 * Channel] = Disabled ? 1.0f : Values[3 * Channel + 1];
                Matrix[16 + Channel] = Disabled ? 0.0f : Values[3 * Channel];
            }
            Out->Rect = In->Rect;
            return Run.Measure || DwmEffectMatrix(In, Matrix, TRUE, FilterNumber(Effect, 12) != 0, Out);
        }
        case DCOMP_FILTER_TABLE:
            return RunTable(Run, Effect, In, Out);
        case DCOMP_FILTER_AFFINE:
            return RunAffine(Run, Effect, In, Out);
    }
    return TRUE;
}

/* An effect that is its own input, directly or through others, has nothing there */
BOOL RunEffect(EffectRun &Run, const DCompResource *Effect, DWM_EFFECT_IMAGE *Out)
{
    const UINT Kind = ParameterValue(Effect, DCOMP_PARAM_FILTER_KIND, 0);
    EffectInput Input;
    BOOL Ok;

    assert(Effect->Type == DCOMP_RESOURCE_FILTER_EFFECT);
    Out->Slot = -1;
    SetRectEmpty(&Out->Rect);
    for (ULONG Index = 0; Index < Run.Depth; ++Index)
        if (Run.Path[Index] == Effect)
            return TRUE;
    if (Run.Depth >= ARRAYSIZE(Run.Path) || Run.Left == 0)
        return FALSE;
    --Run.Left;
    Run.Path[Run.Depth++] = Effect;
    if (Kind == DCOMP_FILTER_TURBULENCE)
    {
        Ok = RunNoise(Run, Effect, Out);
    }
    else if (Kind == DCOMP_FILTER_COMPOSITE || Kind == DCOMP_FILTER_BLEND || Kind == DCOMP_FILTER_ARITHMETIC)
    {
        Ok = RunPair(Run, Effect, Kind, Out);
    }
    else
    {
        Ok = ReadInput(Run, Effect, 0, &Input);
        if (Ok && !IsRectEmpty(&Input.Image.Rect))
            Ok = RunSingle(Run, Effect, Kind, &Input.Image, Out);
        if (!Run.Measure)
            DwmEffectDrop(&Input.Image);
    }
    --Run.Depth;
    return Ok;
}

/* How far outside the visible part the effects may read */
LONG EffectReach(DCompChannel *Ch, const DCompResource *Effect, ULONG Depth)
{
    const LONG Most = 2048;
    const UINT Kind = ParameterValue(Effect, DCOMP_PARAM_FILTER_KIND, 0);
    LONG Reach = 0, Below = 0;

    if (Kind == DCOMP_FILTER_AFFINE || Depth >= 16)
        return Most;
    if (Kind == DCOMP_FILTER_BLUR || Kind == DCOMP_FILTER_SHADOW)
        Reach = (LONG)ceilf(3.0f * min(max(FilterValue(Effect, 0), 0.0f), 250.0f));
    for (UINT Index = 0; Index < Effect->ListCount && Below < Most; ++Index)
    {
        const DCompResource *Input = FindResource(Ch, Effect->List[Index]);
        if (Input != NULL && Input->Type == DCOMP_RESOURCE_FILTER_EFFECT)
            Below = max(Below, EffectReach(Ch, Input, Depth + 1));
    }
    return min(Reach + Below, Most);
}

void MeasureNode(DCompChannel *Ch, const DCompResource *Visual, const VisualScope *Above, const RECT &Limit,
                 ULONG Depth, RECT *Bounds);

/* The rectangle of the content of a visual and the visuals below it, without the clip and the effect of the visual */
RECT MeasureInside(DCompChannel *Ch, const DCompResource *Visual, const VisualScope &Scope, const RECT &Limit, ULONG Depth)
{
    RECT Bounds = {0, 0, 0, 0};

    if (Visual->ContentRef != 0)
        Bounds = ContentBounds(FindResource(Ch, Visual->ContentRef), Scope.World);
    IntersectRect(&Bounds, &Bounds, &Limit);
    for (ULONG c = 0; Visual->SharedToken != 0 && c < g_Tree.ChannelCount; ++c)
    {
        DCompChannel *Shared = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Shared->Count; ++r)
            if (Shared->Resources[r].Type == DCOMP_RESOURCE_SHARED_TARGET &&
                Shared->Resources[r].SharedToken == Visual->SharedToken)
                MeasureNode(Shared, FindResource(Shared, Shared->Resources[r].TargetRootRef), &Scope, Limit, Depth + 1,
                            &Bounds);
    }
    for (ULONG i = 0; i < Visual->ChildCount; ++i)
        MeasureNode(Ch, FindResource(Ch, Visual->Children[i]), &Scope, Limit, Depth + 1, &Bounds);
    return Bounds;
}

void MeasureNode(DCompChannel *Ch, const DCompResource *Visual, const VisualScope *Above, const RECT &Limit,
                 ULONG Depth, RECT *Bounds)
{
    if (Visual == NULL || Visual->Type != DCOMP_RESOURCE_VISUAL || !Visual->Visible || Depth >= kMaxVisualDepth)
        return;

    const DCompResource *Effect = Visual->EffectRef ? FindResource(Ch, Visual->EffectRef) : NULL;
    VisualScope Scope = {Above, Visual, {}, ResolveModes(Visual, Above->Modes), FALSE};
    DWM_VISUAL_CLIP Clip;
    RECT Rect;

    Scope.World = VisualToWorld(Ch, Visual, Effect, TransformParentWorld(Ch, Visual, Above, Above->World));
    Rect = MeasureInside(Ch, Visual, Scope, Limit, Depth);
    if (Effect != NULL && Effect->Type == DCOMP_RESOURCE_FILTER_EFFECT && !IsRectEmpty(&Rect))
    {
        EffectRun Run = {Ch, Scope.World, {-1, Rect}, Limit, TRUE, 0, 0, 64, {}};
        DWM_EFFECT_IMAGE Result;
        if (RunEffect(Run, Effect, &Result))
            Rect = Result.Rect;
    }
    BuildVisualClip(Ch, Visual, &Clip);
    if (Clip.Enabled)
    {
        RECT ClipBounds = TransformBounds(Scope.World, Clip.Left, Clip.Top, Clip.Right, Clip.Bottom);
        IntersectRect(&Rect, &Rect, &ClipBounds);
    }
    if (IntersectRect(&Rect, &Rect, &Limit))
        UnionRect(Bounds, Bounds, &Rect);
}

/* Draws a visual through its filter effect. FALSE when that did not work and nothing was drawn. */
BOOL RenderFiltered(DCompChannel *Ch, const DCompResource *Effect, const VisualScope &Scope, const RECT &Scissor,
                    const DWM_VISUAL_CLIP_STACK &OuterClips, const DWM_VISUAL_CLIP_PLANE *LocalPlane, FLOAT Opacity,
                    ULONG Depth, BOOL *Drawn)
{
    VisualScope Inner = Scope;
    DWM_VISUAL_CLIP_STACK NoClips = {}, Clips = OuterClips;
    EffectRun Run = {Ch, Scope.World, {-1, {0, 0, 0, 0}}, Scissor, FALSE, 0, 0, 64, {}};
    DWM_EFFECT_IMAGE Result;
    const LONG Reach = EffectReach(Ch, Effect, 0);
    const ULONG Options = DrawOptions(Scope.Modes);
    const FLOAT Z = Scope.World.M[14];
    RECT Bounds;

    *Drawn = TRUE;
    InflateRect(&Run.Region, Reach, Reach);
    Bounds = MeasureInside(Ch, Scope.Visual, Scope, Run.Region, Depth);
    if (IsRectEmpty(&Bounds))
        return TRUE;

    Inner.Modes.Composite = DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER;
    Inner.InDepth = FALSE;
    Run.Options = DrawOptions(Inner.Modes);
    if (!DwmD3dVisualBeginLayer(&Bounds))
        return FALSE;
    if (Inner.Modes.Depth == DCOMPOSITION_DEPTH_MODE_SPATIAL)
        Inner.InDepth = DwmD3dVisualBeginDepth();
    *Drawn = DrawInside(Ch, Scope.Visual, Inner, FALSE, Bounds, &NoClips, 1.0f, Run.Options, Depth);
    if (Inner.InDepth)
        DwmD3dVisualEndDepth();
    if (!DwmEffectTakeLayer(&Run.Source))
        return !*Drawn;

    if (!RunEffect(Run, Effect, &Result))
        SamePicture(Run, &Run.Source, &Result);
    DwmEffectDrop(&Run.Source);
    assert(Run.Depth == 0);

    if (LocalPlane != NULL && Clips.Count >= DWM_VISUAL_MAX_SHADER_CLIPS && DwmD3dVisualBeginLayer(&Scissor))
    {
        NoClips.Count = 1;
        NoClips.Planes[0] = *LocalPlane;
        *Drawn = DwmEffectShow(&Result, &NoClips, &Scissor, 1.0f, 0.0f, 0) && *Drawn;
        *Drawn = DwmD3dVisualEndLayer(&Scissor, &OuterClips, &Scissor, Opacity, 0.0f, Z, Options) && *Drawn;
    }
    else
    {
        if (LocalPlane != NULL)
            Clips.Planes[Clips.Count < DWM_VISUAL_MAX_SHADER_CLIPS ? Clips.Count++ : Clips.Count - 1] = *LocalPlane;
        *Drawn = DwmEffectShow(&Result, &Clips, &Scissor, Opacity, Z, Options) && *Drawn;
    }
    DwmEffectDrop(&Result);
    return TRUE;
}

BOOL RenderNode(DCompChannel *Ch, const DCompResource *Visual,
                const VisualScope *Above, const RECT &ParentScissor,
                const DWM_VISUAL_CLIP_STACK *ActiveClips,
                FLOAT InheritedOpacity, ULONG Depth)
{
    if (Visual == NULL || Visual->Type != DCOMP_RESOURCE_VISUAL || !Visual->Visible || Depth >= kMaxVisualDepth)
        return TRUE;

    const DCompResource *Effect = Visual->EffectRef ? FindResource(Ch, Visual->EffectRef) : NULL;
    FLOAT LocalOpacity = Visual->Opacity;
    if (Effect != NULL && Effect->Type == DCOMP_RESOURCE_EFFECT_GROUP)
        LocalOpacity *= Effect->EffectOpacity;
    if (LocalOpacity <= 0.0f)
        return TRUE;
    if (LocalOpacity > 1.0f)
        LocalOpacity = 1.0f;

    VisualScope Scope = {Above, Visual, {}, ResolveModes(Visual, Above->Modes), Above->InDepth};
    BOOL Spatial = Scope.Modes.Depth == DCOMPOSITION_DEPTH_MODE_SPATIAL;
    /* Windows 11 leaves out a transform that is the whole effect where depth orders the visuals */
    const DCompResource *PlaceEffect =
        (Spatial && Effect != NULL && Effect->Type != DCOMP_RESOURCE_EFFECT_GROUP) ? NULL : Effect;
    Scope.World = VisualToWorld(Ch, Visual, PlaceEffect, TransformParentWorld(Ch, Visual, Above, Above->World));
    const Matrix4x4 &World = Scope.World;
    BOOL Hidden = ShowsHiddenBack(Ch, Effect, Scope.Modes);

    DWM_VISUAL_CLIP LocalClip;
    BuildVisualClip(Ch, Visual, &LocalClip);

    RECT Scissor = ParentScissor;
    DWM_VISUAL_CLIP_STACK OuterClips = {};
    if (ActiveClips != NULL)
        OuterClips = *ActiveClips;

    BOOL HasLocalPlane = FALSE, Drawn = TRUE;
    DWM_VISUAL_CLIP_PLANE LocalPlane = {};
    if (LocalClip.Enabled)
    {
        if (LocalClip.Right <= LocalClip.Left || LocalClip.Bottom <= LocalClip.Top)
            return TRUE;
        RECT ClipBounds = TransformBounds(World, LocalClip.Left, LocalClip.Top, LocalClip.Right, LocalClip.Bottom);
        if (!IntersectRect(&Scissor, &Scissor, &ClipBounds))
            return TRUE;
        if (IsShaderClipNeeded(World, &LocalClip))
        {
            if (!MatInvertClipHomography(World, LocalPlane.InvMatrix))
                return TRUE;
            LocalPlane.Left = LocalClip.Left;
            LocalPlane.Top = LocalClip.Top;
            LocalPlane.Right = LocalClip.Right;
            LocalPlane.Bottom = LocalClip.Bottom;
            memcpy(LocalPlane.RadiiX, LocalClip.RadiiX, sizeof(LocalPlane.RadiiX));
            memcpy(LocalPlane.RadiiY, LocalClip.RadiiY, sizeof(LocalPlane.RadiiY));
            HasLocalPlane = TRUE;
        }
    }

    if (Effect != NULL && Effect->Type == DCOMP_RESOURCE_FILTER_EFFECT &&
        RenderFiltered(Ch, Effect, Scope, Scissor, OuterClips, HasLocalPlane ? &LocalPlane : NULL,
                       InheritedOpacity * LocalOpacity, Depth, &Drawn))
        return Drawn;

    BOOL WantsBlurEffect = Effect != NULL && Effect->Type == DCOMP_RESOURCE_EFFECT_GROUP &&
                           Effect->EffectMode == DCOMP_EFFECT_MODE_BLUR && Effect->EffectBlurRadius > 0.0f;
    BOOL ClipOverflow = HasLocalPlane && OuterClips.Count >= DWM_VISUAL_MAX_SHADER_CLIPS;
    BOOL WantsLayer = (WantsBlurEffect || ClipOverflow ||
                       (LocalOpacity < 0.999f && Scope.Modes.Opacity == DCOMPOSITION_OPACITY_MODE_LAYER &&
                        (Visual->ChildCount != 0 || Visual->SharedToken != 0)));
    FLOAT DrawOpacity = WantsLayer ? 1.0f : (InheritedOpacity * LocalOpacity);
    FLOAT LayerOpacity = InheritedOpacity * LocalOpacity;
    BOOL LayerOpened = FALSE;

    if (WantsLayer && Scissor.right > Scissor.left && Scissor.bottom > Scissor.top)
    {
        LayerOpened = DwmD3dVisualBeginLayer(&Scissor);
        if (!LayerOpened)
            DrawOpacity = LayerOpacity;
    }

    ULONG LayerOptions = DrawOptions(Scope.Modes);
    if (LayerOpened)
    {
        Scope.Modes.Composite = DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER;
        Scope.InDepth = FALSE;
    }
    if (Spatial && !Scope.InDepth)
        Scope.InDepth = DwmD3dVisualBeginDepth();
    BOOL OwnsDepth = Scope.InDepth && (LayerOpened || !Above->InDepth);
    /* A branch in tree order lies flat in the plane of its first visual */
    if (Scope.InDepth && !Spatial)
        Scope.World.M[2] = Scope.World.M[6] = Scope.World.M[10] = 0.0f;
    ULONG Options = DrawOptions(Scope.Modes);

    DWM_VISUAL_CLIP_STACK InnerClips = {};
    if (LayerOpened)
    {
        if (HasLocalPlane)
        {
            InnerClips.Count = 1;
            InnerClips.Planes[0] = LocalPlane;
        }
    }
    else
    {
        InnerClips = OuterClips;
        if (HasLocalPlane)
        {
            if (InnerClips.Count < DWM_VISUAL_MAX_SHADER_CLIPS)
                InnerClips.Planes[InnerClips.Count++] = LocalPlane;
            else
                InnerClips.Planes[DWM_VISUAL_MAX_SHADER_CLIPS - 1] = LocalPlane;
        }
    }

    if (Effect != NULL && Effect->Type == DCOMP_RESOURCE_EFFECT_GROUP &&
        Effect->EffectMode == DCOMP_EFFECT_MODE_BACKDROP)
    {
        FLOAT W = Visual->SizeX;
        FLOAT H = Visual->SizeY;
        if ((W <= 0.0f || H <= 0.0f) && LocalClip.Enabled)
        {
            W = LocalClip.Right - LocalClip.Left;
            H = LocalClip.Bottom - LocalClip.Top;
        }
        if (W > 0.0f && H > 0.0f)
        {
            DwmD3dVisualDrawBackdrop(World.M, W, H,
                                     &InnerClips,
                                     &Scissor,
                                     Effect->EffectBlurRadius,
                                     Effect->EffectTint,
                                     Effect->EffectSaturation,
                                     DrawOpacity);
        }
    }

    Drawn = DrawInside(Ch, Visual, Scope, Hidden, Scissor, &InnerClips, DrawOpacity, Options, Depth);

    if (OwnsDepth)
        DwmD3dVisualEndDepth();
    if (LayerOpened &&
        !DwmD3dVisualEndLayer(&Scissor, &OuterClips, &Scissor, LayerOpacity,
                              WantsBlurEffect ? Effect->EffectBlurRadius : 0.0f, World.M[14], LayerOptions))
        return FALSE;
    return Drawn;
}

/* Keeps the edge of a corner with a radius of 100 pixels within a fifth of a pixel */
const ULONG kInputArcSteps = 12;

struct InputPolygon
{
    BOOL Everywhere;
    ULONG Count;
    FLOAT X[DWM_DCOMP_INPUT_MAX_POINTS];
    FLOAT Y[DWM_DCOMP_INPUT_MAX_POINTS];
};

/* The sink that the visuals below a visual inherit, and the place of the visual that has it */
struct InputOwner
{
    ULONGLONG Sink;
    Matrix4x4 World;
};

/* Puts a convex polygon on the screen, clockwise. Returns FALSE if nothing of it can be seen. */
BOOL PlacePolygon(const Matrix4x4 &World, InputPolygon *Polygon)
{
    FLOAT Area = 0.0f;

    assert(!Polygon->Everywhere && Polygon->Count >= 3 && Polygon->Count <= DWM_DCOMP_INPUT_MAX_POINTS);
    for (ULONG i = 0; i < Polygon->Count; ++i)
    {
        FLOAT X = Polygon->X[i], Y = Polygon->Y[i];
        if (!TransformPoint2D(World, X, Y, &Polygon->X[i], &Polygon->Y[i]))
            return FALSE;
    }
    for (ULONG i = 0; i < Polygon->Count; ++i)
    {
        ULONG n = (i + 1) % Polygon->Count;
        Area += Polygon->X[i] * Polygon->Y[n] - Polygon->X[n] * Polygon->Y[i];
    }
    if (fabsf(Area) < 1e-3f)
        return FALSE;
    for (ULONG i = 1, n = Polygon->Count - 1; Area < 0.0f && i < n; ++i, --n)
    {
        FLOAT X = Polygon->X[i], Y = Polygon->Y[i];
        Polygon->X[i] = Polygon->X[n];
        Polygon->Y[i] = Polygon->Y[n];
        Polygon->X[n] = X;
        Polygon->Y[n] = Y;
    }
    return TRUE;
}

BOOL PolygonFromRect(const Matrix4x4 &World, FLOAT Left, FLOAT Top, FLOAT Right, FLOAT Bottom, InputPolygon *Out)
{
    Out->Everywhere = FALSE;
    Out->Count = 4;
    Out->X[0] = Out->X[3] = Left;
    Out->X[1] = Out->X[2] = Right;
    Out->Y[0] = Out->Y[1] = Top;
    Out->Y[2] = Out->Y[3] = Bottom;
    return PlacePolygon(World, Out);
}

/* Cuts a convex polygon with another one. Returns FALSE if nothing is left. */
BOOL IntersectPolygon(InputPolygon *Polygon, const InputPolygon *Clip)
{
    if (Clip->Everywhere)
        return Polygon->Everywhere || Polygon->Count >= 3;
    if (Polygon->Everywhere)
    {
        *Polygon = *Clip;
        return Polygon->Count >= 3;
    }
    for (ULONG e = 0; e < Clip->Count && Polygon->Count >= 3; ++e)
    {
        FLOAT Ax = Clip->X[e], Ay = Clip->Y[e];
        FLOAT Dx = Clip->X[(e + 1) % Clip->Count] - Ax, Dy = Clip->Y[(e + 1) % Clip->Count] - Ay;
        InputPolygon Out = {};

        for (ULONG i = 0; i < Polygon->Count; ++i)
        {
            ULONG n = (i + 1) % Polygon->Count;
            FLOAT Here = Dx * (Polygon->Y[i] - Ay) - Dy * (Polygon->X[i] - Ax);
            FLOAT Next = Dx * (Polygon->Y[n] - Ay) - Dy * (Polygon->X[n] - Ax);

            if (Here >= 0.0f && Out.Count < DWM_DCOMP_INPUT_MAX_POINTS)
            {
                Out.X[Out.Count] = Polygon->X[i];
                Out.Y[Out.Count++] = Polygon->Y[i];
            }
            if (((Here > 0.0f && Next < 0.0f) || (Here < 0.0f && Next > 0.0f)) && Out.Count < DWM_DCOMP_INPUT_MAX_POINTS)
            {
                FLOAT Part = Here / (Here - Next);
                Out.X[Out.Count] = Polygon->X[i] + (Polygon->X[n] - Polygon->X[i]) * Part;
                Out.Y[Out.Count++] = Polygon->Y[i] + (Polygon->Y[n] - Polygon->Y[i]) * Part;
            }
        }
        *Polygon = Out;
    }
    return Polygon->Count >= 3;
}

/* Cuts the round corners of a clip off. Radii that do not fit keep their size, as they do on Windows 11. */
BOOL CutRoundCorners(const Matrix4x4 &World, const DWM_VISUAL_CLIP &Clip, InputPolygon *Polygon)
{
    for (ULONG Corner = 0; Corner < 4; ++Corner)
    {
        const BOOL OnRight = Corner & 1, OnBottom = Corner >> 1;
        const FLOAT Rx = Clip.RadiiX[Corner], Ry = Clip.RadiiY[Corner];
        const FLOAT X = OnRight ? Clip.Right : Clip.Left, Y = OnBottom ? Clip.Bottom : Clip.Top;
        const FLOAT Sx = OnRight ? -1.0f : 1.0f, Sy = OnBottom ? -1.0f : 1.0f;
        const FLOAT FarX = X + Sx * max(Clip.Right - Clip.Left, Rx), FarY = Y + Sy * max(Clip.Bottom - Clip.Top, Ry);
        InputPolygon Round = {};

        if (Rx <= 0.0f || Ry <= 0.0f)
            continue;
        for (ULONG i = 0; i <= kInputArcSteps; ++i)
        {
            const FLOAT Angle = 1.57079633f * i / kInputArcSteps;
            Round.X[i] = X + Sx * Rx * (1.0f - cosf(Angle));
            Round.Y[i] = Y + Sy * Ry * (1.0f - sinf(Angle));
        }
        Round.Count = kInputArcSteps + 1;
        Round.X[Round.Count] = FarX;
        Round.Y[Round.Count++] = Y;
        Round.X[Round.Count] = FarX;
        Round.Y[Round.Count++] = FarY;
        Round.X[Round.Count] = X;
        Round.Y[Round.Count++] = FarY;
        if (PlacePolygon(World, &Round) && !IntersectPolygon(Polygon, &Round))
            return FALSE;
    }
    return TRUE;
}

LONG InputCoordinate(FLOAT Value)
{
    const FLOAT Limit = 4194304.0f;

    if (!(Value > -Limit))
        Value = -Limit;
    if (Value > Limit)
        Value = Limit;
    return (LONG)floorf(Value * DWM_DCOMP_INPUT_SCALE + 0.5f);
}

void AddInputRegion(const DCompResource *Target, const InputOwner &Owner, const InputPolygon &Polygon)
{
    DWM_DCOMP_INPUT_REGION *Region;

    if (g_Tree.NextRegionCount == DWM_DCOMP_INPUT_MAX_REGIONS)
        return;
    if (g_Tree.NextRegionCount == g_Tree.NextRegionCapacity)
    {
        ULONG Capacity = g_Tree.NextRegionCapacity ? g_Tree.NextRegionCapacity * 2 : 32;
        DWM_DCOMP_INPUT_REGION *Grown = (DWM_DCOMP_INPUT_REGION *)realloc(g_Tree.NextRegions, Capacity * sizeof(*Grown));
        if (Grown == NULL)
            return;
        g_Tree.NextRegions = Grown;
        g_Tree.NextRegionCapacity = Capacity;
    }
    Region = &g_Tree.NextRegions[g_Tree.NextRegionCount++];
    ZeroMemory(Region, sizeof(*Region));
    Region->Window = Target->TargetWindow;
    Region->Sink = Owner.Sink;
    Region->Topmost = Target->TargetTopmost;
    Region->PointCount = Polygon.Count;
    for (ULONG i = 0; i < Polygon.Count; ++i)
    {
        Region->Points[i].x = InputCoordinate(Polygon.X[i]);
        Region->Points[i].y = InputCoordinate(Polygon.Y[i]);
    }
    if (Owner.Sink != 0)
        memcpy(Region->Transform, Owner.World.M, sizeof(Region->Transform));
}

/* Lists the content below a visual, topmost first */
void CollectInput(const DCompResource *Target, DCompChannel *Ch, const DCompResource *Visual,
                  const VisualScope *Above, const InputPolygon &ParentClip, const InputOwner &ParentOwner,
                  ULONG Depth)
{
    if (Visual == NULL || Visual->Type != DCOMP_RESOURCE_VISUAL || !Visual->Visible || Depth >= kMaxVisualDepth)
        return;

    const DCompResource *Effect = Visual->EffectRef ? FindResource(Ch, Visual->EffectRef) : NULL;
    VisualScope Scope = {Above, Visual, {}, ResolveModes(Visual, Above->Modes), FALSE};
    Scope.World = VisualToWorld(Ch, Visual, Effect, TransformParentWorld(Ch, Visual, Above, Above->World));
    const Matrix4x4 &World = Scope.World;
    InputPolygon Clip = ParentClip;
    InputOwner Owner = ParentOwner;
    DWM_VISUAL_CLIP LocalClip;

    BuildVisualClip(Ch, Visual, &LocalClip);
    if (LocalClip.Enabled)
    {
        InputPolygon Local;
        if (LocalClip.Right <= LocalClip.Left || LocalClip.Bottom <= LocalClip.Top ||
            !PolygonFromRect(World, LocalClip.Left, LocalClip.Top, LocalClip.Right, LocalClip.Bottom, &Local) ||
            !CutRoundCorners(World, LocalClip, &Local) || !IntersectPolygon(&Clip, &Local))
        {
            return;
        }
    }
    if (Visual->InputSink != 0)
    {
        Owner.Sink = Visual->InputSink;
        Owner.World = World;
    }

    for (ULONG i = Visual->ChildCount; i-- > 0;)
        CollectInput(Target, Ch, FindResource(Ch, Visual->Children[i]), &Scope, Clip, Owner, Depth + 1);

    if (Visual->SharedToken != 0)
    {
        for (ULONG c = g_Tree.ChannelCount; c-- > 0;)
        {
            DCompChannel *Shared = &g_Tree.Channels[c];
            for (ULONG r = Shared->Count; r-- > 0;)
            {
                const DCompResource *Res = &Shared->Resources[r];
                if (Res->Type == DCOMP_RESOURCE_SHARED_TARGET && Res->SharedToken == Visual->SharedToken &&
                    Res->TargetRootRef != 0)
                {
                    CollectInput(Target, Shared, FindResource(Shared, Res->TargetRootRef), &Scope, Clip, Owner, Depth + 1);
                }
            }
        }
    }

    const DCompResource *Content = Visual->ContentRef ? FindResource(Ch, Visual->ContentRef) : NULL;
    const DCompSurfaceEntry *Surface = ShownSurface(Content);
    BOOL Virtual = Content != NULL && Content->Type == DCOMP_RESOURCE_VIRTUAL_SURFACE;
    if (Surface != NULL || Virtual)
    {
        InputPolygon Polygon;
        FLOAT Width = (FLOAT)(Virtual ? ParameterValue(Content, DCOMP_PARAM_VIRTUAL_SIZE, 0) : Surface->Desc.SourceWidth);
        FLOAT Height = (FLOAT)(Virtual ? ParameterValue(Content, DCOMP_PARAM_VIRTUAL_SIZE + 1, 0) : Surface->Desc.SourceHeight);
        if (PolygonFromRect(World, 0.0f, 0.0f, Width, Height, &Polygon) &&
            IntersectPolygon(&Polygon, &Clip))
        {
            AddInputRegion(Target, Owner, Polygon);
        }
    }
}

/* Tells the kernel where the visuals that take input are */
void PublishInputRegions()
{
    DWM_DCOMP_EXCHANGE Req = {};
    BOOL Used = FALSE;

    for (ULONG c = 0; c < g_Tree.ChannelCount && !Used; ++c)
    {
        for (ULONG r = 0; r < g_Tree.Channels[c].Count && !Used; ++r)
            Used = g_Tree.Channels[c].Resources[r].InputSink != 0;
    }

    g_Tree.NextRegionCount = 0;
    for (ULONG c = Used ? g_Tree.ChannelCount : 0; c-- > 0;)
    {
        DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = Ch->Count; r-- > 0;)
        {
            const DCompResource *Target = &Ch->Resources[r];
            InputPolygon Clip = {};
            InputOwner Owner = {};

            if (Target->Type != DCOMP_RESOURCE_HWND_TARGET || Target->TargetDetached || Target->TargetRootRef == 0)
                continue;
            VisualScope Outside = {NULL, NULL, MatIdentity(), kDefaultModes, FALSE};
            Clip.Everywhere = TRUE;
            CollectInput(Target, Ch, FindResource(Ch, Target->TargetRootRef), &Outside, Clip, Owner, 0);
        }
    }

    if (g_Tree.NextRegionCount == g_Tree.InputRegionCount &&
        (g_Tree.NextRegionCount == 0 ||
         memcmp(g_Tree.NextRegions, g_Tree.InputRegions, g_Tree.NextRegionCount * sizeof(*g_Tree.NextRegions)) == 0))
    {
        return;
    }

    Req.StructSize = sizeof(Req);
    Req.Op = DWM_DCOMP_OP_SET_INPUT_REGIONS;
    Req.Buffer = (ULONGLONG)(ULONG_PTR)g_Tree.NextRegions;
    Req.BufferBytes = g_Tree.NextRegionCount * sizeof(*g_Tree.NextRegions);
    if ((NTSTATUS)NtUserCallOneParam((DWORD_PTR)&Req, DWM_ROUTINE_DCOMP) < 0)
        return;

    free(g_Tree.InputRegions);
    g_Tree.InputRegions = g_Tree.NextRegions;
    g_Tree.InputRegionCount = g_Tree.NextRegionCount;
    g_Tree.NextRegions = NULL;
    g_Tree.NextRegionCount = g_Tree.NextRegionCapacity = 0;
}

} /* namespace */

extern "C" BOOL
DwmVisualTreePull(ULONGLONG *OutBatchSeq, BOOL *OutTreeChanged, BOOL *OutAnimating)
{
    LARGE_INTEGER Now;
    ULONGLONG LastSeq = 0;
    BOOL Changed = FALSE;

    if (OutBatchSeq) *OutBatchSeq = 0;
    if (OutTreeChanged) *OutTreeChanged = FALSE;
    if (OutAnimating) *OutAnimating = FALSE;

    QueryPerformanceCounter(&Now);

    if (g_Tree.PullBuffer == NULL)
    {
        g_Tree.PullBufferSize = 64 * 1024;
        g_Tree.PullBuffer = (BYTE *)malloc(g_Tree.PullBufferSize);
        if (g_Tree.PullBuffer == NULL)
            return FALSE;
    }

    for (;;)
    {
        DWM_DCOMP_EXCHANGE Req = {};
        NTSTATUS Status;

        Req.StructSize = sizeof(Req);
        Req.Op = DWM_DCOMP_OP_PULL_BATCHES;
        Req.Buffer = (ULONGLONG)(ULONG_PTR)g_Tree.PullBuffer;
        Req.BufferBytes = g_Tree.PullBufferSize;
        Status = (NTSTATUS)NtUserCallOneParam((DWORD_PTR)&Req, DWM_ROUTINE_DCOMP);
        if (Status == STATUS_BUFFER_TOO_SMALL && Req.BytesWritten > g_Tree.PullBufferSize &&
            Req.BytesWritten <= 512u * 1024u)
        {
            BYTE *NewBuf = (BYTE *)realloc(g_Tree.PullBuffer, Req.BytesWritten);
            if (NewBuf == NULL)
                return FALSE;
            g_Tree.PullBuffer = NewBuf;
            g_Tree.PullBufferSize = Req.BytesWritten;
            continue;
        }
        if (Status < 0)
            break;
        if (Req.BatchSeq > LastSeq)
            LastSeq = Req.BatchSeq;

        ULONG Offset = 0;
        while (Offset + sizeof(DWM_DCOMP_RECORD_HEADER) <= Req.BytesWritten)
        {
            const DWM_DCOMP_RECORD_HEADER *Hdr = (const DWM_DCOMP_RECORD_HEADER *)(g_Tree.PullBuffer + Offset);
            const BYTE *Payload = g_Tree.PullBuffer + Offset + sizeof(*Hdr);

            if (Hdr->ByteCount > Req.BytesWritten - Offset - sizeof(*Hdr))
                break;

            switch (Hdr->Type)
            {
                case DWM_DCOMP_RECORD_BATCH_OPEN:
                    EnsureChannel(Hdr->ChannelId);
                    break;
                case DWM_DCOMP_RECORD_BATCH_CLOSE:
                    RemoveChannel(Hdr->ChannelId);
                    Changed = TRUE;
                    break;
                case DWM_DCOMP_RECORD_BATCH_COMMANDS:
                {
                    DCompChannel *Ch = EnsureChannel(Hdr->ChannelId);
                    if (Ch != NULL)
                    {
                        ApplyCommands(Ch, Payload, Hdr->ByteCount, (ULONGLONG)Now.QuadPart);
                        Changed = TRUE;
                    }
                    break;
                }
                case DWM_DCOMP_RECORD_SURFACE_UPDATE:
                    if (Hdr->ByteCount >= sizeof(DWM_DCOMP_SURFACE_UPDATE_RECORD))
                    {
                        ApplySurfaceUpdate((const DWM_DCOMP_SURFACE_UPDATE_RECORD *)Payload);
                        Changed = TRUE;
                    }
                    break;
                case DWM_DCOMP_RECORD_TARGET_DETACHED:
                    if (Hdr->ByteCount >= sizeof(DWM_DCOMP_TARGET_DETACHED_RECORD))
                    {
                        ApplyTargetDetached((const DWM_DCOMP_TARGET_DETACHED_RECORD *)Payload);
                        Changed = TRUE;
                    }
                    break;
                default:
                    break;
            }
            Offset += sizeof(*Hdr) + Hdr->ByteCount;
        }

        if (!Req.HasMore)
            break;
    }

    BOOL Animating = StepAnimations((ULONGLONG)Now.QuadPart);
    if (Changed || Animating)
        PublishInputRegions();
    if (OutBatchSeq) *OutBatchSeq = LastSeq;
    if (OutTreeChanged) *OutTreeChanged = Changed;
    if (OutAnimating) *OutAnimating = Animating;
    return TRUE;
}

extern "C" void
DwmVisualTreeAcknowledge(ULONGLONG BatchSeq)
{
    if (BatchSeq != 0)
    {
        DWM_DCOMP_EXCHANGE Req = {};
        Req.StructSize = sizeof(Req);
        Req.Op = DWM_DCOMP_OP_COMPLETE_BATCHES;
        Req.BatchSeq = BatchSeq;
        NtUserCallOneParam((DWORD_PTR)&Req, DWM_ROUTINE_DCOMP);
    }

    ULONG i = 0;
    while (i < g_Tree.SurfaceCount)
    {
        DCompSurfaceEntry *S = &g_Tree.Surfaces[i];
        if (S->PendingReleaseUpdateId != 0)
        {
            DWM_DCOMP_EXCHANGE Req = {};
            Req.StructSize = sizeof(Req);
            Req.Op = DWM_DCOMP_OP_SURFACE_RELEASE;
            Req.SurfaceToken = S->Desc.SurfaceToken;
            Req.UpdateId = S->PendingReleaseUpdateId;
            NtUserCallOneParam((DWORD_PTR)&Req, DWM_ROUTINE_DCOMP);
            S->PendingReleaseUpdateId = 0;
        }
        if (S->Orphaned && !IsBoundTokenShown(S->BoundToken))
            S->Destroyed = TRUE;
        if (S->Destroyed)
        {
            DwmD3dVisualDropSurface(S->Desc.SurfaceToken);
            if (i + 1 < g_Tree.SurfaceCount)
                g_Tree.Surfaces[i] = g_Tree.Surfaces[g_Tree.SurfaceCount - 1];
            --g_Tree.SurfaceCount;
            continue;
        }
        ++i;
    }
}

extern "C" void
DwmVisualTreeShutdown(void)
{
    for (ULONG i = 0; i < g_Tree.SurfaceCount; ++i)
        DwmD3dVisualDropSurface(g_Tree.Surfaces[i].Desc.SurfaceToken);
    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
    {
        DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Ch->Count; ++r)
            FreeResource(&Ch->Resources[r]);
        free(Ch->Resources);
    }
    free(g_Tree.Channels);
    free(g_Tree.Surfaces);
    free(g_Tree.PullBuffer);
    free(g_Tree.InputRegions);
    free(g_Tree.NextRegions);
    ZeroMemory(&g_Tree, sizeof(g_Tree));
}

static BOOL
TargetMatchesTopWindow(
    ULONGLONG TargetWindow,
    ULONGLONG TopWindowHandle,
    BOOL *IsChildOut)
{
    HWND Child;
    HWND Top;

    if (TargetWindow == 0 || TopWindowHandle == 0)
        return FALSE;
    if (TargetWindow == TopWindowHandle)
    {
        if (IsChildOut != NULL)
            *IsChildOut = FALSE;
        return TRUE;
    }

    Child = (HWND)(ULONG_PTR)TargetWindow;
    Top = (HWND)(ULONG_PTR)TopWindowHandle;
    if (!IsWindow(Child) || GetAncestor(Child, GA_ROOT) != Top)
        return FALSE;

    if (IsChildOut != NULL)
        *IsChildOut = TRUE;
    return TRUE;
}

extern "C" BOOL
DwmVisualTreeHasTarget(ULONGLONG WindowHandle, BOOL Topmost)
{
    ULONG Want = Topmost ? 1u : 0u;
    if (WindowHandle == 0)
        return FALSE;
    for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
    {
        const DCompChannel *Ch = &g_Tree.Channels[c];
        for (ULONG r = 0; r < Ch->Count; ++r)
        {
            const DCompResource *Res = &Ch->Resources[r];
            BOOL IsChild = FALSE;
            if (Res->Type == DCOMP_RESOURCE_HWND_TARGET && !Res->TargetDetached &&
                Res->TargetTopmost == Want && Res->TargetRootRef != 0 &&
                TargetMatchesTopWindow(Res->TargetWindow, WindowHandle, &IsChild))
            {
                if (IsChild && !IsWindowVisible((HWND)(ULONG_PTR)Res->TargetWindow))
                    continue;
                return TRUE;
            }
        }
    }
    return FALSE;
}

extern "C" BOOL
DwmVisualTreeHasWindow(ULONGLONG WindowHandle)
{
    return DwmVisualTreeHasTarget(WindowHandle, FALSE) ||
           DwmVisualTreeHasTarget(WindowHandle, TRUE);
}

extern "C" BOOL
DwmVisualTreeRenderWindow(ULONGLONG WindowHandle, BOOL Topmost,
                          LONG ClientScreenX, LONG ClientScreenY,
                          const RECT *ClientScreenClip, FLOAT WindowAlpha)
{
    ULONG Want = Topmost ? 1u : 0u;
    HWND Top = (HWND)(ULONG_PTR)WindowHandle;
    if (WindowHandle == 0 || ClientScreenClip == NULL || WindowAlpha <= 0.0f)
        return TRUE;

    for (ULONG Pass = 0; Pass < 2; ++Pass)
    {
        BOOL WantChild = (Pass == 1);
        for (ULONG c = 0; c < g_Tree.ChannelCount; ++c)
        {
            DCompChannel *Ch = &g_Tree.Channels[c];
            for (ULONG r = 0; r < Ch->Count; ++r)
            {
                const DCompResource *Target = &Ch->Resources[r];
                BOOL IsChild = FALSE;
                LONG OriginX = ClientScreenX;
                LONG OriginY = ClientScreenY;
                RECT EffectiveClip = *ClientScreenClip;
                const DCompResource *Root;
                VisualScope Outside = {NULL, NULL, {}, kDefaultModes, FALSE};

                if (Target->Type != DCOMP_RESOURCE_HWND_TARGET || Target->TargetDetached ||
                    Target->TargetTopmost != Want || Target->TargetRootRef == 0)
                {
                    continue;
                }
                if (!TargetMatchesTopWindow(Target->TargetWindow, WindowHandle, &IsChild) ||
                    IsChild != WantChild)
                {
                    continue;
                }

                if (IsChild)
                {
                    HWND Child = (HWND)(ULONG_PTR)Target->TargetWindow;
                    RECT ChildRect;
                    RECT ChildScreenClip;

                    if (!IsWindowVisible(Child) || !GetClientRect(Child, &ChildRect))
                        continue;
                    MapWindowPoints(Child, Top, (LPPOINT)&ChildRect, 2);
                    OriginX = ClientScreenX + ChildRect.left;
                    OriginY = ClientScreenY + ChildRect.top;
                    ChildScreenClip.left = OriginX;
                    ChildScreenClip.top = OriginY;
                    ChildScreenClip.right = ClientScreenX + ChildRect.right;
                    ChildScreenClip.bottom = ClientScreenY + ChildRect.bottom;
                    if (!IntersectRect(&EffectiveClip, ClientScreenClip, &ChildScreenClip))
                        continue;
                }

                Root = FindResource(Ch, Target->TargetRootRef);
                Outside.World = MatTranslate((FLOAT)OriginX, (FLOAT)OriginY, 0.0f);
                if (!RenderNode(Ch, Root, &Outside, EffectiveClip, NULL, WindowAlpha, 0))
                    return FALSE;
            }
        }
    }
    return TRUE;
}
