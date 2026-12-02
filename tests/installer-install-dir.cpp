// Test-only stand-in for a Pocket PC installer: writes a CAB and an .ini under the registered
// InstalledDir, then runs the registered CEAppMgr with the .ini. Built with MinGW, run under Wine.
#include <windows.h>

#include <string>

namespace {

std::wstring Value(HKEY root, const wchar_t* path, const wchar_t* name) {
    HKEY key{};
    if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS) return {};
    wchar_t buffer[MAX_PATH * 2]{};
    DWORD size = sizeof(buffer) - sizeof(wchar_t);
    const auto status = RegQueryValueExW(key, name, nullptr, nullptr, reinterpret_cast<BYTE*>(buffer), &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? buffer : std::wstring();
}

std::wstring Registered(const wchar_t* path, const wchar_t* name) {
    auto value = Value(HKEY_LOCAL_MACHINE, path, name);
    return value.empty() ? Value(HKEY_CURRENT_USER, path, name) : value;
}

bool Write(const std::wstring& path, const std::string& bytes) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size();
    return CloseHandle(file) && ok;
}

}  // namespace

int wmain() {
    const auto installed = Registered(L"Software\\Microsoft\\Windows CE Services", L"InstalledDir");
    const auto app = Registered(L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\CEAppMgr.exe", L"");
    if (installed.empty()) return 10;
    if (app.empty()) return 11;
    auto folder = installed;
    for (const auto* part : {L"\\Test Co", L"\\Test App"}) {
        folder += part;
        if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return 12;
    }
    std::string cab("MSCF\0\0\0\0", 8);
    cab += std::string("\x2c\0\0\0\0\0\0\0\x24\0\0\0\0\0\0\0\x03\x01", 18);
    cab.resize(44, '\0');
    if (!Write(folder + L"\\test.cab", cab)) return 13;
    if (!Write(folder + L"\\test.ini", "[CEAppManager]\r\nVersion=1.0\r\nComponent=Test\r\n[Test]\r\nCabFiles=test.cab\r\n")) return 14;

    std::wstring command = L"\"" + app + L"\" \"" + folder + L"\\test.ini\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(app.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return 15;
    WaitForSingleObject(process.hProcess, 20000);
    DWORD code = 16;
    GetExitCodeProcess(process.hProcess, &code);
    return int(code);
}
