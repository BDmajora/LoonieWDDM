/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests when the engines of the GPU may save power, and that they are back before they get work
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

#define SIZE 0x10000
#define ROUNDS 3
#define PAGING_FILL 1 /* DXGK_OPERATION_FILL */

/* What the driver saw from its start on: no work for an engine and no contents for memory without power, and no engine without power that works */
static void CheckEngines(const CALLS *Calls)
{
    ULONG64 Submitted[TESTGPU_ENGINES] = {0}, Completed[TESTGPU_ENGINES] = {0};
    ULONG State[TESTGPU_ENGINES] = {0}, Memory = 0, Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];
        ULONG Engine = (ULONG)Record->Arguments[0];

        if (Record->Ddi == TestGpuStartDevice)
        {
            Memory = 0;
            ZeroMemory(State, sizeof(State));
            ZeroMemory(Submitted, sizeof(Submitted));
            ZeroMemory(Completed, sizeof(Completed));
        }
        if (Record->Ddi == TestGpuSetPowerComponentFState && Engine == TESTGPU_POWER_MEMORY)
            Memory = (ULONG)Record->Arguments[1];
        if (Record->Ddi == TestGpuBuildPagingBuffer && Record->Arguments[0] == PAGING_FILL)
            ok(Memory == 0, "Call %I64d: memory in F%lu is filled\n", Record->Number, Memory);
        if (Engine >= TESTGPU_ENGINES || Record->Ddi == TestGpuBuildPagingBuffer)
            continue;
        switch (Record->Ddi)
        {
            case TestGpuSetPowerComponentFState:
                State[Engine] = (ULONG)Record->Arguments[1];
                ok(State[Engine] == 0 || Submitted[Engine] == Completed[Engine], "Call %I64d: engine %lu lost its power with fence %I64u of %I64u\n",
                   Record->Number, Engine, Completed[Engine], Submitted[Engine]);
                break;

            case TestGpuSubmitCommand:
                ok(State[Engine] == 0, "Call %I64d: engine %lu got work in F%lu\n", Record->Number, Engine, State[Engine]);
                Submitted[Engine] = Record->Arguments[1];
                break;

            case TestGpuNotifyCompleted:
                Completed[Engine] = Record->Arguments[1];
                break;
        }
    }
}

static BOOL FindState(const CALLS *Calls, ULONG Component, ULONG State)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];

        if (Record->Ddi == TestGpuSetPowerComponentFState && Record->Status != TESTGPU_TRACE_PENDING && Record->Arguments[0] == Component &&
            Record->Arguments[1] == State)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static void WaitForState(const GPU *Gpu, LONG64 First, ULONG Component, ULONG State)
{
    CALLS Calls;
    BOOL Found;

    do
    {
        Calls = GpuCalls(Gpu, First);
        Found = FindState(&Calls, Component, State);
        FreeCalls(&Calls);
        SwitchToThread();
    } while (!Found);
}

START_TEST(components)
{
    const TESTGPU_TRACE_RECORD *Start;
    D3DKMT_HANDLE Memory;
    ULONG Engine, Round;
    BOOL Capable;
    NTSTATUS Status;
    CLIENT Client;
    LONG64 First;
    CALLS Calls;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
    {
        skip("The test GPU has no adapter\n");
        return;
    }
    Calls = GpuCalls(&Gpu, 1);
    Start = FindCall(&Calls, TestGpuStartDevice, 0);
    Capable = Start && (Start->Arguments[5] & TESTGPU_OPTION_POWER);
    FreeCalls(&Calls);
    if (!Capable)
    {
        skip("The driver has no power components\n");
        GpuClose(&Gpu);
        return;
    }
    for (Engine = 0; Engine < TESTGPU_ENGINES; Engine++)
    {
        if (!CreateClient(&Client, &Gpu, Engine))
            continue;
        Memory = CreateMemory(&Client, SIZE);
        Status = MakeResident(&Client, Memory);
        ok(Status == STATUS_SUCCESS, "Making memory resident failed: %08lx\n", Status);
        for (Round = 0; Round < ROUNDS; Round++)
        {
            First = GpuMark(&Gpu);
            QueueFill(&Client, Memory, 0, SIZE, Round);
            Status = Submit(&Client);
            ok(Status == STATUS_SUCCESS, "Engine %lu: rendering failed: %08lx\n", Engine, Status);
            Status = WaitForIdle(&Client);
            ok(Status == STATUS_SUCCESS, "Engine %lu: waiting for idle failed: %08lx\n", Engine, Status);
            WaitForState(&Gpu, First, Engine, 1);
            Calls = GpuCalls(&Gpu, First);
            ok(Round == 0 || FindState(&Calls, Engine, 0), "Engine %lu worked without a call that gave it power\n", Engine);
            ok(!FindState(&Calls, TESTGPU_POWER_MEMORY, 1), "Engine %lu: memory lost its power with an allocation in it\n", Engine);
            FreeCalls(&Calls);
        }
        First = GpuMark(&Gpu);
        DestroyMemory(&Client, Memory);
        WaitForState(&Gpu, First, TESTGPU_POWER_MEMORY, 1);
        DestroyClient(&Client);
    }
    Calls = GpuCalls(&Gpu, 1);
    CheckEngines(&Calls);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    GpuClose(&Gpu);
}
