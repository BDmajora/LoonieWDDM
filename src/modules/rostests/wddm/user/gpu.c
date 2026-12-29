/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Access to the test GPU, its miniport and the miniport's call trace from the tests
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>

#define HARDWARE_ID     L"PCI\\VEN_1234&DEV_4C57"
#define INF_NAME        L"wddmgpu.inf"
#define CHUNK           256

static const char *const DdiNames[] =
{
    "None",
#define TESTGPU_DDI_NAME(Name) #Name,
    TESTGPU_DDI_LIST(TESTGPU_DDI_NAME)
#undef TESTGPU_DDI_NAME
};

const char *DdiName(ULONG Ddi)
{
    return Ddi < ARRAYSIZE(DdiNames) ? DdiNames[Ddi] : "?";
}

NTSTATUS GpuEscape(D3DKMT_HANDLE Adapter, TESTGPU_ESCAPE *Escape, ULONG Size)
{
    D3DKMT_ESCAPE Args = {0};

    Escape->Magic = TESTGPU_ESCAPE_MAGIC;
    Args.hAdapter = Adapter;
    Args.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Args.pPrivateDriverData = Escape;
    Args.PrivateDriverDataSize = Size;
    return D3DKMTEscape(&Args);
}

BOOL GpuInstall(void)
{
    WCHAR Path[MAX_PATH], *Name;
    BOOL Reboot = FALSE;
    DWORD Length = GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));

    Name = wcsrchr(Path, L'\\');
    if (!Length || !Name || Name - Path + 1 + ARRAYSIZE(INF_NAME) > ARRAYSIZE(Path))
        return FALSE;
    wcscpy(Name + 1, INF_NAME);
    if (UpdateDriverForPlugAndPlayDevicesW(NULL, HARDWARE_ID, Path, INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE, &Reboot))
        return TRUE;
    trace("installing %ls failed: %lu\n", Path, GetLastError());
    return FALSE;
}

BOOL GpuOpen(GPU *Gpu)
{
    D3DKMT_ADAPTERINFO Adapters[16];
    D3DKMT_ENUMADAPTERS2 Enum = {ARRAYSIZE(Adapters), Adapters};
    D3DKMT_QUERY_DEVICE_IDS Ids;
    D3DKMT_QUERYADAPTERINFO Query;
    D3DKMT_CLOSEADAPTER Close;
    NTSTATUS Status;
    ULONG Index;

    ZeroMemory(Gpu, sizeof(*Gpu));
    ZeroMemory(Adapters, sizeof(Adapters));
    Status = D3DKMTEnumAdapters2(&Enum);
    if (!NT_SUCCESS(Status))
    {
        trace("D3DKMTEnumAdapters2 failed: %08lx\n", Status);
        return FALSE;
    }
    for (Index = 0; Index < Enum.NumAdapters; Index++)
    {
        ZeroMemory(&Ids, sizeof(Ids));
        ZeroMemory(&Query, sizeof(Query));
        Query.hAdapter = Adapters[Index].hAdapter;
        Query.Type = KMTQAITYPE_PHYSICALADAPTERDEVICEIDS;
        Query.pPrivateDriverData = &Ids;
        Query.PrivateDriverDataSize = sizeof(Ids);
        Status = D3DKMTQueryAdapterInfo(&Query);
        if (!Gpu->Adapter && NT_SUCCESS(Status) && Ids.DeviceIds.VendorID == TESTGPU_VENDOR_ID &&
            Ids.DeviceIds.DeviceID == TESTGPU_DEVICE_ID)
        {
            Gpu->Adapter = Adapters[Index].hAdapter;
            Gpu->Luid = Adapters[Index].AdapterLuid;
            Gpu->Sources = Adapters[Index].NumOfSources;
            Query.Type = KMTQAITYPE_DRIVERVERSION;
            Query.pPrivateDriverData = &Gpu->DriverVersion;
            Query.PrivateDriverDataSize = sizeof(Gpu->DriverVersion);
            Status = D3DKMTQueryAdapterInfo(&Query);
            ok(Status == STATUS_SUCCESS, "The driver version is not available: %08lx\n", Status);
            continue;
        }
        Close.hAdapter = Adapters[Index].hAdapter;
        D3DKMTCloseAdapter(&Close);
    }
    return Gpu->Adapter != 0;
}

BOOL GpuMap(GPU *Gpu)
{
    TESTGPU_ESCAPE Escape = {0};
    NTSTATUS Status;

    Escape.Operation = TESTGPU_ESCAPE_MAP;
    Status = GpuEscape(Gpu->Adapter, &Escape, sizeof(Escape));
    ok(Status == STATUS_SUCCESS, "Mapping the registers failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    Gpu->Registers = (volatile UCHAR *)(ULONG_PTR)Escape.First;
    Gpu->Trace = (const TESTGPU_TRACE *)(ULONG_PTR)Escape.Last;
    return TRUE;
}

void GpuClose(GPU *Gpu)
{
    D3DKMT_CLOSEADAPTER Close = {Gpu->Adapter};
    NTSTATUS Status;

    if (Gpu->Registers)
    {
        TESTGPU_ESCAPE Escape = {0};

        Escape.Operation = TESTGPU_ESCAPE_UNMAP;
        Status = GpuEscape(Gpu->Adapter, &Escape, sizeof(Escape));
        ok(Status == STATUS_SUCCESS, "Unmapping the registers failed: %08lx\n", Status);
        Gpu->Registers = NULL;
        Gpu->Trace = NULL;
    }
    Status = D3DKMTCloseAdapter(&Close);
    ok(Status == STATUS_SUCCESS, "D3DKMTCloseAdapter failed: %08lx\n", Status);
    Gpu->Adapter = 0;
}

ULONG GpuRead(const GPU *Gpu, ULONG Register)
{
    TESTGPU_ESCAPE Escape = {0};
    NTSTATUS Status;

    if (Gpu->Registers)
        return *(volatile ULONG *)(Gpu->Registers + Register);
    Escape.Operation = TESTGPU_ESCAPE_READ;
    Escape.Offset = Register;
    Status = GpuEscape(Gpu->Adapter, &Escape, sizeof(Escape));
    ok(Status == STATUS_SUCCESS, "Reading register %#lx failed: %08lx\n", Register, Status);
    return Escape.Value;
}

void GpuWrite(const GPU *Gpu, ULONG Register, ULONG Value)
{
    TESTGPU_ESCAPE Escape = {0};
    NTSTATUS Status;

    if (Gpu->Registers)
    {
        *(volatile ULONG *)(Gpu->Registers + Register) = Value;
        return;
    }
    Escape.Operation = TESTGPU_ESCAPE_WRITE;
    Escape.Offset = Register;
    Escape.Value = Value;
    Status = GpuEscape(Gpu->Adapter, &Escape, sizeof(Escape));
    ok(Status == STATUS_SUCCESS, "Writing register %#lx failed: %08lx\n", Register, Status);
}

LONG64 GpuMark(const GPU *Gpu)
{
    TESTGPU_ESCAPE Escape = {0};
    NTSTATUS Status;

    if (Gpu->Trace)
        return ReadAcquire64(&Gpu->Trace->Count) + 1;
    Escape.Operation = TESTGPU_ESCAPE_TRACE;
    Status = GpuEscape(Gpu->Adapter, &Escape, FIELD_OFFSET(TESTGPU_ESCAPE, Records));
    ok(Status == STATUS_SUCCESS, "Reading the trace position failed: %08lx\n", Status);
    return Escape.Last + 1;
}

CALLS GpuCalls(const GPU *Gpu, LONG64 First)
{
    ULONG Size = FIELD_OFFSET(TESTGPU_ESCAPE, Records) + CHUNK * sizeof(TESTGPU_TRACE_RECORD);
    TESTGPU_ESCAPE *Escape = malloc(Size);
    LONG64 End = GpuMark(Gpu);
    CALLS Calls = {0, NULL};
    NTSTATUS Status;

    Calls.Records = malloc((size_t)max(End - First, 1) * sizeof(*Calls.Records));
    if (Gpu->Trace)
    {
        ok(End - First <= TESTGPU_TRACE_SIZE, "The trace lost its first calls\n");
        for (First = max(First, End - TESTGPU_TRACE_SIZE); First < End; First++)
        {
            const TESTGPU_TRACE_RECORD *Record = &Gpu->Trace->Ring[(First - 1) & (TESTGPU_TRACE_SIZE - 1)];

            while (ReadAcquire64(&Record->Number) < First)
                YieldProcessor();
            Calls.Records[Calls.Count] = *Record;
            MemoryBarrier();
            if (ReadAcquire64(&Record->Number) == First)
                Calls.Count++;
        }
    }
    while (First < End)
    {
        ZeroMemory(Escape, FIELD_OFFSET(TESTGPU_ESCAPE, Records));
        Escape->Operation = TESTGPU_ESCAPE_TRACE;
        Escape->First = First;
        Status = GpuEscape(Gpu->Adapter, Escape, Size);
        ok(Status == STATUS_SUCCESS, "Reading the trace failed: %08lx\n", Status);
        if (Status != STATUS_SUCCESS)
            break;
        Escape->Count = (ULONG)min((LONG64)Escape->Count, End - Escape->First);
        memcpy(Calls.Records + Calls.Count, Escape->Records, Escape->Count * sizeof(*Calls.Records));
        Calls.Count += Escape->Count;
        First = Escape->First + Escape->Count;
    }
    free(Escape);
    return Calls;
}

void FreeCalls(CALLS *Calls)
{
    free(Calls->Records);
    Calls->Records = NULL;
    Calls->Count = 0;
}

ULONG CountCalls(const CALLS *Calls, TESTGPU_DDI Ddi)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < Calls->Count; Index++)
        Count += Calls->Records[Index].Ddi == (ULONG)Ddi;
    return Count;
}

const TESTGPU_TRACE_RECORD *FindCall(const CALLS *Calls, TESTGPU_DDI Ddi, ULONG Nth)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        if (Calls->Records[Index].Ddi == (ULONG)Ddi && Nth-- == 0)
            return &Calls->Records[Index];
    }
    return NULL;
}

/* Returns only once the call was made, so a missing call ends in the runner's time limit and not in a guess */
const TESTGPU_TRACE_RECORD *WaitForCall(const GPU *Gpu, CALLS *Calls, LONG64 First, TESTGPU_DDI Ddi, ULONG Nth)
{
    const TESTGPU_TRACE_RECORD *Record;

    for (;;)
    {
        *Calls = GpuCalls(Gpu, First);
        Record = FindCall(Calls, Ddi, Nth);
        if (Record && Record->Status != TESTGPU_TRACE_PENDING)
            return Record;
        FreeCalls(Calls);
        SwitchToThread();
    }
}

/* The IRQL from the WDK reference page of each call */
void CheckCalls(const CALLS *Calls)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];

        switch (Record->Ddi)
        {
            case TestGpuDpc:
            case TestGpuSubmitCommand:
            case TestGpuPreemptCommand:
                ok(Record->Irql == 2, "Call %I64d: %s at IRQL %lu\n", Record->Number, DdiName(Record->Ddi), Record->Irql);
                break;

            case TestGpuInterrupt:
                ok(Record->Irql > 2, "Call %I64d: %s at IRQL %lu\n", Record->Number, DdiName(Record->Ddi), Record->Irql);
                break;

            case TestGpuResetDevice:
            case TestGpuCollectDbgInfo:
            case TestGpuSetVidPnSourceAddress:
            case TestGpuSetVidPnSourceAddressMpo:
                break;

            case TestGpuRecommendMonitorModes:
                ok(Record->Irql < 2, "Call %I64d: %s at IRQL %lu\n", Record->Number, DdiName(Record->Ddi), Record->Irql);
                break;

            default:
                if (Record->Ddi < TestGpuNotifyVSync)
                    ok(Record->Irql == 0, "Call %I64d: %s at IRQL %lu\n", Record->Number, DdiName(Record->Ddi), Record->Irql);
                break;
        }
    }
}

void PrintCalls(const CALLS *Calls)
{
    ULONG Index, Argument, Last;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];
        char Line[256];
        int Length = 0;

        for (Last = TESTGPU_TRACE_ARGUMENTS; Last > 0 && Record->Arguments[Last - 1] == 0; Last--)
            ;
        Line[0] = 0;
        for (Argument = 0; Argument < Last; Argument++)
            Length += snprintf(Line + Length, sizeof(Line) - Length, " %I64x", Record->Arguments[Argument]);
        printf("#%-5I64d t%-5I64x i%-2lu s%-6lu %08lx %s%s\n", Record->Number, Record->Thread, Record->Irql, Record->DeviceSequence,
               Record->Status, DdiName(Record->Ddi), Line);
    }
}
