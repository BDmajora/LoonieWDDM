/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that the kernel starts the test GPU's miniport in the documented order and at the documented IRQL
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

/* DXGKDDI_WDDMv2_2, DXGK_DDCT_POLLALL and DXGK_DDCT_ENABLEHPD, which only kernel headers have */
#define DRIVER_WDDM_2_2 0x2200
#define DETECT_POLL_ALL 2
#define DETECT_ENABLE 3

static const TESTGPU_TRACE_RECORD *FindCallWith(const CALLS *Calls, TESTGPU_DDI Ddi, ULONG64 Argument)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        if (Calls->Records[Index].Ddi == Ddi && Calls->Records[Index].Arguments[0] == Argument)
            return &Calls->Records[Index];
    }
    return NULL;
}

static BOOL Before(const TESTGPU_TRACE_RECORD *First, const TESTGPU_TRACE_RECORD *Second)
{
    return First != NULL && Second != NULL && First->Number < Second->Number;
}

static void test_driver_version(const GPU *Gpu, ULONG Declared)
{
    ULONG Expected = (Declared >> 12) * 1000 + ((Declared >> 8) & 0xF) * 100;

    ok(Gpu->DriverVersion == Expected, "The driver's version is %d, expected %lu\n", Gpu->DriverVersion, Expected);
}

/* Drivers since WDDM 2.2 answer a detection request with connection changes, older ones are asked for each output */
static void test_outputs(const GPU *Gpu, ULONG Declared)
{
    const TESTGPU_TRACE_RECORD *Relations, *Behavior, *Enable, *Poll, *Change, *Context, *Record;
    BOOL Changes = Declared >= DRIVER_WDDM_2_2;
    ULONG Count;
    CALLS Calls;

    for (;;)
    {
        Calls = GpuCalls(Gpu, 1);
        Count = CountCalls(&Calls, TestGpuQueryConnectionChange);
        Record = Count ? FindCall(&Calls, TestGpuQueryConnectionChange, Count - 1) : NULL;
        if (!Changes || (Record && Record->Status == STATUS_ALREADY_COMPLETE))
            break;
        FreeCalls(&Calls);
        SwitchToThread();
    }
    Relations = FindCall(&Calls, TestGpuQueryChildRelations, 0);
    Behavior = FindCall(&Calls, TestGpuControlModeBehavior, 0);
    ok(CountCalls(&Calls, TestGpuControlModeBehavior) == 1, "The mode behavior was set %lu times\n",
       CountCalls(&Calls, TestGpuControlModeBehavior));
    if (Behavior)
    {
        ok(Behavior->Arguments[0] == 1, "The mode behavior is %#I64x\n", Behavior->Arguments[0]);
        ok(Behavior->Irql == 0, "The mode behavior was set at IRQL %lu\n", Behavior->Irql);
    }
    ok(Before(Relations, Behavior), "The mode behavior was set before the outputs were listed\n");
    ok(Before(Behavior, FindCallWith(&Calls, TestGpuQueryAdapterInfo, 1)), "The mode behavior was set after the driver told its capabilities\n");

    Enable = FindCallWith(&Calls, TestGpuDisplayDetectControl, DETECT_ENABLE);
    Poll = FindCallWith(&Calls, TestGpuDisplayDetectControl, DETECT_POLL_ALL);
    Change = FindCall(&Calls, TestGpuQueryConnectionChange, 0);
    Context = FindCall(&Calls, TestGpuCreateContext, 0);
    if (Changes)
    {
        ok(CountCalls(&Calls, TestGpuDisplayDetectControl) == 2, "The outputs were detected %lu times\n",
           CountCalls(&Calls, TestGpuDisplayDetectControl));
        ok(Before(Context, Enable), "Hot-plug detection was enabled before the first context\n");
        ok(Before(Enable, Poll), "The outputs were polled before hot-plug detection was enabled\n");
        ok(Before(Poll, Change), "The connection changes were read before the poll\n");
        ok(CountCalls(&Calls, TestGpuQueryChildStatus) == 0, "The outputs were asked for their status %lu times\n",
           CountCalls(&Calls, TestGpuQueryChildStatus));
    }
    else
    {
        ok(CountCalls(&Calls, TestGpuDisplayDetectControl) == 0, "The outputs were detected %lu times\n",
           CountCalls(&Calls, TestGpuDisplayDetectControl));
        ok(CountCalls(&Calls, TestGpuQueryChildStatus) == TESTGPU_HEADS, "The outputs were asked for their status %lu times\n",
           CountCalls(&Calls, TestGpuQueryChildStatus));
    }
    FreeCalls(&Calls);
}

/* The driver of the test GPU has no clocks, temperatures or versions to report */
static void test_perf_data(const GPU *Gpu)
{
    static const struct {const char *Name; KMTQUERYADAPTERINFOTYPE Type; UINT Size;} Queries[] =
    {
        {"node data", KMTQAITYPE_NODEPERFDATA, sizeof(D3DKMT_NODE_PERFDATA)},
        {"adapter data", KMTQAITYPE_ADAPTERPERFDATA, sizeof(D3DKMT_ADAPTER_PERFDATA)},
        {"adapter limits", KMTQAITYPE_ADAPTERPERFDATA_CAPS, sizeof(D3DKMT_ADAPTER_PERFDATACAPS)},
        {"the version of the GPU", KMTQUITYPE_GPUVERSION, sizeof(D3DKMT_GPUVERSION)},
    };
    D3DKMT_QUERYADAPTERINFO Query = {Gpu->Adapter};
    D3DKMT_QUERYSTATISTICS Statistics;
    ULONG Index, Word;
    ULONG64 Buffer[64];
    NTSTATUS Status, Expected;
    BOOL Constant;
    LONG64 First;
    CALLS Calls;

    for (Index = 0; Index < ARRAYSIZE(Queries); Index++)
    {
        ZeroMemory(Buffer, sizeof(Buffer));
        Query.Type = Queries[Index].Type;
        Query.pPrivateDriverData = Buffer;
        Query.PrivateDriverDataSize = Queries[Index].Size;
        First = GpuMark(Gpu);
        Status = D3DKMTQueryAdapterInfo(&Query);
        Calls = GpuCalls(Gpu, First);
        /* The driver told its limits and versions when it started, or refused to */
        Constant = Queries[Index].Type == KMTQAITYPE_ADAPTERPERFDATA_CAPS || Queries[Index].Type == KMTQUITYPE_GPUVERSION;
        ok(Status == (Constant ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED), "Asking for %s: %08lx\n", Queries[Index].Name, Status);
        ok(CountCalls(&Calls, TestGpuQueryAdapterInfo) == !Constant, "Asking for %s: %lu driver calls\n", Queries[Index].Name,
           CountCalls(&Calls, TestGpuQueryAdapterInfo));
        for (Word = 0; Word < ARRAYSIZE(Buffer) && Buffer[Word] == 0; Word++)
            ;
        ok(Word == ARRAYSIZE(Buffer), "Asking for %s: word %lu is %I64x\n", Queries[Index].Name, Word, Buffer[Word % ARRAYSIZE(Buffer)]);
        FreeCalls(&Calls);
    }
    for (Index = 0; Index < 2; Index++)
    {
        ZeroMemory(&Statistics, sizeof(Statistics));
        Statistics.Type = Index ? D3DKMT_QUERYSTATISTICS_PHYSICAL_ADAPTER : D3DKMT_QUERYSTATISTICS_NODE;
        Statistics.AdapterLuid = Gpu->Luid;
        First = GpuMark(Gpu);
        Status = D3DKMTQueryStatistics(&Statistics);
        Calls = GpuCalls(Gpu, First);
        Expected = Gpu->DriverVersion >= KMT_DRIVERVERSION_WDDM_2_4 ? STATUS_NOT_SUPPORTED : Index ? STATUS_NOT_IMPLEMENTED : STATUS_SUCCESS;
        ok(Status == Expected, "Statistics of type %u: %08lx, not %08lx\n", Statistics.Type, Status, Expected);
        ok(CountCalls(&Calls, TestGpuQueryAdapterInfo) == (Expected == STATUS_NOT_SUPPORTED), "Statistics of type %u: %lu driver calls\n",
           Statistics.Type, CountCalls(&Calls, TestGpuQueryAdapterInfo));
        FreeCalls(&Calls);
    }
}

static BOOL HwScheduling(const CALLS *Calls)
{
    const TESTGPU_TRACE_RECORD *Offer = FindCall(Calls, TestGpuOfferFeature, 0);

    return Offer != NULL && Offer->Arguments[0] == DXGK_FEATURE_HWSCH;
}

static ULONG64 HwSchedulingCaps(const GPU *Gpu, KMTQUERYADAPTERINFOTYPE Type)
{
    UINT Value = 0;
    D3DKMT_QUERYADAPTERINFO Query = {Gpu->Adapter, Type, &Value, sizeof(Value)};
    NTSTATUS Status = D3DKMTQueryAdapterInfo(&Query);

    ok(Status == STATUS_SUCCESS, "Type %d failed: %08lx\n", Type, Status);
    return Value;
}

/* The bands, the paging queue and the logs of a driver that offers hardware scheduling, once HwSchMode is 2 */
static void test_hw_scheduling(const GPU *Gpu, const CALLS *Calls)
{
    static const ULONG64 Bands[4][3] = {{0, 50000, 20000}, {0, 50000, 20000}, {10000, 10000, 30000}, {0, 20000, 50000}};
    const TESTGPU_TRACE_RECORD *Band, *Properties, *Queue, *Log;
    ULONG Index;

    ok(HwSchedulingCaps(Gpu, KMTQAITYPE_WDDM_2_7_CAPS) == 3, "The WDDM 2.7 limits are %I64x\n",
       HwSchedulingCaps(Gpu, KMTQAITYPE_WDDM_2_7_CAPS));
    if (Gpu->DriverVersion >= KMT_DRIVERVERSION_WDDM_2_9)
    {
        ok(HwSchedulingCaps(Gpu, KMTQAITYPE_WDDM_2_9_CAPS) == 6, "The WDDM 2.9 limits are %I64x\n",
           HwSchedulingCaps(Gpu, KMTQAITYPE_WDDM_2_9_CAPS));
    }
    for (Index = 0; Index < ARRAYSIZE(Bands); Index++)
    {
        Band = FindCall(Calls, TestGpuSetupPriorityBands, Index);
        ok(Band && Band->Arguments[0] == Index && Band->Arguments[1] == Bands[Index][0] && Band->Arguments[2] == Bands[Index][1] &&
           Band->Arguments[3] == Bands[Index][2] && Band->Arguments[4] == 10, "Band %lu has other times\n", Index);
    }
    Properties = FindCall(Calls, TestGpuSetContextSchedulingProperties, 0);
    Queue = FindCall(Calls, TestGpuCreateHwQueue, 0);
    ok(Band && Properties && Queue && Band->Number < Properties->Number && Properties->Number < Queue->Number,
       "The paging queue does not follow the bands and its own band\n");
    ok(Properties && Properties->Arguments[1] == 3 && Properties->Arguments[2] == 7 && Properties->Arguments[3] == 0 &&
       Properties->Arguments[4] == 20000 && Properties->Arguments[5] == 10000 && Properties->Arguments[6] == 0,
       "The paging context has other scheduling properties\n");
    ok(Queue && Properties && Queue->Arguments[0] == Properties->Arguments[0] && Queue->Arguments[1] == 1 &&
       Queue->Arguments[2] == 0 && Queue->Arguments[3] == 0, "The paging queue has other arguments\n");
    for (Index = 0; Index < TESTGPU_ENGINES; Index++)
    {
        Log = FindCall(Calls, TestGpuSetSchedulingLogBuffer, Index);
        ok(Log && Log->Arguments[0] == Index && Log->Arguments[1] == 0 && Log->Arguments[2] == 0x800 && Log->Arguments[3] != 0 &&
           Log->Arguments[4] != 0 && Log->Arguments[5] == 0x600, "Engine %lu has another log\n", Index);
        ok(Log && Queue && Queue->Number < Log->Number, "Engine %lu got its log before the paging queue\n", Index);
    }
    ok(CountCalls(Calls, TestGpuSubmitCommand) + CountCalls(Calls, TestGpuSubmitCommandVirtual) == 0,
       "The driver got a submission without a queue\n");
}

/* Windows knows features the headers don't name, and enables some LiberNT lacks */
static void CheckFeature(const GPU *Gpu, ULONG Category, ULONG Id, BOOL WithAdapter)
{
    static const ULONG Counts[] = {50, 10, 3, 19, 0}, Global[] = {50, 0, 2, 18, 0};
    const BOOL Known = Id < Counts[Category], Scheduling = Category == 0 && Id <= DXGK_FEATURE_HWFLIPQUEUE;
    const BOOL NoAdapter = Id >= Global[Category] || (Category == 0 && Id == DXGK_FEATURE_GPUVAIOMMU);
    const BOOL Asked = Category == 0 && (Id == DXGK_FEATURE_LDA_GPUPV || Id == DXGK_FEATURE_KMD_SIGNAL_CPU_EVENT ||
                       Id == DXGK_FEATURE_SHARE_BACKING_STORE_WITH_KMD || Id == DXGK_FEATURE_SAMPLE);
    const NTSTATUS Expected = Known && !NoAdapter && !WithAdapter ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    D3DKMT_ISFEATUREENABLED Enabled = {0};
    NTSTATUS Status;
    ULONG Asks;
    LONG64 First;
    CALLS Calls;

    Enabled.hAdapter = WithAdapter ? Gpu->Adapter : 0;
    Enabled.FeatureId = (DXGK_FEATURE_ID)(Category << 28 | Id);
    First = GpuMark(Gpu);
    Status = D3DKMTIsFeatureEnabled(&Enabled);
    Calls = GpuCalls(Gpu, First);
    Asks = CountCalls(&Calls, TestGpuQueryFeatureSupport);
    FreeCalls(&Calls);
    ok(Status == Expected, "Feature %lu.%lu, adapter %d: %08lx\n", Category, Id, WithAdapter, Status);
    ok(Enabled.Result.KnownFeature == (Known && Expected == STATUS_SUCCESS), "Feature %lu.%lu, adapter %d: value %x\n", Category, Id,
       WithAdapter, Enabled.Result.Value);
    if (Category == 0 && Id == 49)
    {
        if (!Asks)
            trace("The driver is not asked for feature 49\n");
        return;
    }
    ok(Asks <= (Asked && WithAdapter), "Feature %lu.%lu, adapter %d: the driver was asked %lu times\n", Category, Id, WithAdapter, Asks);
    if (!WithAdapter || Category != 0)
        return;
    if (Scheduling)
        ok(Enabled.Result.Version == 1 && Enabled.Result.Value == 0x1f, "Feature %lu: version %u, value %x\n", Id, Enabled.Result.Version,
           Enabled.Result.Value);
    else if (Id == DXGK_FEATURE_NATIVE_FENCE)
        ok(Enabled.Result.Version == 0 && Enabled.Result.Value == 0xe, "Native fences: version %u, value %x\n", Enabled.Result.Version,
           Enabled.Result.Value);
    else if (Known && (Id < DXGK_FEATURE_64K_PT_DEMOTION_FIX || Id > DXGK_FEATURE_GPUVAIOMMU) && (is_reactos() ? Id != DXGK_FEATURE_KMD_SIGNAL_CPU_EVENT : TRUE))
        ok(Enabled.Result.Version == 0 && Enabled.Result.Value == 2, "Feature %lu: version %u, value %x\n", Id, Enabled.Result.Version,
           Enabled.Result.Value);
}

START_TEST(features)
{
    ULONG Category, Id;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
        return;
    if (Gpu.DriverVersion < KMT_DRIVERVERSION_WDDM_3_2 || HwSchedulingCaps(&Gpu, KMTQAITYPE_WDDM_2_7_CAPS) != 3)
    {
        skip("Only a WDDM 3.2 driver with hardware scheduling tells its features\n");
        GpuClose(&Gpu);
        return;
    }
    for (Category = 0; Category < 5; Category++)
    {
        for (Id = 0; Id < 0x60; Id++)
        {
            CheckFeature(&Gpu, Category, Id, FALSE);
            CheckFeature(&Gpu, Category, Id, TRUE);
        }
    }
    GpuClose(&Gpu);
}

START_TEST(start)
{
    const TESTGPU_TRACE_RECORD *Start;
    CALLS Calls;
    GPU Gpu;

    ok(GpuInstall(), "The test GPU's driver was not installed\n");
    if (!GpuOpen(&Gpu))
    {
        skip("The test GPU has no adapter\n");
        return;
    }
    Calls = GpuCalls(&Gpu, 1);
    PrintCalls(&Calls);
    ok(CountCalls(&Calls, TestGpuAddDevice) == 1, "The device was added %lu times\n", CountCalls(&Calls, TestGpuAddDevice));
    ok(CountCalls(&Calls, TestGpuStartDevice) == 1, "The device was started %lu times\n", CountCalls(&Calls, TestGpuStartDevice));
    ok(GpuRead(&Gpu, TESTGPU_REG_ID) == TESTGPU_ID, "The registers are not the test GPU's\n");
    ok(Gpu.Sources == TESTGPU_HEADS, "The adapter has %lu sources\n", Gpu.Sources);
    Start = FindCall(&Calls, TestGpuStartDevice, 0);
    if (Start)
    {
        test_driver_version(&Gpu, (ULONG)Start->Arguments[4]);
        if (Start->Arguments[5] & TESTGPU_OPTION_TIMINGS)
            test_outputs(&Gpu, (ULONG)Start->Arguments[4]);
        if (HwScheduling(&Calls))
            test_hw_scheduling(&Gpu, &Calls);
        else if (Gpu.DriverVersion >= KMT_DRIVERVERSION_WDDM_2_9)
        {
            ok(HwSchedulingCaps(&Gpu, KMTQAITYPE_WDDM_2_9_CAPS) == 0, "The WDDM 2.9 limits without hardware scheduling are %I64x\n",
               HwSchedulingCaps(&Gpu, KMTQAITYPE_WDDM_2_9_CAPS));
        }
    }
    FreeCalls(&Calls);
    test_perf_data(&Gpu);
    GpuClose(&Gpu);
}
