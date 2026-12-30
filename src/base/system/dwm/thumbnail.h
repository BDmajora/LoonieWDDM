/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Placement and damage of the thumbnails that windows show of other windows
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#ifndef DWM_SIT_DISPLAYFRAME
#define DWM_SIT_DISPLAYFRAME 0x00000001
#endif

typedef struct _DWM_THUMBNAIL_PLACE
{
    RECT Shown;      /* where it is drawn, in pixels from the top left of the drawn window */
    RECT Clip;       /* the client area of that window */
    double Source[4]; /* the part of the source stretched over Shown, in window coordinates of the source */
} DWM_THUMBNAIL_PLACE;

typedef struct _DWM_SHOWN_THUMBNAIL
{
    DWM_THUMBNAIL Thumbnail;
    RECT Screen;
    ULONG Stamp;
    BOOL HasSource;
    BOOL Keyed; /* the source has a colour key, which changes without a repaint */
    ULONG ColorKey;
} DWM_SHOWN_THUMBNAIL;

typedef struct _DWM_THUMBNAILS
{
    DWM_SHOWN_THUMBNAIL Shown[DWM_MAX_THUMBNAILS];
    ULONG Count;
    ULONG LastStamp;
} DWM_THUMBNAILS;

static __inline LONG
DwmThumbnailRound(double Value)
{
    double Limited = Value < -1e9 ? -1e9 : Value > 1e9 ? 1e9 : Value;

    return (LONG)(Limited < 0 ? Limited - 0.5 : Limited + 0.5);
}

static __inline ULONG
DwmThumbnailWindow(const DWM_WIN *Windows, ULONG Count, ULONGLONG Handle)
{
    ULONG Index;

    for (Index = 0; Index < Count; ++Index)
        if (Windows[Index].WindowHandle == Handle)
            break;
    return Index;
}

/* FALSE when none of it can show */
static __inline BOOL
DwmThumbnailPlace(const DWM_WIN *Dest, const DWM_THUMBNAIL *Thumbnail, DWM_THUMBNAIL_PLACE *Place)
{
    const RECTL *To = &Thumbnail->Destination, *Part = &Thumbnail->Part, *Bounds = &Thumbnail->Bounds;
    double PartWidth = (double)Part->right - Part->left, PartHeight = (double)Part->bottom - Part->top;
    double ScaleX = 1, ScaleY = 1, StretchX, StretchY;
    RECT Visible;

    if (PartWidth <= 0 || PartHeight <= 0 || To->right <= To->left || To->bottom <= To->top)
        return FALSE;
    if (Dest->BaseClientWidth != 0 && Dest->BaseClientHeight != 0)
    {
        ScaleX = (double)Dest->ClientWidth / Dest->BaseClientWidth;
        ScaleY = (double)Dest->ClientHeight / Dest->BaseClientHeight;
    }
    Place->Source[0] = max(Part->left, Bounds->left);
    Place->Source[1] = max(Part->top, Bounds->top);
    Place->Source[2] = min(Part->right, Bounds->right);
    Place->Source[3] = min(Part->bottom, Bounds->bottom);
    if (Place->Source[2] <= Place->Source[0] || Place->Source[3] <= Place->Source[1])
        return FALSE;
    StretchX = ((double)To->right - To->left) / PartWidth;
    StretchY = ((double)To->bottom - To->top) / PartHeight;
    Place->Shown.left = Dest->ClientX + DwmThumbnailRound((To->left + (Place->Source[0] - Part->left) * StretchX) * ScaleX);
    Place->Shown.top = Dest->ClientY + DwmThumbnailRound((To->top + (Place->Source[1] - Part->top) * StretchY) * ScaleY);
    Place->Shown.right = Dest->ClientX + DwmThumbnailRound((To->left + (Place->Source[2] - Part->left) * StretchX) * ScaleX);
    Place->Shown.bottom = Dest->ClientY + DwmThumbnailRound((To->top + (Place->Source[3] - Part->top) * StretchY) * ScaleY);
    SetRect(&Place->Clip, max(0, Dest->ClientX), max(0, Dest->ClientY), min(Dest->cx, Dest->ClientX + Dest->ClientWidth),
            min(Dest->cy, Dest->ClientY + Dest->ClientHeight));
    return IntersectRect(&Visible, &Place->Shown, &Place->Clip) != FALSE;
}

/* Turns a window that is previewed by a bitmap into one that shows only the bitmap, in a frame around it when asked */
static __inline VOID
DwmPreviewWindow(DWM_WIN *Window, const DWM_PREVIEW *Preview)
{
    LONG Left = Window->ClientX, Top = Window->ClientY;
    LONG Right = Window->cx - Window->ClientX - Window->ClientWidth;
    LONG Bottom = Window->cy - Window->ClientY - Window->ClientHeight;

    assert(Preview->Window == Window->WindowHandle);
    assert(Preview->Stamp != 0);
    Window->PreviewStamp = Preview->Stamp;
    if (Preview->Width <= 0 || Preview->Height <= 0)
        return;
    Window->x += Preview->X;
    Window->y += Preview->Y;
    if (!(Preview->Flags & DWM_SIT_DISPLAYFRAME))
    {
        Window->x += Left;
        Window->y += Top;
        Left = Top = Right = Bottom = 0;
        Window->ChromeFlags = 0;
        Window->CornerRadius = 0;
        Window->BorderColor = DWM_COLOR_NONE;
        Window->LayerFlags &= ~DWM_WINDOW_NC_SHADOW;
        Window->ResizeBorderLeft = Window->ResizeBorderTop = Window->ResizeBorderRight = Window->ResizeBorderBottom = 0;
    }
    else if (Window->ChromeFlags & DWM_CHROME_HAS_CAPTION)
    {
        Window->ChromeFlags |= DWM_CHROME_NO_REDIRECTION;
    }
    Window->ClientX = Left;
    Window->ClientY = Top;
    Window->ClientWidth = Preview->Width;
    Window->ClientHeight = Preview->Height;
    Window->cx = Left + Preview->Width + Right;
    Window->cy = Top + Preview->Height + Bottom;
    Window->LayerFlags &= ~(DWM_WINDOW_SHAPED | DWM_WINDOW_DX_CLIPPED | DWM_LWA_COLORKEY);
    Window->LayerFlags |= DWM_WINDOW_PREMULTIPLIED_ALPHA;
    Window->ShapeRectCount = Window->DxShownCount = 0;
    Window->BaseGlobalShare = Window->DxGlobalShare = 0;
    Window->BaseUpdateId = Window->DxUpdateId = 0;
    Window->BaseClientWidth = Window->BaseClientHeight = 0;
    Window->BackdropType = 0;
    Window->BlurFlags = 0;
    Window->BlurRectCount = 0;
    Window->DCompTargetFlags = 0;
}

/* What the picture of the source takes from it beside its pixels */
static __inline void
DwmThumbnailReadSource(DWM_SHOWN_THUMBNAIL *Shown, const DWM_WIN *Windows, ULONG Count)
{
    ULONG Source = DwmThumbnailWindow(Windows, Count, Shown->Thumbnail.Source);

    Shown->HasSource = (Shown->Thumbnail.Flags & DWM_THUMBNAIL_SUBSTITUTE) || Source < Count;
    Shown->Keyed = Source < Count && (Windows[Source].LayerFlags & DWM_LWA_COLORKEY);
    Shown->ColorKey = Shown->Keyed ? Windows[Source].ColorKey : 0;
}

static __inline BOOL
DwmThumbnailSame(const DWM_SHOWN_THUMBNAIL *Old, const DWM_SHOWN_THUMBNAIL *New)
{
    return memcmp(&Old->Thumbnail, &New->Thumbnail, sizeof(New->Thumbnail)) == 0 &&
           Old->HasSource == New->HasSource && Old->Keyed == New->Keyed && Old->ColorKey == New->ColorKey;
}

/* TRUE when a visual that shows a window has another picture than in the last frame */
static __inline BOOL
DwmThumbnailContentChanged(const DWM_THUMBNAILS *State, const DWM_WIN *Windows, ULONG Count,
                           const DWM_THUMBNAIL *Thumbnails, ULONG ThumbnailCount)
{
    ULONG Index, Old, Source, Shown = 0, Kept = 0;
    DWM_SHOWN_THUMBNAIL Now;

    for (Old = 0; Old < State->Count; ++Old)
        Shown += (State->Shown[Old].Thumbnail.Flags & DWM_THUMBNAIL_CONTENT) != 0;
    for (Index = 0; Index < ThumbnailCount; ++Index)
    {
        if (!(Thumbnails[Index].Flags & DWM_THUMBNAIL_CONTENT))
            continue;
        for (Old = 0; Old < State->Count; ++Old)
            if (State->Shown[Old].Thumbnail.Id == Thumbnails[Index].Id)
                break;
        Source = DwmThumbnailWindow(Windows, Count, Thumbnails[Index].Source);
        Now.Thumbnail = Thumbnails[Index];
        DwmThumbnailReadSource(&Now, Windows, Count);
        if (Old == State->Count || !DwmThumbnailSame(&State->Shown[Old], &Now) ||
            (Source < Count && Windows[Source].Damaged))
            return TRUE;
        ++Kept;
    }
    return Kept != Shown;
}

/* Compares this frame's thumbnails with the last one's. Changed says on entry which windows have a new picture, and on
 * return also which show a thumbnail that changed, through thumbnails of windows with thumbnails too. TRUE when Damage
 * holds the screen area to draw again. */
static __inline BOOL
DwmThumbnailsUpdate(DWM_THUMBNAILS *State, DWM_WIN *Windows, ULONG Count, const DWM_THUMBNAIL *Thumbnails,
                    ULONG ThumbnailCount, BOOL *Changed, RECT *Damage)
{
    static DWM_SHOWN_THUMBNAIL Next[DWM_MAX_THUMBNAILS];
    static BOOL Redraw[DWM_MAX_THUMBNAILS], Kept[DWM_MAX_THUMBNAILS], Restamp[DWM_MAX_WINDOWS + 1];
    ULONG Index, Old, Dest, Source, Stamp = 0;
    DWM_THUMBNAIL_PLACE Place;
    BOOL Again, Any = FALSE;

    assert(Count <= DWM_MAX_WINDOWS);
    assert(ThumbnailCount <= DWM_MAX_THUMBNAILS);
    SetRectEmpty(Damage);
    if (ThumbnailCount == 0 && State->Count == 0)
        return FALSE;
    memset(Kept, 0, sizeof(Kept));
    memset(Restamp, 0, sizeof(Restamp));
    for (Index = 0; Index < ThumbnailCount; ++Index)
    {
        DWM_SHOWN_THUMBNAIL *Shown = &Next[Index];

        memset(Shown, 0, sizeof(*Shown));
        Shown->Thumbnail = Thumbnails[Index];
        Dest = DwmThumbnailWindow(Windows, Count, Thumbnails[Index].Dest);
        DwmThumbnailReadSource(Shown, Windows, Count);
        if (Dest < Count && (Thumbnails[Index].Flags & DWM_THUMBNAIL_SHARED))
        {
            SetRect(&Shown->Screen, Windows[Dest].x, Windows[Dest].y, Windows[Dest].x + Windows[Dest].cx,
                    Windows[Dest].y + Windows[Dest].cy);
        }
        else if (Dest < Count && DwmThumbnailPlace(&Windows[Dest], &Thumbnails[Index], &Place) &&
                 IntersectRect(&Shown->Screen, &Place.Shown, &Place.Clip))
        {
            OffsetRect(&Shown->Screen, Windows[Dest].x, Windows[Dest].y);
        }
        for (Old = 0; Old < State->Count; ++Old)
            if (State->Shown[Old].Thumbnail.Id == Thumbnails[Index].Id)
                break;
        Redraw[Index] = TRUE;
        if (Old < State->Count)
        {
            Shown->Stamp = State->Shown[Old].Stamp;
            Kept[Old] = TRUE;
            Redraw[Index] = !DwmThumbnailSame(&State->Shown[Old], Shown) ||
                            !EqualRect(&State->Shown[Old].Screen, &Shown->Screen);
            if (Redraw[Index])
                UnionRect(Damage, Damage, &State->Shown[Old].Screen);
        }
        if (Redraw[Index])
            Restamp[Dest] = Changed[Dest] = TRUE;
        Any |= Redraw[Index];
    }
    for (Old = 0; Old < State->Count; ++Old)
    {
        if (Kept[Old])
            continue;
        UnionRect(Damage, Damage, &State->Shown[Old].Screen);
        Dest = DwmThumbnailWindow(Windows, Count, State->Shown[Old].Thumbnail.Dest);
        Restamp[Dest] = Changed[Dest] = TRUE;
        Any = TRUE;
    }
    do
    {
        Again = FALSE;
        for (Index = 0; Index < ThumbnailCount; ++Index)
        {
            Source = DwmThumbnailWindow(Windows, Count, Thumbnails[Index].Source);
            if (Redraw[Index] || Source == Count || !Changed[Source] ||
                (Thumbnails[Index].Flags & DWM_THUMBNAIL_SUBSTITUTE))
                continue;
            Dest = DwmThumbnailWindow(Windows, Count, Thumbnails[Index].Dest);
            Redraw[Index] = Restamp[Dest] = Changed[Dest] = Again = Any = TRUE;
        }
    } while (Again);
    if (Any)
    {
        if (++State->LastStamp == 0)
            ++State->LastStamp;
        Stamp = State->LastStamp;
    }
    for (Index = 0; Index < ThumbnailCount; ++Index)
    {
        Dest = DwmThumbnailWindow(Windows, Count, Thumbnails[Index].Dest);
        if (Redraw[Index])
            UnionRect(Damage, Damage, &Next[Index].Screen);
        if (Restamp[Dest])
            Next[Index].Stamp = Stamp;
        assert(Next[Index].Stamp != 0);
        if (Dest < Count)
            Windows[Dest].ThumbnailStamp = Next[Index].Stamp;
    }
    memcpy(State->Shown, Next, ThumbnailCount * sizeof(Next[0]));
    State->Count = ThumbnailCount;
    return !IsRectEmpty(Damage);
}
