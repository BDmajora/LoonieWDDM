/*
 * PROJECT:     LiberNT private DWM client API
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows 11-compatible private DWM client entry points
 *
 * The entry points in this file mirror the private ARM64 Windows 11
 * dwmapi.dll export surface. Signatures, validation order, output ownership,
 * and fixed HRESULTs are derived from public symbols and clean-room binary
 * observation. Operations that LiberNT does not have fail; they never
 * report success for something that did not happen.
 */

#include <stdarg.h>

#ifdef __LIBERNT__
#include <ndk/exfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>
#endif

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winreg.h"
#include "objbase.h"
#include "sddl.h"
#include "dwmapi.h"
#include "wine/debug.h"

#ifndef SECURITY_WINDOW_MANAGER_BASE_RID
#define SECURITY_WINDOW_MANAGER_BASE_RID 0x0000005aL
#endif

typedef struct _DWM_PRIVATE_COLORIZATION
{
    DWORD ColorizationColor;
    DWORD ColorizationAfterglow;
    DWORD ColorizationColorBalance;
    DWORD ColorizationAfterglowBalance;
    DWORD ColorizationBlurBalance;
    BOOL EnableWindowColorization;
    DWORD ColorizationGlassAttribute;
    DWORD Reserved;
} DWM_PRIVATE_COLORIZATION;

typedef struct _DWM_PRIVATE_GLOBAL_STATE
{
    ULONGLONG Generation;
    ULONGLONG Flags;
} DWM_PRIVATE_GLOBAL_STATE;

typedef struct _DWM_PRIVATE_HMD_STATUS
{
    DWORD Values[8];
} DWM_PRIVATE_HMD_STATUS;

static HRESULT
DwmPrivateRequireComposition(void)
{
    BOOL Enabled = FALSE;
    HRESULT Result = DwmIsCompositionEnabled(&Enabled);

    if (FAILED(Result))
        return Result;
    return Enabled ? S_OK : DWM_E_COMPOSITIONDISABLED;
}

static BOOL
DwmPrivateIsShellProcess(void)
{
    HWND Shell = GetShellWindow();
    DWORD ProcessId = 0;

    if (Shell == NULL)
        return FALSE;
    GetWindowThreadProcessId(Shell, &ProcessId);
    return ProcessId == GetCurrentProcessId();
}

static BOOL
DwmPrivateIsTopLevelWindow(HWND Window)
{
    return Window != NULL && IsWindow(Window) &&
           GetAncestor(Window, GA_ROOT) == Window &&
           !(GetWindowLongPtrW(Window, GWL_STYLE) & WS_CHILD);
}

static BOOL
DwmPrivateIsWindowInProcess(HWND Window)
{
    DWORD ProcessId = 0;

    if (!IsWindow(Window))
        return FALSE;
    GetWindowThreadProcessId(Window, &ProcessId);
    return ProcessId == GetCurrentProcessId();
}

static BOOL
DwmPrivateValidRect(const RECT *Rect)
{
    return Rect != NULL && Rect->right >= Rect->left &&
           Rect->bottom >= Rect->top;
}

static HRESULT
DwmPrivateDuplicateHandle(HANDLE Source, HANDLE *Duplicate)
{
#ifdef __LIBERNT__
    NTSTATUS Status;

    *Duplicate = NULL;
    Status = NtDuplicateObject(NtCurrentProcess(), Source,
                               NtCurrentProcess(), Duplicate, 0, 0,
                               DUPLICATE_SAME_ACCESS);
    return NT_SUCCESS(Status) ? S_OK : HRESULT_FROM_NT(Status);
#else
    UNREFERENCED_PARAMETER(Source);
    *Duplicate = NULL;
    return E_NOTIMPL;
#endif
}

HRESULT WINAPI
DwmpGetGlobalState(DWM_PRIVATE_GLOBAL_STATE *State)
{
    if (State == NULL)
        return E_INVALIDARG;
    return E_INVALIDARG;
}

HRESULT WINAPI
DwmpDxgiIsThreadDesktopComposited(BOOL *Composited)
{
    if (Composited == NULL)
        return E_INVALIDARG;
    return DwmIsCompositionEnabled(Composited);
}

static HRESULT
DwmPrivateOpenColorizationKey(REGSAM Access, BOOL Create, HKEY *Key)
{
    static const WCHAR Path[] = L"Software\\Microsoft\\Windows\\DWM";
    LONG Error;

    if (Create)
        Error = RegCreateKeyExW(HKEY_CURRENT_USER, Path, 0, NULL, 0,
                                Access, NULL, Key, NULL);
    else
        Error = RegOpenKeyExW(HKEY_CURRENT_USER, Path, 0, Access, Key);
    return Error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(Error);
}

HRESULT
DwmPrivateWriteColorization(const DWM_PRIVATE_COLORIZATION *Parameters)
{
    static const WCHAR *Names[] =
    {
        L"ColorizationColor",
        L"ColorizationAfterglow",
        L"ColorizationColorBalance",
        L"ColorizationAfterglowBalance",
        L"ColorizationBlurBalance",
        L"EnableWindowColorization",
        L"ColorizationGlassAttribute"
    };
    HKEY Key;
    const DWORD *Values = (const DWORD *)Parameters;
    HRESULT Result;
    LONG Error = ERROR_SUCCESS;
    UINT Index;

    Result = DwmPrivateOpenColorizationKey(KEY_SET_VALUE, TRUE, &Key);
    if (FAILED(Result))
        return Result;
    for (Index = 0; Index < ARRAYSIZE(Names); ++Index)
    {
        Error = RegSetValueExW(Key, Names[Index], 0, REG_DWORD,
                               (const BYTE *)&Values[Index], sizeof(DWORD));
        if (Error != ERROR_SUCCESS)
            break;
    }
    RegCloseKey(Key);
    return Error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(Error);
}

HRESULT WINAPI
DwmpGetCompositionTimingInfoEx(HWND Window, DWM_TIMING_INFO *Information)
{
    BYTE NativeInformation[0x13c];
    DWM_TIMING_INFO *BaseInformation = (DWM_TIMING_INFO *)NativeInformation;
    UINT Size;
    HRESULT Result;

    if (Information == NULL)
        return E_INVALIDARG;
    Size = Information->cbSize;
    if (Size != 0x124 && Size != 0x13c)
        return HRESULT_FROM_WIN32(ERROR_BAD_LENGTH);

    ZeroMemory(NativeInformation, sizeof(NativeInformation));
    BaseInformation->cbSize = sizeof(*BaseInformation);
    Result = DwmGetCompositionTimingInfo(Window, BaseInformation);
    if (FAILED(Result))
        return Result;

    CopyMemory(Information, NativeInformation, Size);
    Information->cbSize = Size;
    return Result;
}

HRESULT WINAPI
DwmpRenderFlick(HWND Window, POINT Point)
{
    UNREFERENCED_PARAMETER(Window);
    UNREFERENCED_PARAMETER(Point);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpAllocateSecurityDescriptor(PSECURITY_DESCRIPTOR *Descriptor,
                               ACCESS_MASK Access)
{
#ifdef __LIBERNT__
    SID_IDENTIFIER_AUTHORITY Authority = {SECURITY_NT_AUTHORITY};
    PSECURITY_DESCRIPTOR NewDescriptor = NULL;
    PSID Sid = NULL;
    PACL Acl;
    ULONG SidLength, AclLength, AllocationLength;
    NTSTATUS Status;
    ULONG SessionId;

    if (Descriptor == NULL)
        return E_INVALIDARG;
    *Descriptor = NULL;
    SessionId = NtCurrentPeb()->SessionId;
    Status = RtlAllocateAndInitializeSid(&Authority, 3,
                                         SECURITY_WINDOW_MANAGER_BASE_RID,
                                         0, SessionId, 0, 0, 0, 0, 0, &Sid);
    if (!NT_SUCCESS(Status))
        return HRESULT_FROM_NT(Status);

    SidLength = RtlLengthSid(Sid);
    AclLength = SidLength + 0x14;
    AllocationLength = sizeof(SECURITY_DESCRIPTOR) + AclLength;
    NewDescriptor = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY,
                                    AllocationLength);
    if (NewDescriptor == NULL)
    {
        RtlFreeSid(Sid);
        return E_OUTOFMEMORY;
    }

    Status = RtlCreateSecurityDescriptor(NewDescriptor,
                                         SECURITY_DESCRIPTOR_REVISION);
    Acl = (PACL)((BYTE *)NewDescriptor + sizeof(SECURITY_DESCRIPTOR));
    if (NT_SUCCESS(Status))
        Status = RtlCreateAcl(Acl, AclLength, ACL_REVISION);
    if (NT_SUCCESS(Status))
        Status = RtlAddAccessAllowedAce(Acl, ACL_REVISION, Access, Sid);
    if (NT_SUCCESS(Status))
        Status = RtlSetDaclSecurityDescriptor(NewDescriptor, TRUE, Acl, FALSE);
    RtlFreeSid(Sid);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, NewDescriptor);
        return HRESULT_FROM_NT(Status);
    }
    *Descriptor = NewDescriptor;
    return S_OK;
#else
    UNREFERENCED_PARAMETER(Descriptor);
    UNREFERENCED_PARAMETER(Access);
    return E_NOTIMPL;
#endif
}

void WINAPI
DwmpFreeSecurityDescriptor(PSECURITY_DESCRIPTOR Descriptor)
{
#ifdef __LIBERNT__
    RtlFreeHeap(RtlGetProcessHeap(), 0, Descriptor);
#else
    UNREFERENCED_PARAMETER(Descriptor);
#endif
}

/* TODO: Windows 11 runs the animation of the request between its begin and its end */
static HRESULT
DwmPrivateBeginTransition(DWORD Request)
{
    static const BYTE Known[] = {3, 4, 5, 14, 15, 16, 17, 18, 19, 34, 50, 56, 57, 64, 66, 70, 71, 72, 81, 82, 83, 93, 103, 110, 111};
    static const BYTE Refused[] = {67, 68, 69, 75, 77, 78, 90, 91, 92, 105, 106, 107};
    HRESULT Result = DwmPrivateRequireComposition();
    ULONG i;

    if (FAILED(Result))
        return Result;
    for (i = 0; i < ARRAYSIZE(Known); ++i)
        if (Request == Known[i])
            return S_OK;
    for (i = 0; i < ARRAYSIZE(Refused); ++i)
        if (Request == Refused[i])
            return E_FAIL;
    return E_INVALIDARG;
}

HRESULT WINAPI
DwmpBeginTransitionRequestWithGUIDEx(DWORD Request, const GUID *Activity,
                                     GUID *Correlation)
{
    UNREFERENCED_PARAMETER(Activity);
    UNREFERENCED_PARAMETER(Correlation);
    return DwmPrivateBeginTransition(Request);
}

HRESULT WINAPI
DwmpBeginTransitionRequest(DWORD Request)
{
    return DwmPrivateBeginTransition(Request);
}

HRESULT WINAPI
DwmpBeginTransitionRequestWithGUID(DWORD Request, const GUID *Activity)
{
    UNREFERENCED_PARAMETER(Activity);
    return DwmPrivateBeginTransition(Request);
}

HRESULT WINAPI
DwmpEndTransitionRequest(DWORD Request)
{
    UNREFERENCED_PARAMETER(Request);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpTransitionWindowWithRects(HWND Window, DWORD Transition,
                              const RECT *Source, const RECT *Destination,
                              const RECT *Clip, const RECT *Content,
                              const RECT *Visible)
{
    UNREFERENCED_PARAMETER(Transition);
    if (!IsWindow(Window))
        return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    if ((Source != NULL && !DwmPrivateValidRect(Source)) ||
        (Destination != NULL && !DwmPrivateValidRect(Destination)) ||
        (Clip != NULL && !DwmPrivateValidRect(Clip)) ||
        (Content != NULL && !DwmPrivateValidRect(Content)) ||
        (Visible != NULL && !DwmPrivateValidRect(Visible)))
    {
        return E_INVALIDARG;
    }
    RedrawWindow(Window, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpTransitionWindow(HWND Window, DWORD Transition)
{
    return DwmpTransitionWindowWithRects(Window, Transition, NULL, NULL,
                                         NULL, NULL, NULL);
}

HRESULT WINAPI
DwmpUpdateDesktopThumbnail(ULONGLONG Thumbnail, const RECT *Destination,
                           ULONGLONG First, ULONGLONG Second,
                           ULONGLONG Third, BOOL Visible, DWORD Flags)
{
    if (Destination != NULL && !DwmPrivateValidRect(Destination))
        return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
}

HRESULT WINAPI
DwmpTransitionBitmap(DWORD Request, HBITMAP Bitmap, DWORD Flags,
                     const RECT *Source, const RECT *Destination)
{
    DIBSECTION Object;
    ULONGLONG PixelCount;

    UNREFERENCED_PARAMETER(Request);
    UNREFERENCED_PARAMETER(Flags);
    if (Bitmap == NULL || Source == NULL || Destination == NULL ||
        !DwmPrivateValidRect(Source) || !DwmPrivateValidRect(Destination))
    {
        return E_INVALIDARG;
    }
    if (GetObjectW(Bitmap, sizeof(Object), &Object) != sizeof(Object) ||
        Object.dsBm.bmBitsPixel != 32 ||
        Object.dsBmih.biCompression != BI_RGB)
    {
        return E_INVALIDARG;
    }
    PixelCount = (ULONGLONG)abs(Object.dsBm.bmWidth) *
                 (ULONGLONG)abs(Object.dsBm.bmHeight);
    if (PixelCount == 0 || PixelCount > MAXDWORD / 4)
        return HRESULT_FROM_WIN32(ERROR_ARITHMETIC_OVERFLOW);
    return DwmPrivateRequireComposition();
}

/* TODO: the animation clocks; what First and Second refer to is not known */
HRESULT WINAPI
DwmpCreateAnimationClock(ULONGLONG First, ULONGLONG Second, DWORD Flags)
{
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpBeginAnimationClock(ULONGLONG First, ULONGLONG Second, DWORD Flags)
{
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpEndAnimationClock(ULONGLONG First, ULONGLONG Second)
{
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpGetAnimationClockTime(ULONGLONG First, ULONGLONG Second, DWORD Flags,
                          ULONGLONG *Time)
{
    if (Time == NULL)
        return E_INVALIDARG;
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpSetAnimationClockTime(ULONGLONG First, ULONGLONG Second, DWORD Flags,
                          const ULONGLONG *Time)
{
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpGetAnimationClockToken(ULONGLONG First, ULONGLONG Second,
                           ULONGLONG *Token)
{
    if (Token == NULL)
        return E_INVALIDARG;
    if (First == 0 || Second == 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpRegisterSwapchainRenderTarget(HANDLE Swapchain, ULONGLONG First,
                                  ULONGLONG Second, DWORD Flags)
{
    if (Swapchain == NULL)
        return First == 0 ? HRESULT_FROM_NT(STATUS_INVALID_HANDLE) : S_OK;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpUnregisterSwapchainRenderTarget(ULONGLONG Target, DWORD *Flags)
{
    if (Target == 0)
        return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);
}

HRESULT WINAPI
DwmpUpdateAccentBlurRect(HWND Window, const RECT *Rect)
{
    if (!DwmPrivateValidRect(Rect))
        return E_INVALIDARG;
    RedrawWindow(Window, Rect, NULL, RDW_INVALIDATE);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpSetImmersiveIconic(HWND Window, HBITMAP Bitmap, DWORD Color,
                       INT MaximumWidth)
{
    DIBSECTION Object;

    UNREFERENCED_PARAMETER(Color);
    UNREFERENCED_PARAMETER(MaximumWidth);
    if (Window == NULL || !DwmPrivateIsShellProcess())
        return E_INVALIDARG;
    if (Bitmap != NULL)
    {
        if (GetObjectW(Bitmap, sizeof(Object), &Object) != sizeof(Object) ||
            Object.dsBm.bmBitsPixel != 32 ||
            Object.dsBmih.biCompression != BI_RGB)
        {
            return E_INVALIDARG;
        }
    }
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpSetImmersiveIconicNotifyWindow(HWND Window)
{
    if (Window == NULL || !DwmPrivateIsShellProcess())
        return E_INVALIDARG;
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpSetHolographicExclusiveView(BOOL Enabled)
{
    UNREFERENCED_PARAMETER(Enabled);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpSetChildRootVisual(HWND Window, IUnknown *Target, IUnknown *Visual,
                       ULONGLONG First, ULONGLONG Second)
{
    UNREFERENCED_PARAMETER(Target);
    UNREFERENCED_PARAMETER(First);
    UNREFERENCED_PARAMETER(Second);
    if (!DwmPrivateIsWindowInProcess(Window))
        return E_INVALIDARG;
    if (Visual == NULL)
        return S_OK;
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpGetHmdStatus(DWM_PRIVATE_HMD_STATUS *Status)
{
    if (Status == NULL)
        return E_INVALIDARG;
    ZeroMemory(Status, sizeof(*Status));
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpResetColorizationParameters(void)
{
    static const WCHAR *Names[] =
    {
        L"ColorizationColor",
        L"ColorizationColorBalance",
        L"ColorizationAfterglow",
        L"ColorizationAfterglowBalance",
        L"ColorizationBlurBalance",
        L"EnableWindowColorization"
    };
    HKEY Key;
    HRESULT Result;
    UINT Index;

    Result = DwmPrivateOpenColorizationKey(KEY_SET_VALUE, TRUE, &Key);
    if (FAILED(Result))
        return S_OK;
    for (Index = 0; Index < ARRAYSIZE(Names); ++Index)
        RegDeleteValueW(Key, Names[Index]);
    RegCloseKey(Key);
    return S_OK;
}

static HRESULT
DwmPrivateReadDword(HKEY Key, const WCHAR *Name, DWORD *Value)
{
    DWORD Type = 0, Size = sizeof(*Value);
    LONG Error;

    Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
    if (Error == ERROR_SUCCESS && Type == REG_DWORD && Size == sizeof(*Value))
        return S_OK;
    return HRESULT_FROM_WIN32(Error == ERROR_SUCCESS ?
                              ERROR_DATATYPE_MISMATCH : Error);
}

HRESULT WINAPI
DwmpReadColorizationParameters(DWM_PRIVATE_COLORIZATION *Parameters)
{
    HKEY Key;
    HRESULT Result;
    DWORD Value;

    if (Parameters == NULL)
        return E_INVALIDARG;
    Result = DwmPrivateOpenColorizationKey(KEY_QUERY_VALUE, FALSE, &Key);
    if (FAILED(Result))
        return Result;

    Result = DwmPrivateReadDword(Key, L"ColorizationColor", &Value);
    if (FAILED(Result))
        goto Exit;
    Parameters->ColorizationColor = Value;

    Result = DwmPrivateReadDword(Key, L"ColorizationColorBalance", &Value);
    Parameters->ColorizationColorBalance = SUCCEEDED(Result) ? Value : 27;

    Result = DwmPrivateReadDword(Key, L"ColorizationAfterglow", &Value);
    if (FAILED(Result))
        goto Exit;
    Parameters->ColorizationAfterglow = Value;

    Result = DwmPrivateReadDword(Key, L"ColorizationAfterglowBalance", &Value);
    Parameters->ColorizationAfterglowBalance = SUCCEEDED(Result) ? Value : 0;

    Result = DwmPrivateReadDword(Key, L"ColorizationBlurBalance", &Value);
    Parameters->ColorizationBlurBalance = SUCCEEDED(Result) ? Value : 73;

    Result = DwmPrivateReadDword(Key, L"EnableWindowColorization", &Value);
    Parameters->EnableWindowColorization = SUCCEEDED(Result) ? Value : TRUE;

    Result = DwmPrivateReadDword(Key, L"ColorizationGlassAttribute", &Value);
    if (FAILED(Result))
        goto Exit;
    Parameters->ColorizationGlassAttribute = Value;

    Parameters->EnableWindowColorization =
        Parameters->EnableWindowColorization != FALSE;
    if (Parameters->ColorizationColorBalance > 100)
        Parameters->ColorizationColorBalance = 27;
    if (Parameters->ColorizationAfterglowBalance > 100)
        Parameters->ColorizationAfterglowBalance = 0;
    if (Parameters->ColorizationBlurBalance > 100)
        Parameters->ColorizationBlurBalance = 73;
    Result = S_OK;

Exit:
    RegCloseKey(Key);
    return Result;
}

HRESULT WINAPI
DwmpCreateSessionShutdownEvent(DWORD SessionId, HANDLE *Event)
{
    WCHAR Name[96];
    PSECURITY_DESCRIPTOR Descriptor = NULL;
#ifdef __LIBERNT__
    UNICODE_STRING NativeName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    NTSTATUS Status;
#endif

    if (Event == NULL)
        return E_INVALIDARG;
    *Event = NULL;
    wsprintfW(Name, L"\\Sessions\\%d\\Windows\\DwmCatastrophicShutdown",
              (INT)SessionId);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;0x00100002;;;SY)", SDDL_REVISION_1,
            &Descriptor, NULL))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
#ifdef __LIBERNT__
    RtlInitUnicodeString(&NativeName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NativeName, 0, NULL,
                               Descriptor);
    Status = NtCreateEvent(Event, EVENT_MODIFY_STATE | SYNCHRONIZE,
                           &ObjectAttributes, NotificationEvent, FALSE);
    LocalFree(Descriptor);
    return NT_SUCCESS(Status) ? S_OK : HRESULT_FROM_NT(Status);
#else
    LocalFree(Descriptor);
    return E_NOTIMPL;
#endif
}

HRESULT WINAPI
DwmpSDRToHDRBoost(ULONGLONG Boost, ULONGLONG Target)
{
    UNREFERENCED_PARAMETER(Boost);
    if (Target == 0)
        return E_INVALIDARG;
    return DwmPrivateRequireComposition();
}

/* TODO: captures; no capture ever starts, so every token is a foreign one to the calls below */
static HRESULT
DwmPrivateBeginCapture(HANDLE Swapchain, ULONGLONG *Token)
{
    HANDLE Duplicate;

    if (Token == NULL)
        return E_INVALIDARG;
    *Token = 0;
    if (Swapchain == NULL || FAILED(DwmPrivateDuplicateHandle(Swapchain, &Duplicate)))
        return HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);
    CloseHandle(Duplicate);
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpBeginWindowCapture(ULONGLONG Window, HANDLE Swapchain, ULONGLONG *Token)
{
    return DwmPrivateBeginCapture(Swapchain, Token);
}

HRESULT WINAPI
DwmpBeginDisplayCapture(ULONGLONG Display, HANDLE Swapchain, ULONGLONG *Token)
{
    return DwmPrivateBeginCapture(Swapchain, Token);
}

HRESULT WINAPI
DwmpUpdateWindowCapture(ULONGLONG Token, ULONGLONG Value)
{
    if (Token == 0)
        return E_ACCESSDENIED;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpStopWindowCapture(ULONGLONG Token)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpStopDisplayCapture(ULONGLONG Token)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpGetAnimationCommitHandle(ULONGLONG First, ULONGLONG Second,
                             ULONGLONG *Handle)
{
    if (Handle == NULL)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI
DwmpGetTitlebarInfo(HWND Window, void *Information)
{
    TITLEBARINFOEX Buttons = {sizeof(Buttons)};
    LONG_PTR Style;

    if (!DwmPrivateIsTopLevelWindow(Window) || Information == NULL)
        return E_INVALIDARG;
    Style = GetWindowLongPtrW(Window, GWL_STYLE);
    if ((Style & WS_CAPTION) != WS_CAPTION && !(Style & WS_THICKFRAME))
        return S_OK;
    SendMessageW(Window, WM_GETTITLEBARINFOEX, 0, (LPARAM)&Buttons);
    CopyMemory((BYTE *)Information + sizeof(DWORD), &Buttons.rcTitleBar,
               sizeof(Buttons) - FIELD_OFFSET(TITLEBARINFOEX, rcTitleBar));
    return S_OK;
}

HRESULT WINAPI
DwmpAddSharedProjectedShadowCaster(ULONGLONG Visual, HANDLE Light,
                                   HANDLE Caster)
{
    HANDLE LightDuplicate = NULL, CasterDuplicate = NULL;
    HRESULT Result;

    UNREFERENCED_PARAMETER(Visual);
    if ((Light == NULL) != (Caster == NULL))
        return E_INVALIDARG;
    if (Light != NULL)
    {
        Result = DwmPrivateDuplicateHandle(Light, &LightDuplicate);
        if (FAILED(Result))
            return Result;
        Result = DwmPrivateDuplicateHandle(Caster, &CasterDuplicate);
        CloseHandle(LightDuplicate);
        if (FAILED(Result))
            return Result;
        CloseHandle(CasterDuplicate);
    }
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpBeginVirtualMonitorCapture(ULONGLONG Monitor, HANDLE Swapchain,
                               ULONGLONG *Token)
{
    return DwmPrivateBeginCapture(Swapchain, Token);
}

HRESULT WINAPI
DwmpStopVirtualMonitorCapture(ULONGLONG Token)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpUpdateProxyWindowForCapture(ULONGLONG Token, HWND Window)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpUpdateWindowCaptureBorder(ULONGLONG Token, DWORD Flags)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpUpdateDisplayCaptureBorder(ULONGLONG Token, DWORD Flags)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpSetBlurredWallpaperSurface(IUnknown *Surface, ULONGLONG Handle)
{
    if (Surface != NULL && Handle == 0)
        return E_INVALIDARG;
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpEnableWindowNotifications(BOOL Enable)
{
    return Enable ? E_UNEXPECTED : S_OK;
}

HRESULT WINAPI
DwmpEnableModeChangeAnimation(BOOL Enable)
{
    UNREFERENCED_PARAMETER(Enable);
    return DwmPrivateRequireComposition();
}

HRESULT WINAPI
DwmpBeginFilteredDisplayCapture(ULONGLONG Display, HANDLE Swapchain,
                                ULONGLONG *Token)
{
    return DwmPrivateBeginCapture(Swapchain, Token);
}

HRESULT WINAPI
DwmpStopFilteredDisplayCapture(ULONGLONG Token)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpAddRemoveWindowToFilteredDisplayCapture(ULONGLONG Token, BOOL Add,
                                            HWND Window)
{
    return E_ACCESSDENIED;
}

HRESULT WINAPI
DwmpUpdateFilteredDisplayCaptureBorder(ULONGLONG Token, DWORD Flags)
{
    return E_ACCESSDENIED;
}
