/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A display removed while its PDEV is in use gives its device name back once the PDEV is gone
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "subsystems/win/win32k/gdi/eng/device.c"
#include <hostrt.h>

static ULONG Updates, Detaches, Unregistered, Dereferenced;
static BOOL InUse;
static MDEVOBJ Desktop;
static PDEVOBJ Global;

PMDEVOBJ gpmdev;
PPDEVOBJ gppdevDetached;

PVOID NTAPI PsGetCurrentProcessWin32Process(VOID) { return NULL; }
VOID NTAPI UserQueueDisplayConfigurationUpdate(VOID) { Updates++; }
VOID NTAPI UserQueueDisplayDetach(VOID) { Detaches++; }
VOID FASTCALL UserEnterExclusive(VOID) { }
VOID FASTCALL UserLeave(VOID) { }
BOOL FASTCALL UserIsEntered(VOID) { return FALSE; }
BOOL FASTCALL UserIsEnteredExclusive(VOID) { return TRUE; }
VOID APIENTRY EngAcquireSemaphore(HSEMAPHORE Semaphore) { }
VOID NTAPI EngAcquireSemaphoreShared(HSEMAPHORE Semaphore) { }
VOID APIENTRY EngReleaseSemaphore(HSEMAPHORE Semaphore) { }
BOOL NTAPI PDEVOBJ_bGraphicsDeviceInUse(PGRAPHICS_DEVICE pGraphicsDevice) { return InUse; }
NTSTATUS NTAPI IoUnregisterPlugPlayNotificationEx(PVOID Entry) { Unregistered++; return STATUS_SUCCESS; }
LONG_PTR FASTCALL ObfDereferenceObject(PVOID Object) { Dereferenced++; return 1; }

static PGRAPHICS_DEVICE AddDevice(PCWSTR NtName)
{
    PGRAPHICS_DEVICE Device = ExAllocatePoolZero(PagedPool, sizeof(*Device), GDITAG_GDEVICE);
    PGRAPHICS_DEVICE_NOTIFY Notify = ExAllocatePoolZero(NonPagedPool, sizeof(*Notify), GDITAG_GDEVICE);

    wcscpy(Device->szNtDeviceName, NtName);
    wcscpy(Device->szWinDeviceName, L"\\\\.\\DISPLAY9");
    Device->DeviceObject = (PDEVICE_OBJECT)Device;
    Device->FileObject = (PFILE_OBJECT)Device;
    Device->pDiplayDrivers = ExAllocatePoolZero(PagedPool, sizeof(WCHAR), GDITAG_DRVSUP);
    EngpLinkGraphicsDevice(Device);
    Notify->pGraphicsDevice = Device;
    InsertTailList(&gGraphicsDeviceNotifyList, &Notify->ListEntry);
    return Device;
}

static VOID Run(const char *Case, BOOL InUseAtRemoval, BOOL Primary)
{
    TARGET_DEVICE_REMOVAL_NOTIFICATION Notification = { 0 };
    PGRAPHICS_DEVICE Device;
    NTSTATUS Status;

    Updates = Detaches = Unregistered = Dereferenced = 0;
    InitializeListHead(&gGraphicsDeviceNotifyClosed);
    InitializeListHead(&gGraphicsDeviceNotifyList);
    InitializeListHead(&gGraphicsDeviceNotifyRetired);
    gpGraphicsDeviceFirst = gpGraphicsDeviceLast = NULL;
    gpmdev = &Desktop;
    Desktop.cDev = 1;
    Desktop.ppdevGlobal = &Global;
    Device = AddDevice(L"\\Device\\Video1");
    gpPrimaryGraphicsDevice = Primary ? Device : NULL;
    InUse = InUseAtRemoval;

    Notification.Event = GraphicsDeviceRemoveComplete;
    Status = EngpGraphicsDeviceNotification(&Notification,
                                            CONTAINING_RECORD(gGraphicsDeviceNotifyList.Flink, GRAPHICS_DEVICE_NOTIFY, ListEntry));
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the notification returned 0x%x", Case, Status);
    HOST_CHECK_MSG(EngpIsGraphicsDeviceRegistered(L"\\Device\\Video1") == (InUseAtRemoval || Primary),
                   "%s: wrong registration right after the removal", Case);
    HOST_CHECK_MSG(Updates == (InUseAtRemoval && !Primary), "%s: %u updates were queued", Case, Updates);

    EngpReleaseRemovedGraphicsDevices();
    HOST_CHECK_MSG(EngpIsGraphicsDeviceRegistered(L"\\Device\\Video1") == (InUseAtRemoval || Primary),
                   "%s: a device in use was released", Case);

    InUse = FALSE;
    EngpReleaseRemovedGraphicsDevices();
    HOST_CHECK_MSG(EngpIsGraphicsDeviceRegistered(L"\\Device\\Video1") == Primary, "%s: the removed device keeps its name", Case);
    HOST_CHECK_MSG(Unregistered == !Primary && Dereferenced == !Primary, "%s: %u notifications and %u files were released", Case,
                   Unregistered, Dereferenced);
    HOST_CHECK(Detaches == 0);
}

/* A removal query closes the device; an update that runs before the answer to the query may not open it again */
static VOID RunQuery(const char *Case, const GUID *Answer, ULONG Expected)
{
    TARGET_DEVICE_REMOVAL_NOTIFICATION Notification = { 0 };
    PGRAPHICS_DEVICE_NOTIFY Notify;
    NTSTATUS Status;

    Updates = Unregistered = Dereferenced = 0;
    InitializeListHead(&gGraphicsDeviceNotifyList);
    InitializeListHead(&gGraphicsDeviceNotifyRetired);
    InitializeListHead(&gGraphicsDeviceNotifyClosed);
    gpGraphicsDeviceFirst = gpGraphicsDeviceLast = gpPrimaryGraphicsDevice = NULL;
    InUse = FALSE;
    AddDevice(L"\\Device\\Video1");
    AddDevice(L"\\Device\\Video2");
    Notify = CONTAINING_RECORD(gGraphicsDeviceNotifyList.Flink, GRAPHICS_DEVICE_NOTIFY, ListEntry);

    Notification.Event = GraphicsDeviceQueryRemove;
    Status = EngpGraphicsDeviceNotification(&Notification, Notify);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the query returned 0x%x", Case, Status);
    HOST_CHECK_MSG(Dereferenced == 1, "%s: %u files were closed", Case, Dereferenced);
    EngpReleaseRemovedGraphicsDevices();
    HOST_CHECK_MSG(EngpIsGraphicsDeviceRegistered(L"\\Device\\Video1"), "%s: an update opens the closed device again", Case);
    HOST_CHECK_MSG(EngpIsGraphicsDeviceRegistered(L"\\Device\\Video2"), "%s: the other device is gone", Case);
    HOST_CHECK_MSG(Unregistered == 0, "%s: the answer to the query will not be heard", Case);
    if (Unregistered != 0)
        return;

    Notification.Event = *Answer;
    Status = EngpGraphicsDeviceNotification(&Notification, Notify);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the answer returned 0x%x", Case, Status);
    HOST_CHECK_MSG(!EngpIsGraphicsDeviceRegistered(L"\\Device\\Video1"), "%s: the name stays taken", Case);
    HOST_CHECK_MSG(Updates == Expected, "%s: %u updates were queued", Case, Updates);
    HOST_CHECK_MSG(Unregistered == 1, "%s: %u notifications were released", Case, Unregistered);
    HOST_CHECK_MSG(Dereferenced == 1, "%s: %u files were closed", Case, Dereferenced);
}

int main(void)
{
    static const GUID Cancelled = { 0xcb3a4007, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

    RunQuery("removed", &GraphicsDeviceRemoveComplete, 0);
    RunQuery("cancelled", &Cancelled, 1);
    Run("idle", FALSE, FALSE);
    Run("in use", TRUE, FALSE);
    Run("primary", FALSE, TRUE);
    return HOST_CHECK_DONE();
}
