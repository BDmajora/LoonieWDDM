/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that DirectDraw writes down how fast a full screen program shows its pictures
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <wine/test.h>
#include <stdio.h>
#include <ddraw.h>

/* As many pictures as one line of the log covers */
#define PICTURES 64

static UINT count_lines(const char *program)
{
    char path[MAX_PATH], line[512];
    UINT count = 0;
    FILE *file;

    if (!GetEnvironmentVariableA("SystemDrive", path, MAX_PATH - 20))
        return 0;
    strcat(path, "\\ddraw.log");
    file = fopen(path, "r");
    if (!file)
        return 0;
    while (fgets(line, sizeof(line), file))
    {
        if (strstr(line, program) && strstr(line, "64 pictures") && strstr(line, "640x480x32"))
            count++;
    }
    fclose(file);
    return count;
}

/* Setup creates the file, and a user without administrator rights can add to it */
static void check_plain_user(void)
{
    SID_IDENTIFIER_AUTHORITY authority = {SECURITY_NT_AUTHORITY};
    HANDLE token = NULL, plain = NULL, user = NULL, file;
    SID_AND_ATTRIBUTES admins = { NULL, 0 };
    char path[MAX_PATH];
    BOOL ret, member = TRUE;

    ok(GetEnvironmentVariableA("SystemDrive", path, MAX_PATH - 20) != 0, "no system drive\n");
    strcat(path, "\\ddraw.log");
    ok(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES, "setup did not create %s\n", path);
    ret = AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins.Sid);
    ok(ret, "no SID: %lu\n", GetLastError());
    ret = OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &token);
    ok(ret, "no token: %lu\n", GetLastError());
    ret = CreateRestrictedToken(token, DISABLE_MAX_PRIVILEGE, 1, &admins, 0, NULL, 0, NULL, &plain);
    ok(ret, "CreateRestrictedToken: %lu\n", GetLastError());
    ret = DuplicateToken(plain, SecurityImpersonation, &user);
    ok(ret, "DuplicateToken: %lu\n", GetLastError());
    ret = CheckTokenMembership(user, admins.Sid, &member);
    ok(ret && !member, "still an administrator\n");
    ret = SetThreadToken(NULL, user);
    ok(ret, "SetThreadToken: %lu\n", GetLastError());
    file = CreateFileA(path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    ret = file != INVALID_HANDLE_VALUE;
    SetThreadToken(NULL, NULL);
    ok(ret, "a plain user cannot open the log\n");
    if (ret)
        CloseHandle(file);
    CloseHandle(user);
    CloseHandle(plain);
    CloseHandle(token);
    FreeSid(admins.Sid);
}

START_TEST(PresentLog)
{
    DDSURFACEDESC2 desc = { sizeof(desc) };
    IDirectDrawSurface7 *front = NULL;
    IDirectDraw7 *ddraw = NULL;
    char program[MAX_PATH];
    UINT before, after, i;
    HWND window;
    HRESULT hr;

    if (!is_reactos())
    {
        skip("Only LiberNT keeps this log\n");
        return;
    }
    check_plain_user();
    GetModuleFileNameA(NULL, program, MAX_PATH);
    memmove(program, strrchr(program, '\\') + 1, strlen(strrchr(program, '\\')));
    before = count_lines(program);
    window = CreateWindowExA(WS_EX_TOPMOST, "static", "", WS_POPUP | WS_VISIBLE, 0, 0, 640, 480, NULL, NULL, NULL, NULL);
    ok(window != NULL, "no window\n");
    hr = DirectDrawCreateEx(NULL, (void **)&ddraw, &IID_IDirectDraw7, NULL);
    ok(hr == DD_OK, "DirectDrawCreateEx: %#lx\n", hr);
    if (FAILED(hr))
        return;
    hr = IDirectDraw7_SetCooperativeLevel(ddraw, window, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN);
    ok(hr == DD_OK, "SetCooperativeLevel: %#lx\n", hr);
    hr = IDirectDraw7_SetDisplayMode(ddraw, 640, 480, 32, 0, 0);
    ok(hr == DD_OK, "SetDisplayMode: %#lx\n", hr);
    desc.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
    desc.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX | DDSCAPS_FLIP;
    desc.dwBackBufferCount = 1;
    hr = IDirectDraw7_CreateSurface(ddraw, &desc, &front, NULL);
    ok(hr == DD_OK, "CreateSurface: %#lx\n", hr);
    for (i = 0; front && i < PICTURES; i++)
    {
        hr = IDirectDrawSurface7_Flip(front, NULL, DDFLIP_WAIT);
        ok(hr == DD_OK, "Flip %u: %#lx\n", i, hr);
    }
    after = count_lines(program);
    ok(after == before + 1, "%u new lines about this program\n", after - before);
    if (front)
        IDirectDrawSurface7_Release(front);
    IDirectDraw7_RestoreDisplayMode(ddraw);
    IDirectDraw7_SetCooperativeLevel(ddraw, window, DDSCL_NORMAL);
    IDirectDraw7_Release(ddraw);
    DestroyWindow(window);
}
