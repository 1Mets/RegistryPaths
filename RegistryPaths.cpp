#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <cwctype>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

static FILE* g_out = nullptr;
static FILE* g_uni = nullptr;
static std::unordered_set<std::wstring> g_seen;
static unsigned long long g_keys = 0, g_values = 0, g_paths = 0, g_unicode = 0;

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}

static bool HasUnicode(const std::wstring& p) {
    for (wchar_t c : p)
        if (c > 0x7F) return true;
    return false;
}

static void WriteLine(FILE* f, const std::string& u) {
    fwrite(u.data(), 1, u.size(), f);
    fwrite("\r\n", 1, 2, f);
}

static void Emit(std::wstring p) {
    while (!p.empty() && (p.back() == L' ' || p.back() == L'.' || p.back() == L')' ||
                          p.back() == L'\'' || p.back() == L']'))
        p.pop_back();
    if (p.size() <= 3) return;

    std::wstring key = p;
    for (auto& c : key) c = (wchar_t)towlower(c);
    if (!g_seen.insert(std::move(key)).second) return;

    std::string u = ToUtf8(p);
    WriteLine(g_out, u);
    ++g_paths;

    if (HasUnicode(p)) {
        WriteLine(g_uni, u);
        ++g_unicode;
    }
}

static bool IsAsciiLetter(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }

static bool IsTerminator(wchar_t c) {
    return c < 0x20 || c == L'"' || c == L'<' || c == L'>' || c == L'|' ||
           c == L'*' || c == L'?' || c == L',' || c == L';';
}

static bool DriveAt(const wchar_t* s, size_t n, size_t k) {
    return k + 2 < n && IsAsciiLetter(s[k]) && s[k + 1] == L':' && s[k + 2] == L'\\';
}

static bool SpaceEndsPath(const wchar_t* s, size_t n, size_t segStart, size_t j) {
    size_t k = j;
    while (k < n && s[k] == L' ') ++k;
    if (k >= n) return true;
    if (s[k] == L'-' || s[k] == L'/' || s[k] == L'"' || DriveAt(s, n, k)) return true;

    size_t dot = std::wstring::npos;
    for (size_t m = segStart; m < j; ++m)
        if (s[m] == L'.') dot = m;
    if (dot == std::wstring::npos) return false;
    size_t extLen = j - dot - 1;
    if (extLen < 1 || extLen > 5) return false;
    for (size_t m = dot + 1; m < j; ++m)
        if (!iswalnum(s[m])) return false;
    return true;
}

static void ExtractPaths(const wchar_t* s, size_t n) {
    for (size_t i = 1; i + 1 < n; ++i) {
        if (s[i] != L':' || s[i + 1] != L'\\') continue;
        if (!IsAsciiLetter(s[i - 1])) continue;
        if (i >= 2 && iswalnum(s[i - 2])) continue;

        size_t start = i - 1;
        bool quoted = start > 0 && (s[start - 1] == L'"' || s[start - 1] == L'\'');
        wchar_t quoteChar = quoted ? s[start - 1] : 0;

        size_t j = i + 2, segStart = i + 2;
        while (j < n) {
            wchar_t c = s[j];
            if (quoted) {
                if (c == quoteChar || c < 0x20) break;
            } else {
                if (IsTerminator(c)) break;
                if (c == L' ' && SpaceEndsPath(s, n, segStart, j)) break;
                if (c == L':') break;
            }
            if (c == L'\\') segStart = j + 1;
            ++j;
        }
        Emit(std::wstring(s + start, j - start));
        i = j;
    }
}

static void ScanString(const wchar_t* s, size_t n) {
    if (n == 0) return;
    ExtractPaths(s, n);

    bool hasPct = false;
    for (size_t k = 0; k < n && !hasPct; ++k) hasPct = (s[k] == L'%');
    if (!hasPct) return;

    std::wstring src(s, n);
    static std::vector<wchar_t> buf(32768);
    DWORD r = ExpandEnvironmentStringsW(src.c_str(), buf.data(), (DWORD)buf.size());
    if (r > 0 && r <= buf.size()) ExtractPaths(buf.data(), r - 1);
}

static void ScanBlob(const BYTE* d, DWORD cb) {
    if (cb < 8) return;
    std::wstring w;
    for (int off = 0; off < 2; ++off) {
        w.clear();
        for (DWORD k = off; k + 1 < cb; k += 2) w.push_back((wchar_t)(d[k] | (d[k + 1] << 8)));
        ExtractPaths(w.data(), w.size());
    }
    w.clear();
    for (DWORD k = 0; k < cb; ++k) w.push_back((wchar_t)d[k]);
    ExtractPaths(w.data(), w.size());
}

static void ProcessValueData(DWORD type, const BYTE* d, DWORD cb) {
    switch (type) {
    case REG_SZ:
    case REG_EXPAND_SZ:
    case REG_MULTI_SZ: {
        std::wstring w((const wchar_t*)d, cb / sizeof(wchar_t));
        size_t s = 0;
        for (size_t k = 0; k <= w.size(); ++k) {
            if (k == w.size() || w[k] == L'\0') {
                if (k > s) ScanString(w.data() + s, k - s);
                s = k + 1;
            }
        }
        break;
    }
    case REG_DWORD:
    case REG_QWORD:
    case REG_DWORD_BIG_ENDIAN:
    case REG_LINK:
        break;
    default:
        ScanBlob(d, cb);
        break;
    }
}

static void ScanHive(HKEY root, const wchar_t* rootName) {
    fwprintf(stderr, L"Scanning %ls ...\n", rootName);

    std::vector<std::wstring> stack;
    stack.emplace_back(L"");

    std::vector<wchar_t> valName(16384 + 1);
    std::vector<BYTE> data(64 * 1024);
    std::vector<wchar_t> keyName(256 + 1);

    while (!stack.empty()) {
        std::wstring sub = std::move(stack.back());
        stack.pop_back();

        HKEY h = root;
        if (!sub.empty()) {
            if (RegOpenKeyExW(root, sub.c_str(), REG_OPTION_OPEN_LINK,
                              KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS)
                continue;
        }
        ++g_keys;

        for (DWORD i = 0;; ++i) {
            DWORD nameLen = (DWORD)valName.size();
            DWORD type = 0;
            DWORD cb = (DWORD)data.size();
            LONG e = RegEnumValueW(h, i, valName.data(), &nameLen, nullptr, &type, data.data(), &cb);
            if (e == ERROR_NO_MORE_ITEMS) break;
            if (e == ERROR_MORE_DATA) {
                if (cb > data.size()) { data.resize(cb + 16); --i; continue; }
                continue;
            }
            if (e != ERROR_SUCCESS) continue;
            ++g_values;
            ExtractPaths(valName.data(), nameLen);
            ProcessValueData(type, data.data(), cb);
        }

        for (DWORD i = 0;; ++i) {
            DWORD len = (DWORD)keyName.size();
            LONG e = RegEnumKeyExW(h, i, keyName.data(), &len, nullptr, nullptr, nullptr, nullptr);
            if (e == ERROR_NO_MORE_ITEMS) break;
            if (e == ERROR_MORE_DATA) {
                if (keyName.size() < 32768) { keyName.resize(keyName.size() * 2); --i; }
                continue;
            }
            if (e != ERROR_SUCCESS) continue;
            std::wstring child(keyName.data(), len);
            ExtractPaths(child.data(), child.size());
            stack.push_back(sub.empty() ? child : sub + L"\\" + child);
        }

        if (h != root) RegCloseKey(h);

        if ((g_keys & 0xFFFF) == 0)
            fwprintf(stderr, L"  %llu keys, %llu values, %llu paths\r", g_keys, g_values, g_paths);
    }
    fwprintf(stderr, L"  %llu keys, %llu values, %llu paths so far\n", g_keys, g_values, g_paths);
}

int main() {
    g_out = _wfopen(L"REGISTRY.txt", L"wb");
    g_uni = _wfopen(L"UNICODE.txt", L"wb");
    if (!g_out || !g_uni) {
        fwprintf(stderr, L"Could not create REGISTRY.txt / UNICODE.txt\n");
        return 1;
    }
    setvbuf(g_out, nullptr, _IOFBF, 1 << 20);
    setvbuf(g_uni, nullptr, _IOFBF, 1 << 16);
    fwrite("\xEF\xBB\xBF", 1, 3, g_uni);
    g_seen.reserve(1 << 20);

    DWORD t0 = GetTickCount();
    ScanHive(HKEY_LOCAL_MACHINE, L"HKEY_LOCAL_MACHINE");
    ScanHive(HKEY_USERS, L"HKEY_USERS");
    fclose(g_out);
    fclose(g_uni);

    fwprintf(stderr, L"\nDone in %.1fs: %llu keys, %llu values\n",
             (GetTickCount() - t0) / 1000.0, g_keys, g_values);
    fwprintf(stderr, L"  %llu unique paths -> REGISTRY.txt\n", g_paths);
    fwprintf(stderr, L"  %llu unicode paths -> UNICODE.txt\n", g_unicode);
    return 0;
}
