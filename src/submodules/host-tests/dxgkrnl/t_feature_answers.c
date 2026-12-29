/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The answers of feature queries are those Windows 11 gives a WDDM 3.2 driver
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/feature_query_core.c"
#include <hostrt.h>

static void Check(const char *Name, BOOLEAN NeedsDriver, BOOLEAN Offered, BOOLEAN Driver, USHORT Version, USHORT Value)
{
    DXGK_FEATURE_QUERY_CORE_INPUT Input = {0};
    DXGK_FEATURE_QUERY_CORE_RESULT Result;

    Input.KnownFeature = TRUE;
    Input.RequiresDriverSupport = NeedsDriver;
    Input.OsSupported = Input.OsSupportedOnCurrentConfig = Offered;
    Input.OsMinVersion = Input.OsMaxVersion = Offered;
    Input.DriverResponseValid = Input.SupportedByDriver = Input.SupportedOnCurrentConfig = Driver;
    Input.DriverMinVersion = Input.DriverMaxVersion = Driver;
    HOST_CHECK(DxgkFeatureQueryCoreEvaluate(&Input, &Result));
    if (Result.Version != Version || Result.Value != Value)
        printf("%s: version %u, value %x\n", Name, Result.Version, Result.Value);
    HOST_CHECK(Result.Version == Version);
    HOST_CHECK(Result.Value == Value);
}

int main(void)
{
    Check("hardware scheduling", TRUE, TRUE, TRUE, 1, 0x1f);
    Check("native fences, which the system keeps off", TRUE, FALSE, TRUE, 0, 0xe);
    Check("a feature neither side supports", TRUE, FALSE, FALSE, 0, 0x2);
    Check("a feature the driver lacks", TRUE, TRUE, FALSE, 0, 0x12);
    Check("a feature of the system alone", FALSE, TRUE, FALSE, 1, 0x13);
    Check("a feature of the system that is off", FALSE, FALSE, FALSE, 0, 0x2);
    return HOST_CHECK_DONE();
}
