/*
 * PROJECT:     LiberNT DWM client API
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The thumbnail calls of the shell: queries by window and thumbnails in DirectComposition visuals
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define COBJMACROS
#include <stdarg.h>

#include <ndk/rtlfuncs.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "objbase.h"
#include "initguid.h"
#include "dxgi.h"
#include "dcomp.h"
#include "dwmapi.h"
#include <libernt/dwmframe.h>
#include <libernt/dxgi_dcomp.h>

HRESULT dwm_thumbnail_request(DWM_THUMBNAIL_REQUEST *Request, ULONG Action);

/* The content of a visual: only its surface token matters */
typedef struct _THUMBNAIL_CONTENT
{
    IDXGIObject IDXGIObject_iface;
    LONG References;
    ULONGLONG Token;
} THUMBNAIL_CONTENT;

static THUMBNAIL_CONTENT *
ContentFromObject(IDXGIObject *Object)
{
    return CONTAINING_RECORD(Object, THUMBNAIL_CONTENT, IDXGIObject_iface);
}

static HRESULT STDMETHODCALLTYPE
ContentQueryInterface(IDXGIObject *Object, REFIID Iid, void **Out)
{
    if (!IsEqualGUID(Iid, &IID_IUnknown) && !IsEqualGUID(Iid, &IID_IDXGIObject))
    {
        *Out = NULL;
        return E_NOINTERFACE;
    }
    IDXGIObject_AddRef(Object);
    *Out = Object;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE
ContentAddRef(IDXGIObject *Object)
{
    return InterlockedIncrement(&ContentFromObject(Object)->References);
}

static ULONG STDMETHODCALLTYPE
ContentRelease(IDXGIObject *Object)
{
    THUMBNAIL_CONTENT *Content = ContentFromObject(Object);
    LONG References = InterlockedDecrement(&Content->References);

    if (References == 0)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Content);
    return References;
}

static HRESULT STDMETHODCALLTYPE
ContentSetPrivateData(IDXGIObject *Object, REFGUID Guid, UINT Size, const void *Data)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE
ContentSetPrivateDataInterface(IDXGIObject *Object, REFGUID Guid, const IUnknown *Data)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE
ContentGetPrivateData(IDXGIObject *Object, REFGUID Guid, UINT *Size, void *Data)
{
    LIBERNT_DCOMP_SURFACE_TOKEN *Token = Data;

    if (!IsEqualGUID(Guid, &GUID_LiberNTDCompSurfaceToken) || Data == NULL || *Size < sizeof(*Token))
        return DXGI_ERROR_NOT_FOUND;
    Token->SurfaceToken = ContentFromObject(Object)->Token;
    *Size = sizeof(*Token);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
ContentGetParent(IDXGIObject *Object, REFIID Iid, void **Parent)
{
    *Parent = NULL;
    return E_NOINTERFACE;
}

static const IDXGIObjectVtbl ContentVtbl =
{
    ContentQueryInterface,
    ContentAddRef,
    ContentRelease,
    ContentSetPrivateData,
    ContentSetPrivateDataInterface,
    ContentGetPrivateData,
    ContentGetParent
};

static HRESULT
CreateVisual(IUnknown *Device, ULONGLONG Token, void **Visual)
{
    IDCompositionDevice2 *Device2;
    IDCompositionVisual2 *Created;
    THUMBNAIL_CONTENT *Content;
    HRESULT Result = IUnknown_QueryInterface(Device, &IID_IDCompositionDevice2, (void **)&Device2);

    if (FAILED(Result))
        return Result;
    Result = IDCompositionDevice2_CreateVisual(Device2, &Created);
    IDCompositionDevice2_Release(Device2);
    if (FAILED(Result))
        return Result;
    if (Token != 0)
    {
        Content = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Content));
        if (Content != NULL)
        {
            Content->IDXGIObject_iface.lpVtbl = &ContentVtbl;
            Content->References = 1;
            Content->Token = Token;
            Result = IDCompositionVisual2_SetContent(Created, (IUnknown *)&Content->IDXGIObject_iface);
            IDXGIObject_Release(&Content->IDXGIObject_iface);
        }
        else
        {
            Result = E_OUTOFMEMORY;
        }
    }
    if (FAILED(Result))
        IDCompositionVisual2_Release(Created);
    else
        *Visual = Created;
    return Result;
}

HRESULT WINAPI
DwmpQueryThumbnailType(HTHUMBNAIL Thumbnail, DWORD *Type)
{
    SIZE Size;
    HRESULT Result;

    if (Type == NULL)
        return E_INVALIDARG;
    Result = DwmQueryThumbnailSourceSize(Thumbnail, &Size);
    if (SUCCEEDED(Result))
        *Type = 0;
    return Result;
}

HRESULT WINAPI
DwmpRegisterThumbnail(HWND Destination, HWND Source, DWORD Flags, DWORD Reserved, HTHUMBNAIL *Thumbnail)
{
    UNREFERENCED_PARAMETER(Reserved);
    if (Flags != 0 || Thumbnail == NULL)
        return E_INVALIDARG;
    return DwmRegisterThumbnail(Destination, Source, Thumbnail);
}

HRESULT WINAPI
DwmpQueryWindowThumbnailSourceSize(HWND Window, BOOL ClientOnly, SIZE *Size)
{
    DWM_THUMBNAIL_REQUEST Request = {0};
    HRESULT Result;

    if (Size == NULL)
        return E_INVALIDARG;
    Request.Source = (ULONGLONG)(ULONG_PTR)Window;
    Request.ClientOnly = ClientOnly != FALSE;
    Result = dwm_thumbnail_request(&Request, DWM_THUMBNAIL_WINDOW_SIZE);
    if (SUCCEEDED(Result))
    {
        Size->cx = Request.Width;
        Size->cy = Request.Height;
    }
    return Result;
}

HRESULT WINAPI
DwmpCreateSharedThumbnailVisual(HWND Destination, HWND Source, DWORD Flags, const DWM_THUMBNAIL_PROPERTIES *Properties,
                                IUnknown *Device, void **Visual, HTHUMBNAIL *Thumbnail)
{
    DWM_THUMBNAIL_REQUEST Request = {0};
    HRESULT Result;

    /* What Windows 11 accepts; what 2 stands for is not known */
    if ((Flags != 0 && Flags != 2) || Properties == NULL || Device == NULL || Visual == NULL || Thumbnail == NULL)
        return E_INVALIDARG;
    Request.Dest = (ULONGLONG)(ULONG_PTR)Destination;
    Request.Source = (ULONGLONG)(ULONG_PTR)Source;
    Request.Shared = TRUE;
    Request.Properties = Properties->dwFlags;
    RtlCopyMemory(&Request.Destination, &Properties->rcDestination, sizeof(Request.Destination));
    RtlCopyMemory(&Request.SourceRect, &Properties->rcSource, sizeof(Request.SourceRect));
    Request.Opacity = Properties->opacity;
    Request.Visible = Properties->fVisible;
    Request.ClientOnly = Properties->fSourceClientAreaOnly;
    Result = dwm_thumbnail_request(&Request, DWM_THUMBNAIL_REGISTER);
    if (FAILED(Result))
        return Result;
    Result = CreateVisual(Device, DWM_THUMBNAIL_TOKEN | Request.Id, Visual);
    if (FAILED(Result))
        DwmUnregisterThumbnail((HTHUMBNAIL)(ULONG_PTR)Request.Id);
    else
        *Thumbnail = (HTHUMBNAIL)(ULONG_PTR)Request.Id;
    return Result;
}

/* TODO: the visual stays empty; no arguments are known that DwmpUpdateSharedMultiWindowVisual of Windows 11 accepts */
HRESULT WINAPI
DwmpCreateSharedMultiWindowVisual(HWND Destination, IUnknown *Device, void **Visual, HTHUMBNAIL *Thumbnail)
{
    DWM_THUMBNAIL_REQUEST Request = {0};
    HRESULT Result;

    if (Device == NULL || Visual == NULL || Thumbnail == NULL)
        return E_INVALIDARG;
    Request.Dest = Request.Source = (ULONGLONG)(ULONG_PTR)Destination;
    Request.Shared = TRUE;
    Result = dwm_thumbnail_request(&Request, DWM_THUMBNAIL_REGISTER);
    if (FAILED(Result))
        return Result;
    Result = CreateVisual(Device, 0, Visual);
    if (FAILED(Result))
        DwmUnregisterThumbnail((HTHUMBNAIL)(ULONG_PTR)Request.Id);
    else
        *Thumbnail = (HTHUMBNAIL)(ULONG_PTR)Request.Id;
    return Result;
}

HRESULT WINAPI
DwmpUpdateSharedMultiWindowVisual(HTHUMBNAIL Thumbnail, const HWND *Include, DWORD IncludeCount, const HWND *Exclude,
                                  DWORD ExcludeCount, const RECT *Source, const SIZE *Size, DWORD Flags)
{
    return E_INVALIDARG;
}
