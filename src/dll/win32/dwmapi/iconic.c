/*
 * PROJECT:     LiberNT DWM client API
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Iconic bitmaps, the preview of a window and the colour of the frames
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdarg.h>

#include <ndk/rtlfuncs.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include <libernt/dwmframe.h>
#include "dwmapi.h"

DWORD_PTR NTAPI NtUserCallOneParam(DWORD_PTR Param, DWORD Routine);

/* The layout that DwmpGetColorizationParameters exchanges */
typedef struct _COLORIZATION_PARAMETERS
{
    DWORD Color;
    DWORD Afterglow;
    DWORD ColorBalance;
    DWORD AfterglowBalance;
    DWORD BlurBalance;
    BOOL EnableWindowColorization;
    DWORD GlassAttribute;
} COLORIZATION_PARAMETERS;

HRESULT DwmPrivateWriteColorization(const COLORIZATION_PARAMETERS *Parameters);
HRESULT WINAPI DwmpReadColorizationParameters(COLORIZATION_PARAMETERS *Parameters);

static HRESULT
IconicResult(NTSTATUS Status)
{
    if (NT_SUCCESS(Status))
        return S_OK;
    if (Status == STATUS_DEVICE_NOT_READY)
        return DWM_E_COMPOSITIONDISABLED;
    return Status == STATUS_NO_MEMORY ? E_OUTOFMEMORY : E_INVALIDARG;
}

static HRESULT
IconicCall(DWM_ICONIC_REQUEST *Request, ULONG Action, HWND Window)
{
    Request->StructSize = sizeof(*Request);
    Request->Action = Action;
    Request->Window = (ULONGLONG)(ULONG_PTR)Window;
    return IconicResult((NTSTATUS)(LONG)NtUserCallOneParam((DWORD_PTR)Request, DWM_ROUTINE_ICONIC));
}

static HRESULT
IconicSet(ULONG Action, HWND Window, HBITMAP Bitmap, const POINT *Offset, DWORD Flags)
{
    DWM_ICONIC_REQUEST Request = {0};
    BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER)}};
    DIBSECTION Section;
    HRESULT Result;
    PVOID Bits;
    HDC Dc;

    if (Window == NULL || Bitmap == NULL || GetObjectW(Bitmap, sizeof(Section), &Section) != sizeof(Section) ||
        Section.dsBm.bmBits == NULL || Section.dsBm.bmBitsPixel != 32 || Section.dsBm.bmPlanes != 1)
    {
        return E_INVALIDARG;
    }
    Request.Width = Section.dsBm.bmWidth;
    Request.Height = abs(Section.dsBm.bmHeight);
    if (Request.Width <= 0 || Request.Height <= 0 || Request.Width > MAXLONG / 4 / Request.Height)
        return E_INVALIDARG;
    Bits = RtlAllocateHeap(RtlGetProcessHeap(), 0, (SIZE_T)Request.Width * Request.Height * sizeof(DWORD));
    if (Bits == NULL)
        return E_OUTOFMEMORY;
    Info.bmiHeader.biWidth = Request.Width;
    Info.bmiHeader.biHeight = -Request.Height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Dc = CreateCompatibleDC(NULL);
    Result = Dc != NULL && GetDIBits(Dc, Bitmap, 0, Request.Height, Bits, &Info, DIB_RGB_COLORS) == Request.Height ?
             S_OK : E_INVALIDARG;
    if (Dc != NULL)
        DeleteDC(Dc);
    if (Result == S_OK)
    {
        Request.Bits = (ULONGLONG)(ULONG_PTR)Bits;
        Request.Flags = Flags;
        if (Offset != NULL)
        {
            Request.X = Offset->x;
            Request.Y = Offset->y;
        }
        Result = IconicCall(&Request, Action, Window);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Bits);
    return Result;
}

HRESULT WINAPI
DwmInvalidateIconicBitmaps(HWND Window)
{
    DWM_ICONIC_REQUEST Request = {0};

    return IconicCall(&Request, DWM_ICONIC_INVALIDATE, Window);
}

HRESULT WINAPI
DwmSetIconicThumbnail(HWND Window, HBITMAP Bitmap, DWORD Flags)
{
    return IconicSet(DWM_ICONIC_SET_THUMBNAIL, Window, Bitmap, NULL, Flags);
}

HRESULT WINAPI
DwmSetIconicLivePreviewBitmap(HWND Window, HBITMAP Bitmap, POINT *Offset, DWORD Flags)
{
    return IconicSet(DWM_ICONIC_SET_PREVIEW, Window, Bitmap, Offset, Flags);
}

/* TODO: InsertBefore and Rect are ignored */
HRESULT WINAPI
DwmpActivateLivePreview(BOOL Active, HWND Window, HWND InsertBefore, DWORD Trigger, const RECT *Rect)
{
    DWM_ICONIC_REQUEST Request = {0};

    UNREFERENCED_PARAMETER(InsertBefore);
    UNREFERENCED_PARAMETER(Rect);
    Request.Flags = Trigger;
    return IconicCall(&Request, Active ? DWM_ICONIC_START_PREVIEW : DWM_ICONIC_END_PREVIEW, Window);
}

/* TODO: only the first window is previewed */
HRESULT WINAPI
DwmpActivateLivePreviewEx(BOOL Active, const HWND *Windows, UINT Count, const HWND *InsertBefore, DWORD Trigger,
                          const RECT *Rects)
{
    UINT Index;

    if (Trigger < 1 || Trigger > 6 || (Count != 0 && Windows == NULL) || (Rects != NULL && Count == 0))
        return E_INVALIDARG;
    for (Index = 0; Index < Count; ++Index)
    {
        if (!IsWindow(Windows[Index]))
            return E_INVALIDARG;
    }
    return DwmpActivateLivePreview(Active, Count != 0 ? Windows[0] : NULL, InsertBefore != NULL ? InsertBefore[0] : NULL,
                                   Trigger, Rects);
}

HRESULT WINAPI
DwmpGetColorizationParameters(COLORIZATION_PARAMETERS *Parameters)
{
    static const COLORIZATION_PARAMETERS Defaults = {0xc40078d4, 0xc40078d4, 89, 10, 1, FALSE, 1};
    DWM_COLORIZATION Current = {sizeof(Current)};

    if (Parameters == NULL)
        return E_INVALIDARG;
    if (NT_SUCCESS((NTSTATUS)(LONG)NtUserCallOneParam((DWORD_PTR)&Current, DWM_ROUTINE_COLORIZATION)))
    {
        Parameters->Color = Current.Color;
        Parameters->Afterglow = Current.Afterglow;
        Parameters->ColorBalance = Current.ColorBalance;
        Parameters->AfterglowBalance = Current.AfterglowBalance;
        Parameters->BlurBalance = Current.BlurBalance;
        Parameters->EnableWindowColorization = Current.EnableWindowColorization;
        Parameters->GlassAttribute = Current.GlassAttribute;
    }
    else if (FAILED(DwmpReadColorizationParameters(Parameters)))
    {
        *Parameters = Defaults;
    }
    return S_OK;
}

/* The colour over a black background: what the glow adds follows the brightness of the colour. */
static DWORD
BlendColorization(const COLORIZATION_PARAMETERS *Parameters)
{
    static const double Luminance[3] = {0.0722, 0.7152, 0.2126};
    double Balance = min(Parameters->ColorBalance, 100) / 100.0, Glow = min(Parameters->AfterglowBalance, 100) / 100.0;
    double Alpha = 1 - Glow - min(Parameters->BlurBalance, 100) / 100.0, Brightness = 0;
    DWORD Color = (DWORD)(max(Alpha, 0) * 255 + 0.5) << 24;
    ULONG i;

    for (i = 0; i < 3; ++i)
        Brightness += ((Parameters->Color >> (8 * i)) & 0xff) / 255.0 * Balance * Luminance[i];
    for (i = 0; i < 3; ++i)
    {
        double Value = ((Parameters->Color >> (8 * i)) & 0xff) * Balance +
                       ((Parameters->Afterglow >> (8 * i)) & 0xff) * Glow * Brightness;

        Color |= (DWORD)(min(Value, 255) + 0.5) << (8 * i);
    }
    return Color;
}

HRESULT WINAPI
DwmGetColorizationColor(DWORD *Color, BOOL *OpaqueBlend)
{
    COLORIZATION_PARAMETERS Parameters;
    BOOL Enabled = FALSE;
    HRESULT Result;

    if (Color == NULL || OpaqueBlend == NULL)
        return E_INVALIDARG;
    Result = DwmIsCompositionEnabled(&Enabled);
    if (Result != S_OK)
        return Result;
    if (!Enabled)
        return DWM_E_COMPOSITIONDISABLED;
    Result = DwmpGetColorizationParameters(&Parameters);
    if (Result != S_OK)
        return Result;
    *Color = BlendColorization(&Parameters);
    *OpaqueBlend = TRUE;
    return S_OK;
}

HRESULT WINAPI
DwmpSetColorizationParameters(const COLORIZATION_PARAMETERS *Parameters, BOOL DoNotPersist)
{
    DWM_COLORIZATION Request = {sizeof(Request), TRUE};
    DWORD Before = 0, After = 0;
    BOOL Opaque, Known;
    HRESULT Result;

    if (Parameters == NULL)
        return E_INVALIDARG;
    Known = DwmGetColorizationColor(&Before, &Opaque) == S_OK;
    if (!DoNotPersist)
    {
        Result = DwmPrivateWriteColorization(Parameters);
        if (FAILED(Result))
            return Result;
    }
    Request.Color = Parameters->Color;
    Request.Afterglow = Parameters->Afterglow;
    Request.ColorBalance = Parameters->ColorBalance;
    Request.AfterglowBalance = Parameters->AfterglowBalance;
    Request.BlurBalance = Parameters->BlurBalance;
    Request.EnableWindowColorization = Parameters->EnableWindowColorization != FALSE;
    Request.GlassAttribute = Parameters->GlassAttribute;
    Result = IconicResult((NTSTATUS)(LONG)NtUserCallOneParam((DWORD_PTR)&Request, DWM_ROUTINE_COLORIZATION));
    if (FAILED(Result) || !Known)
        return Result;
    Result = DwmGetColorizationColor(&After, &Opaque);
    if (Result == S_OK && After != Before)
        PostMessageW(HWND_BROADCAST, WM_DWMCOLORIZATIONCOLORCHANGED, After, Opaque);
    return Result;
}
