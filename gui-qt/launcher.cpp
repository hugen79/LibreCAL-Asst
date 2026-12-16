// Self-extracting launcher for the LibreCAL-Asst GUI.
//
// Qt 5.5.1 here is a shared build, so a plain executable cannot run without its DLLs next to it.
// To hand the user a single file, the launcher carries the whole deployment in its own tail:
//
//   [ launcher PE ][ payload ][ u64 offset ][ u64 size ][ "LRCLPK1" ]
//
// On start it extracts the payload into %TEMP%\LibreCALAsst\<build-id> (once per build), then runs
// the real executable from there with the same command line. Being a GUI-subsystem program, no
// console window appears.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

const char kMagic[8] = { 'L', 'R', 'C', 'L', 'P', 'K', '1', '\0' };
const char *kInnerExe = "librecal-asst.exe";

std::string narrow(const std::wstring &w)
{
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), 0, 0, 0, 0);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, 0, 0);
    return s;
}

std::wstring widen(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), 0, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

bool readAt(HANDLE f, unsigned long long off, void *buf, DWORD len)
{
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(f, li, 0, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(f, buf, len, &got, 0) && got == len;
}

// Create every directory along the path (the final component is the file itself).
void makeDirs(const std::wstring &filePath)
{
    std::wstring dir = filePath;
    size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dir = dir.substr(0, slash);
    for (size_t i = 3; i <= dir.size(); i++) {           // skip "C:\"
        if (i == dir.size() || dir[i] == L'\\' || dir[i] == L'/') {
            std::wstring part = dir.substr(0, i);
            if (!part.empty()) CreateDirectoryW(part.c_str(), 0);
        }
    }
}

DWORD extract(const unsigned char *payload, size_t size, const std::wstring &root, std::string &err)
{
    if (size < 4) { err = "payload too small"; return 1; }
    size_t pos = 0;
    unsigned int count = 0;
    memcpy(&count, payload + pos, 4); pos += 4;

    for (unsigned int i = 0; i < count; i++) {
        if (pos + 2 > size) { err = "truncated entry"; return 1; }
        unsigned short nameLen = 0;
        memcpy(&nameLen, payload + pos, 2); pos += 2;
        if (pos + nameLen + 8 > size) { err = "truncated name"; return 1; }
        std::string name((const char *)payload + pos, nameLen); pos += nameLen;
        unsigned long long len = 0;
        memcpy(&len, payload + pos, 8); pos += 8;
        if (pos + len > size) { err = "truncated data"; return 1; }

        std::wstring rel = widen(name);
        for (size_t k = 0; k < rel.size(); k++) if (rel[k] == L'/') rel[k] = L'\\';
        std::wstring full = root + L"\\" + rel;
        makeDirs(full);

        HANDLE out = CreateFileW(full.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, 0);
        if (out == INVALID_HANDLE_VALUE) { err = "cannot create " + narrow(rel); return 1; }
        DWORD written = 0;
        BOOL ok = WriteFile(out, payload + pos, (DWORD)len, &written, 0);
        CloseHandle(out);
        pos += (size_t)len;
        if (!ok || written != len) { err = "cannot write " + narrow(rel); return 1; }
    }
    return 0;
}

int fail(const std::string &msg)
{
    MessageBoxA(0, msg.c_str(), "LibreCAL-Asst", MB_ICONERROR | MB_OK);
    return 1;
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    wchar_t self[MAX_PATH * 4];
    if (!GetModuleFileNameW(0, self, (DWORD)(sizeof(self) / sizeof(self[0]))))
        return fail("cannot locate the executable");

    HANDLE f = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE) return fail("cannot open the executable");

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(f, &fileSize) || fileSize.QuadPart < 24) {
        CloseHandle(f);
        return fail("executable is too small to contain a payload");
    }

    unsigned char trailer[24];
    if (!readAt(f, (unsigned long long)fileSize.QuadPart - 24, trailer, 24)) {
        CloseHandle(f);
        return fail("cannot read the payload trailer");
    }
    if (memcmp(trailer + 16, kMagic, 8) != 0) {
        CloseHandle(f);
        return fail("no payload found: this build is incomplete");
    }

    unsigned long long off = 0, len = 0;
    memcpy(&off, trailer, 8);
    memcpy(&len, trailer + 8, 8);
    if (off + len > (unsigned long long)fileSize.QuadPart) {
        CloseHandle(f);
        return fail("payload is out of range");
    }

    std::string payload((size_t)len, '\0');
    if (!readAt(f, off, &payload[0], (DWORD)len)) {
        CloseHandle(f);
        return fail("cannot read the payload");
    }
    CloseHandle(f);

    // One directory per build, so an upgrade never mixes old and new DLLs.
    wchar_t temp[MAX_PATH * 2];
    DWORD tn = GetTempPathW((DWORD)(sizeof(temp) / sizeof(temp[0])), temp);
    if (tn == 0) return fail("no temporary directory");

    char id[32];
    sprintf(id, "%08x", (unsigned int)(len ^ (off << 7)));
    std::wstring root = std::wstring(temp) + L"LibreCALAsst-" + widen(id);

    std::wstring inner = root + L"\\" + widen(kInnerExe);
    std::wstring marker = root + L"\\.extracted";

    bool needExtract = GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (!needExtract) {
        HANDLE h = CreateFileW(inner.c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, 0);
        if (h == INVALID_HANDLE_VALUE) needExtract = true;
        else CloseHandle(h);
    }

    if (needExtract) {
        CreateDirectoryW(root.c_str(), 0);
        std::string err;
        if (extract((const unsigned char *)payload.data(), payload.size(), root, err) != 0)
            return fail("extraction failed: " + err);
        HANDLE h = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, 0);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }

    // Rebuild the command line for the inner executable, keeping every argument.
    std::wstring cmd = L"\"" + inner + L"\"";
    {
        std::wstring all = GetCommandLineW();
        bool inQ = false;
        size_t i = 0;
        if (!all.empty() && all[0] == L'"') {                 // argv[0] is quoted
            i = 1;
            while (i < all.size() && all[i] != L'"') i++;
            if (i < all.size()) i++;
        } else {
            while (i < all.size() && all[i] != L' ' && all[i] != L'\t') i++;
        }
        cmd += all.substr(i);
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    std::wstring workDir = root;
    if (!CreateProcessW(inner.c_str(), &cmd[0], 0, 0, FALSE, 0, 0, workDir.c_str(), &si, &pi))
        return fail("cannot start the application");

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
