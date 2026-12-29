// SPDX-FileCopyrightText: 2026 goverclock
// SPDX-License-Identifier: LicenseRef-MITNC-1.0
// Run the HubShare Python entry point in this windowless process.
#include <windows.h>
#include <shellapi.h>
#include <wchar.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev, PWSTR cmd, int show) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // Arguments: full path to pythonw.exe, hub_source.py, video_source.py, library, ...
    if (!argv || argc < 5) return ERROR_BAD_ARGUMENTS;
    wchar_t dll[MAX_PATH];
    if (wcslen(argv[1]) < 3 || wcslen(argv[1]) >= MAX_PATH || argv[1][1] != L':' || argv[1][2] != L'\\')
        return ERROR_BAD_PATHNAME;
    wcscpy(dll, argv[1]);
    wchar_t *file = wcsrchr(dll, L'\\');
    if (!file || _wcsicmp(file + 1, L"pythonw.exe")) return ERROR_BAD_PATHNAME;
    wcscpy(file + 1, L"python3.dll");
    HMODULE python = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!python) return GetLastError();
    typedef int (__cdecl *PythonMain)(int, wchar_t **);
    PythonMain run = (PythonMain)GetProcAddress(python, "Py_Main");
    if (!run) return ERROR_PROC_NOT_FOUND;
    int result = run(argc - 1, argv + 1);
    LocalFree(argv);
    return result;
}
