/* What Notepad++ does to find a plugin DLL's architecture before loading it
 * (PluginsManager: getBinaryArchitectureType), step by step, with each result printed:
 *     mapimg.exe <dll path> [load]      or with MAPIMG_FILE=<dll path> [MAPIMG_LOAD=1] set
 * "load" also calls LoadLibraryW on it afterwards. */
#include <windows.h>
#include <stdio.h>

static void step(const char *what, int ok)
{
    printf("[mapimg] %-28s %s (error %lu)\n", what, ok ? "ok" : "FAILED", ok ? 0UL : GetLastError());
    fflush(stdout);
}

int wmain(int argc, wchar_t **argv)
{
    HANDLE file, mapping;
    void *view;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    MEMORY_BASIC_INFORMATION info;

    /* the test hook of the app passes no arguments: MAPIMG_FILE / MAPIMG_LOAD=1 instead */
    static wchar_t env_file[MAX_PATH], env_load[8];
    static wchar_t *env_argv[3];
    if (argc < 2 && GetEnvironmentVariableW(L"MAPIMG_FILE", env_file, MAX_PATH))
    {
        env_argv[0] = argv[0]; env_argv[1] = env_file; argv = env_argv; argc = 2;
        if (GetEnvironmentVariableW(L"MAPIMG_LOAD", env_load, 8)) argc = 3;
    }
    if (argc < 2) { printf("[mapimg] usage: mapimg <dll> [load]\n"); return 2; }
    printf("[mapimg] file %ls\n", argv[1]);

    file = CreateFileW(argv[1], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    step("CreateFile", file != INVALID_HANDLE_VALUE);
    if (file == INVALID_HANDLE_VALUE) return 1;

    mapping = CreateFileMappingW(file, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL);
    step("CreateFileMapping SEC_IMAGE", mapping != NULL);
    if (mapping)
    {
        view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        step("MapViewOfFile", view != NULL);
        if (view)
        {
            dos = view;
            nt = (IMAGE_NT_HEADERS *)((char *)view + dos->e_lfanew);
            printf("[mapimg] view %p, machine 0x%04x, section alignment 0x%lx, size 0x%lx\n", view,
                   nt->FileHeader.Machine, nt->OptionalHeader.SectionAlignment, nt->OptionalHeader.SizeOfImage);
            if (VirtualQuery(view, &info, sizeof(info)))
                printf("[mapimg] headers: type 0x%lx protect 0x%lx\n", info.Type, info.Protect);
            if (VirtualQuery((char *)view + nt->OptionalHeader.BaseOfCode, &info, sizeof(info)))
                printf("[mapimg] code:    type 0x%lx protect 0x%lx\n", info.Type, info.Protect);
            step("UnmapViewOfFile", UnmapViewOfFile(view));
        }
        CloseHandle(mapping);
    }

    mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    step("CreateFileMapping (data)", mapping != NULL);
    if (mapping)
    {
        view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        step("MapViewOfFile (data)", view != NULL);
        if (view)
        {
            dos = view;
            nt = (IMAGE_NT_HEADERS *)((char *)view + dos->e_lfanew);
            printf("[mapimg] data view: machine 0x%04x\n", nt->FileHeader.Machine);
            UnmapViewOfFile(view);
        }
        CloseHandle(mapping);
    }
    CloseHandle(file);

    if (argc > 2)
    {
        HMODULE mod = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        step("LoadLibraryEx AS_IMAGE_RESOURCE", mod != NULL);
        if (mod) FreeLibrary(mod);
        mod = LoadLibraryW(argv[1]);
        step("LoadLibrary", mod != NULL);
        if (mod) printf("[mapimg] loaded at %p\n", mod);
    }
    printf("[mapimg] done\n");
    return 0;
}
