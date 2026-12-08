// RE5 Access: a screen reader mod for Resident Evil 5 (Steam, re5dx9.exe 1.0.0.129).
// Loaded as a dinput8.dll proxy next to re5dx9.exe. Speaks through NVDA, or the Windows voice when NVDA
// is not running. The speech, logging and proxy code come from RE6 Access.
//
// re5dx9.exe is packed on disk (Steam DRM and compressed sections), so its code can only be read while the
// game runs: 0.1 saved an unpacked copy (DumpCode=1 does it again), and analysis\re5.asm is its listing.
//
// 0.2 speaks text the game draws. All of RE5's text goes through its message system (007D6800-007DC600).
// Text is a list of 4-byte pairs, (font code, advance width); a pair whose width is 400h or more is a tag
// (button icon, colour, line break), and (0, 401h) ends a message. 007DA250 draws one pair or tag and is
// called by every drawing loop with a pointer to it, so the hook there sees every piece of text.
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cstdlib>
#include <intrin.h>
#include <sapi.h>
#include <mmsystem.h>
#include <dsound.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <queue>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define VERSION "0.18"

static HMODULE self;
static std::wstring dllDir, dataDir, iniPath;
static std::mutex lock;
static HANDLE wake;

// ---------- logging ----------
static std::mutex logLock;
static void Log(const std::string& line) {
    std::lock_guard<std::mutex> guard(logLock);
    HANDLE f = CreateFileW((dataDir + L"re5access.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char stamp[32]; wsprintfA(stamp, "%010u ", (unsigned)GetTickCount());
    std::string s = stamp + line + "\r\n"; DWORD w; WriteFile(f, s.data(), (DWORD)s.size(), &w, nullptr); CloseHandle(f);
}
// Each game start begins a new log; the last two sessions are kept.
static void RotateLogs() {
    std::wstring cur = dataDir + L"re5access.log", p1 = dataDir + L"re5access-previous.log", p2 = dataDir + L"re5access-previous2.log";
    MoveFileExW(p1.c_str(), p2.c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExW(cur.c_str(), p1.c_str(), MOVEFILE_REPLACE_EXISTING);
}
static void CrashLog(const char* text) {
    HANDLE f = CreateFileW((dataDir + L"re5access.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char s[400]; wsprintfA(s, "%010u %s\r\n", (unsigned)GetTickCount(), text); DWORD w; WriteFile(f, s, lstrlenA(s), &w, nullptr); CloseHandle(f);
}
static LPTOP_LEVEL_EXCEPTION_FILTER previousFilter;
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* e) {
    static volatile LONG once; if (InterlockedExchange(&once, 1)) return previousFilter ? previousFilter(e) : EXCEPTION_CONTINUE_SEARCH;
    void* at = e->ExceptionRecord->ExceptionAddress; HMODULE m = nullptr; char mod[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m) && m) {
        GetModuleFileNameA(m, mod, MAX_PATH); char* slash = strrchr(mod, '\\'); if (slash) memmove(mod, slash + 1, strlen(slash));
    }
    char s[400]; wsprintfA(s, "CRASH code=%08X at %08X (%s+%X) thread=%u", e->ExceptionRecord->ExceptionCode, (DWORD)at, mod, (DWORD)at - (DWORD)m, GetCurrentThreadId());
    CrashLog(s);
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2) {
        wsprintfA(s, "CRASH %s address %08X", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading", (DWORD)e->ExceptionRecord->ExceptionInformation[1]); CrashLog(s);
    }
    CONTEXT* c = e->ContextRecord;
    wsprintfA(s, "CRASH eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X", c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp); CrashLog(s);
    return previousFilter ? previousFilter(e) : EXCEPTION_CONTINUE_SEARCH;
}
static void __cdecl InvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    static volatile LONG count; if (InterlockedIncrement(&count) <= 20) CrashLog("CRASH avoided: bad argument to a C library call in the mod");
}
static void InstallCrashLogging() {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(CrashFilter);
    if (prev != CrashFilter) previousFilter = prev;
    _set_invalid_parameter_handler(InvalidParameter);
}
static std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n); return w;
}
static std::string Hex(DWORD v) { char b[16]; wsprintfA(b, "%08X", v); return b; }

// ---------- speech ----------
static std::wstring pendingSpeech;
static bool pendingInterrupt;
static void Speak(const std::string& utf8, bool interrupt = true) {
    if (utf8.empty()) return;
    { std::lock_guard<std::mutex> guard(lock); if (interrupt || pendingSpeech.empty()) { pendingSpeech = Wide(utf8); pendingInterrupt = interrupt; } else { pendingSpeech += L", " + Wide(utf8); pendingInterrupt = pendingInterrupt || interrupt; } }
    SetEvent(wake);
}
static DWORD WINAPI SpeechWorker(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE nvda = LoadLibraryW((dllDir + L"nvdaControllerClient.dll").c_str());
    using SpeakFn = long(WINAPI*)(const wchar_t*); using VoidFn = long(WINAPI*)();
    auto speak = nvda ? (SpeakFn)GetProcAddress(nvda, "nvdaController_speakText") : nullptr;
    auto cancel = nvda ? (VoidFn)GetProcAddress(nvda, "nvdaController_cancelSpeech") : nullptr;
    auto running = nvda ? (VoidFn)GetProcAddress(nvda, "nvdaController_testIfRunning") : nullptr;
    ISpVoice* voice = nullptr;
    CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, (void**)&voice);
    Log(speak ? "NVDA client loaded" : "NVDA client missing, Windows voice only");
    for (;;) {
        WaitForSingleObject(wake, INFINITE);
        std::wstring text; bool interrupt;
        { std::lock_guard<std::mutex> guard(lock); text.swap(pendingSpeech); interrupt = pendingInterrupt; }
        if (text.empty()) continue;
        { int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr); std::string u(n, '\0');
          WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &u[0], n, nullptr, nullptr); Log(std::string("SPOKEN") + (interrupt ? "! " : " ") + u); }
        if (speak && (!running || running() == 0)) {
            if (interrupt && cancel) cancel();
            if (speak(text.c_str()) == 0) continue;
        }
        if (voice) voice->Speak(text.c_str(), SPF_ASYNC | SPF_IS_NOT_XML | (interrupt ? SPF_PURGEBEFORESPEAK : 0), nullptr);
    }
}

// ---------- code dump ----------
// Copies the game's image from memory to "re5dx9-unpacked.exe" in the data folder, with section headers
// rewritten so each section's file offset equals its memory address. dumpbin /disasm can then read it,
// and every address in the listing is the address in the running game.
static bool SafeCopy(void* dst, const void* src, size_t n) {
    __try { memcpy(dst, src, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static DWORD Checksum(const BYTE* p, DWORD n) { DWORD h = 2166136261u; for (DWORD i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
static DWORD CodeChecksum() {
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr);
    std::vector<BYTE> buf(0x10000);
    return SafeCopy(buf.data(), base + 0x1000, buf.size()) ? Checksum(buf.data(), (DWORD)buf.size()) : 0;
}
static void DumpImage(const char* when) {
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr);
    auto nt0 = (IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    DWORD size = nt0->OptionalHeader.SizeOfImage;
    std::vector<BYTE> img(size, 0);
    DWORD unreadable = 0;
    for (DWORD off = 0; off < size; ) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(base + off, &mi, sizeof mi)) break;
        DWORD end = (DWORD)((BYTE*)mi.BaseAddress + mi.RegionSize - base); if (end > size) end = size;
        DWORD len = end - off;
        bool ok = mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (!ok || !SafeCopy(&img[off], base + off, len)) unreadable += len;
        off = end;
    }
    auto nt = (IMAGE_NT_HEADERS32*)(img.data() + ((IMAGE_DOS_HEADER*)img.data())->e_lfanew);
    nt->OptionalHeader.FileAlignment = 0x200;
    auto sec = IMAGE_FIRST_SECTION(nt);
    std::string layout;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        DWORD va = sec[i].VirtualAddress, vs = sec[i].Misc.VirtualSize;
        if (va + vs > size) vs = size - va;
        sec[i].PointerToRawData = va; sec[i].SizeOfRawData = vs; sec[i].Misc.VirtualSize = vs;
        if (!sec[i].Name[0]) { char n[9]; wsprintfA(n, ".sec%d", i + 1); memcpy(sec[i].Name, n, 8); }
        char b[96]; wsprintfA(b, " %.8s %08X+%X%s", sec[i].Name, (DWORD)base + va, vs, (sec[i].Characteristics & IMAGE_SCN_CNT_CODE) ? " code" : "");
        layout += b;
    }
    std::wstring path = dataDir + L"re5dx9-unpacked.exe";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("DUMP could not write re5dx9-unpacked.exe"); return; }
    DWORD w; WriteFile(f, img.data(), size, &w, nullptr); CloseHandle(f);
    Log(std::string("DUMP ") + when + ": " + std::to_string(size) + " bytes, " + std::to_string(unreadable) + " unreadable, code checksum " + Hex(CodeChecksum()) + ", sections" + layout);
}

// ---------- modules ----------
static void LogModules() {
    HMODULE mods[512]; DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    std::string list;
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; i++) {
        char name[MAX_PATH]; if (!GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, MAX_PATH)) continue;
        list += " "; list += name;
    }
    Log("Modules:" + list);
}

// ---------- text decoding ----------
// Font codes, from analysis\fontmap.txt (worked out from the game's own English messages): digits 0-9 are
// 00h-12h, A-Z 38h-6Ah and a-z 6Ch-9Eh, each step 2.
static const char* Glyph(unsigned c) {
    static const char* digits[] = { "0","1","2","3","4","5","6","7","8","9" };
    static char letters[2][26][2];
    static bool init = [] { for (int i = 0; i < 26; i++) { letters[0][i][0] = (char)('A' + i); letters[1][i][0] = (char)('a' + i); } return true; }();
    (void)init;
    if (c <= 0x12 && !(c & 1)) return digits[c / 2];
    if (c >= 0x38 && c <= 0x6A && !(c & 1)) return letters[0][(c - 0x38) / 2];
    if (c >= 0x6C && c <= 0x9E && !(c & 1)) return letters[1][(c - 0x6C) / 2];
    switch (c) {
    case 0x14: return "!"; case 0x16: return "?"; case 0x18: return "("; case 0x1A: return ")";
    case 0x1C: return " "; case 0x1E: return "&"; case 0x20: return ":"; case 0x22: return ";";
    case 0x24: return ","; case 0x26: return "."; case 0x28: return "\""; case 0x2A: return "'";
    case 0x2E: return "-"; case 0x30: return "/"; case 0x32: return "-"; case 0x108: return " ";
    case 0x116: return "%"; case 0x11A: return "_";
    }
    return nullptr;
}
struct Decoded { std::string speech, log; bool startsWithButton = false; bool hasLetters = false, hasDigits = false; int pairs = 0; std::vector<std::string> buttons; };
// Button icons, from the game's own help texts (analysis\messages-e.txt): 419:0 A "Run/Quick turn/Reload",
// 1 B "Partner Action", 2 X, 3 Y "Change equipped item", 4/5 left/right stick "Move/Zoom", 8/9 LT/RT
// "Brake/Accelerate", 10/11 LB/RB; 41A:0/1 the confirm and cancel buttons. [ButtonNames] in re5access.ini
// overrides any, for example 419.8=L T.
static std::string ButtonName(int tag, int arg) {
    wchar_t key[32], val[64]{}; wsprintfW(key, L"%X.%d", tag, arg);
    if (GetPrivateProfileStringW(L"ButtonNames", key, L"", val, 64, iniPath.c_str()) && val[0]) { char u[128]; WideCharToMultiByte(CP_UTF8, 0, val, -1, u, sizeof u, nullptr, nullptr); return u; }
    static const char* k419[] = { "A", "B", "X", "Y", "left stick", "right stick", "Back", "Start", "L T", "R T", "L B", "R B", "d-pad up", "d-pad down", "d-pad left", "d-pad right", "left stick click", "right stick click" };
    if (tag == 0x41A) return arg == 0 ? "A" : arg == 1 ? "B" : "button " + std::to_string(arg);
    if (arg >= 0 && arg < (int)(sizeof k419 / sizeof *k419)) return k419[arg];
    if (arg == 38) return "up";   // "<419:38>/<419:0>Run": stick forward and A
    if (arg == 39) return "down"; // "<419:39>/<419:0>Quick turn": stick back and A
    return "button " + std::to_string(arg);
}
// Kept out of DecodeRaw, whose __try can't share a function with C++ temporaries.
static __declspec(noinline) void AddIcon(Decoded& d, int tag, int arg) { d.buttons.push_back(ButtonName(tag, arg)); }
// Reads one message from p up to its end, (0, 401h), at most 600 pairs. Returns false on a bad pointer.
static bool DecodeRaw(const WORD* p, Decoded& d) {
    __try {
        // Some drawing loops (007DC2A6) start on the end marker of the message before: skip it.
        for (int k = 0; k < 2 && p[0] == 0 && p[1] == 0x401; k++) p += 2;
        for (int i = 0; i < 600; i++, p += 2) {
            WORD c = p[0], w = p[1];
            if (w >= 0x400) {
                if (w == 0x401 && c == 0) { d.pairs = i; return true; }
                int arg = -1;
                if (p[3] == w) { arg = p[2]; p += 2; i++; }
                char b[32];
                if (arg >= 0) wsprintfA(b, "<%X:%d>", w, arg); else wsprintfA(b, "<%X>", w);
                d.log += b;
                if (w == 0x403) d.speech += ' ';                       // line break
                else if (w == 0x419 || w == 0x41A) { if (d.speech.empty()) d.startsWithButton = true; d.speech += ' '; if (arg >= 0) AddIcon(d, w, arg); } // button icon
                continue;
            }
            const char* g = Glyph(c);
            if (g) { d.log += g; d.speech += g; if ((*g >= 'A' && *g <= 'Z') || (*g >= 'a' && *g <= 'z')) d.hasLetters = true; if (*g >= '0' && *g <= '9') d.hasDigits = true; }
            else { char b[16]; wsprintfA(b, "{%X}", c); d.log += b; }
        }
        d.pairs = 600; return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static std::string Tidy(const std::string& in) {
    std::string out;
    for (char c : in) { if (c == ' ' && (out.empty() || out.back() == ' ')) continue; out += c; }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// ---------- text hook ----------
// 007DA250: thiscall (message system, const pair* text, void* layout, int slot, int -1), ret 10h.
//
// The game checks its own code: patching these bytes (0.2) brought up "Virus warning: Program integrity
// check failed" and the game closed. So since 0.3 the hook is a hardware breakpoint (debug register DR0)
// on the drawing thread, caught by a vectored exception handler. No game byte changes.
// It fires for every letter drawn, so it's armed for 50 ms out of every 200 ms: text is redrawn every
// frame, so each text on screen is still seen several times a second, at a quarter of the cost.
static const BYTE kDrawPairPrologue[8] = { 0x83, 0xEC, 0x10, 0x57, 0x8B, 0x7C, 0x24, 0x18 }; // sub esp,10h; push edi; mov edi,[esp+18h]
static const DWORD kDrawPair = 0x007DA250;
static void* drawPairTramp;
struct TextEvent { DWORD tick; const WORD* start; DWORD caller; int slot; std::string ready; bool decoded = false; Decoded dec; }; // ready: already decoded (plain strings); dec: decoded by the screen text worker
static std::deque<TextEvent> events;
static std::mutex eventLock;
static const WORD* lastPair; // only the drawing thread touches it
// Records the start of each new piece of text. Called on the drawing thread; never blocks for long.
static void OnDrawPair(const WORD* text, int slot, DWORD caller) {
    // A pointer that isn't just past the previous one starts a new piece of text.
    if (text && !(lastPair && text > lastPair && text <= lastPair + 32)) {
        TextEvent e{ GetTickCount(), text, caller, slot, {} };
        std::lock_guard<std::mutex> guard(eventLock);
        if (events.size() < 8192) events.push_back(e);
    }
    lastPair = text;
}
using DrawPairFn = void* (__thiscall*)(void*, const WORD*, void*, int, int);
static void* __fastcall DrawPairHook(void* self_, void*, const WORD* text, void* layout, int slot, int x) {
    OnDrawPair(text, slot, (DWORD)_ReturnAddress());
    return ((DrawPairFn)drawPairTramp)(self_, text, layout, slot, x);
}

// Debug registers (0.4 showed they work here and nothing clears them):
//   DR0 007DA250, draw one pair (the text hook)
//   DR1 009E3390, the uIdBase constructor: every screen unit (menus, HUD) passes through it, with the new
//       object in ECX. The menu tracker below follows those objects.
// Every 10 seconds the log gives the hits on each and how many armed threads had them cleared.
static const DWORD kUidCtor = 0x009E3390;
static const BYTE kUidCtorPrologue[4] = { 0x56, 0x8B, 0xF1, 0xE8 }; // push esi; mov esi,ecx; call 00433CF0
static DWORD bpAddr[4];
static std::vector<DWORD> newUnits;   // filled on the game's thread, taken by the menu tracker
static std::mutex unitLock;
// 0.8: DR2 009E5DE0, uIdBase "draw message N in colour C" (130 callers: every menu's entry loops, through
// 009E5E90 or directly). thiscall (x, y, ?, const DWORD* colour, int message, int slot, -1). The menu
// code picks the colour by whether the entry is under the cursor (00A272F6: cmp i, [esi+48h]), so the
// entry drawn in a different colour from its siblings is the highlighted one.
static const DWORD kDrawLabel = 0x009E5DE0;
static const BYTE kDrawLabelPrologue[8] = { 0x53, 0x55, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x20 }; // push ebx,ebp,esi,edi; mov edi,[esp+20h]
struct LabelDraw { DWORD tick, unit, caller, colour; int message; };
static std::vector<LabelDraw> labelDraws;
static std::mutex labelLock;
// 0.12: DR3 007DBFB0, draw a whole text: thiscall (const pair* text, 0, font, const Params* p, 0, 0), ret 18h.
// Every text the game draws from its messages or from a built string passes through it once per frame
// (item names, prices, money, descriptions), unlike 007DA250, which the 0.11 logs showed fires only on
// tags. p+0 and p+4 are x and y (floats), p+10h the colour. Armed only while a menu is open, in the same
// 50 ms windows as DR0. The text is copied in the handler, since built strings (numbers) live on the stack.
static const DWORD kDrawText = 0x007DBFB0;
static const BYTE kDrawTextPrologue[10] = { 0x8A, 0x44, 0x24, 0x0C, 0x81, 0xEC, 0xAC, 0x02, 0x00, 0x00 }; // mov al,[esp+0Ch]; sub esp,2ACh
static const int kScreenPairs = 160;
struct ScreenDraw { DWORD tick, caller, colour; float x, y; WORD pairs[2 * kScreenPairs + 2]; };
static std::vector<ScreenDraw> screenDraws;
static std::mutex screenLock;
static std::atomic<bool> gScreenTextWanted{ false }; // a menu is open: DR3 is armed
static std::atomic<int> gShopOpen{ 0 };               // the item management (buy, sell, upgrade) screen is up
static void CaptureScreenText(const DWORD* sp) {
    DWORD a[5]{}; if (!SafeCopy(a, sp, sizeof a) || !a[1]) return;
    ScreenDraw d; d.tick = GetTickCount(); d.caller = a[0]; d.colour = 0; d.x = d.y = 0;
    float p[5]{}; if (a[4] && SafeCopy(p, (void*)a[4], sizeof p)) { d.x = p[0]; d.y = p[1]; memcpy(&d.colour, &p[4], 4); }
    // Copied in 64-byte steps up to its end marker (0, 401h), so a text near the end of readable memory still copies.
    int n = 0; const BYTE* src = (const BYTE*)a[1]; bool ended = false;
    while (n < 2 * kScreenPairs && !ended) {
        if (!SafeCopy(d.pairs + n, src + n * 2, 64)) break;
        for (int k = n; k < n + 32; k += 2) if (d.pairs[k] == 0 && d.pairs[k + 1] == 0x401) { ended = true; break; }
        n += 32;
    }
    if (n == 0) return;
    if (n > 2 * kScreenPairs) n = 2 * kScreenPairs;
    d.pairs[n] = 0; d.pairs[n + 1] = 0x401;
    std::lock_guard<std::mutex> guard(screenLock);
    if (screenDraws.size() < 3000) screenDraws.push_back(d);
}
static std::atomic<DWORD> drawThread{ 0 };      // the thread that draws text, learned from the first hit
static std::atomic<DWORD> windowStart{ 0 };     // when the breakpoint was last armed
// 0.12: the item management screen draws its text on another thread than the title menus, so every thread
// that hits a windowed breakpoint is remembered here and re-armed every 200 ms, not only the first.
static std::atomic<DWORD> textThreads[8];
static std::atomic<LONG> textThreadNext{ 0 };
static void NoteTextThread() {
    DWORD t = GetCurrentThreadId();
    for (auto& s : textThreads) if (s == t) return;
    textThreads[(textThreadNext++ & 0x7FFFFFFF) % 8] = t;
}
static std::atomic<LONG> hwHits[4];
static std::atomic<LONG> otherSteps{ 0 };       // single-step exceptions at other addresses
static LONG CALLBACK BreakpointHandler(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    DWORD at = (DWORD)e->ExceptionRecord->ExceptionAddress;
    int which = -1; for (int i = 0; i < 4; i++) if (bpAddr[i] && at == bpAddr[i]) which = i;
    CONTEXT* c = e->ContextRecord;
    if (which < 0) {
        // 0.16: a breakpoint switched off since (DR3 when the last menu closes) that this thread still has armed
        // (threads are re-armed every 200 ms). Passed on, the game crashed (80000004 at 007DBFB0): disarm it on
        // this thread and carry on.
        DWORD dr[4] = { c->Dr0, c->Dr1, c->Dr2, c->Dr3 };
        for (int i = 0; i < 4; i++) if (dr[i] == at && (c->Dr7 & (1u << (2 * i)))) {
            c->Dr7 &= ~(1u << (2 * i)); c->Dr6 = 0; c->EFlags |= 0x10000;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        otherSteps++; return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD* sp = (DWORD*)c->Esp; // [0] return address, [1] first argument, [2] second, [3] third
    hwHits[which]++;
    if (which == 0) {
        OnDrawPair((const WORD*)sp[1], (int)sp[3], sp[0]);
        if (!drawThread) drawThread = GetCurrentThreadId();
        NoteTextThread();
        if (GetTickCount() - windowStart > 50) c->Dr7 &= ~1u; // the window is over: disarm DR0 until the next one
    }
    if (which == 1) { std::lock_guard<std::mutex> guard(unitLock); if (newUnits.size() < 4096) newUnits.push_back(c->Ecx); }
    if (which == 2) {
        DWORD args[6]{}; SafeCopy(args, sp, sizeof args); // [0] return, [4] colour pointer, [5] message
        LabelDraw l{ GetTickCount(), c->Ecx, args[0], 0, (int)args[5] };
        SafeCopy(&l.colour, (void*)args[4], 4);
        { std::lock_guard<std::mutex> guard(labelLock); if (labelDraws.size() < 8192) labelDraws.push_back(l); }
    }
    if (which == 3) {
        CaptureScreenText(sp);
        NoteTextThread();
        if (GetTickCount() - windowStart > 50) c->Dr7 &= ~(1u << 6); // windowed like DR0
    }
    c->Dr6 = 0;
    c->EFlags |= 0x10000;                                     // resume flag: run the instruction this time
    return EXCEPTION_CONTINUE_EXECUTION;
}
static std::atomic<LONG> clearedSeen{ 0 };
// Sets the breakpoints on one thread. Nothing here allocates: the thread may hold the heap lock while
// suspended. wasArmed: this thread was armed before, so missing breakpoints mean something cleared them.
static bool ArmThread(DWORD tid, bool wasArmed) {
    HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, tid);
    if (!h) return false;
    bool ok = false;
    if (SuspendThread(h) != (DWORD)-1) {
        CONTEXT c{}; c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(h, &c)) {
            if (wasArmed && c.Dr0 != bpAddr[0]) clearedSeen++;
            c.Dr0 = bpAddr[0]; c.Dr1 = bpAddr[1]; c.Dr2 = bpAddr[2]; c.Dr3 = bpAddr[3];
            DWORD enable = 0; for (int i = 0; i < 4; i++) if (bpAddr[i]) enable |= 1u << (2 * i);
            c.Dr7 = (c.Dr7 & ~0xFFFF00FFu) | enable; // L0-L3 for the set ones; all execute, length 1
            ok = SetThreadContext(h, &c) != 0;
        }
        ResumeThread(h);
    }
    CloseHandle(h);
    return ok;
}
static std::vector<DWORD> GameThreads() {
    std::vector<DWORD> ids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return ids;
    THREADENTRY32 t{ sizeof t };
    DWORD pid = GetCurrentProcessId(), me = GetCurrentThreadId();
    for (BOOL more = Thread32First(snap, &t); more; more = Thread32Next(snap, &t))
        if (t.th32OwnerProcessID == pid && t.th32ThreadID != me) ids.push_back(t.th32ThreadID);
    CloseHandle(snap);
    return ids;
}
// Every game thread is armed every second (the diagnostics need all of them); the drawing thread every 200 ms.
static DWORD WINAPI BreakpointWorker(void*) {
    DWORD lastReport = GetTickCount(), lastScan = 0;
    std::vector<DWORD> armedBefore;
    DWORD started = GetTickCount();
    for (;;) {
        DWORD now = GetTickCount();
        windowStart = now;
        // The game unpacks parts of its code later than others: the constructor's bytes can show up after the
        // drawing code's. It's checked until it matches, for up to 2 minutes.
        if (!bpAddr[1] && now - started < 120000 && memcmp((void*)kUidCtor, kUidCtorPrologue, sizeof kUidCtorPrologue) == 0) {
            bpAddr[1] = kUidCtor; lastScan = 0;
            Log("Screen constructor ready after " + std::to_string(now - started) + " ms, menu tracking on");
        }
        if (!bpAddr[2] && now - started < 120000 && memcmp((void*)kDrawLabel, kDrawLabelPrologue, sizeof kDrawLabelPrologue) == 0) {
            bpAddr[2] = kDrawLabel; lastScan = 0;
            Log("Menu label drawing ready after " + std::to_string(now - started) + " ms");
        }
        {   // DR3 only while a menu is open: in play it would cost time every frame for nothing.
            static bool told = false;
            bool want = gScreenTextWanted && memcmp((void*)kDrawText, kDrawTextPrologue, sizeof kDrawTextPrologue) == 0;
            if (want && !told) { told = true; Log("Screen text drawing ready, armed while menus are open"); }
            DWORD a = want ? kDrawText : 0;
            bpAddr[3] = a; // the drawing thread is re-armed with it (or without it) within 200 ms
        }
        if (now - lastScan > 1000) {
            std::vector<DWORD> ids = GameThreads();
            int armed = 0;
            for (DWORD id : ids) if (ArmThread(id, std::find(armedBefore.begin(), armedBefore.end(), id) != armedBefore.end())) armed++;
            if (!lastScan) Log("Breakpoints set on " + std::to_string(armed) + " of " + std::to_string(ids.size()) + " game threads");
            armedBefore = ids;
            lastScan = now;
        } else {
            DWORD done[8]{}; int nd = 0;
            for (auto& s : textThreads) { DWORD t = s; bool dup = false; for (int k = 0; k < nd; k++) if (done[k] == t) dup = true; if (t && !dup) { done[nd++] = t; ArmThread(t, false); } }
            if (!nd) if (DWORD t = drawThread) ArmThread(t, false);
        }
        Sleep(200);
        if (now - lastReport > 10000) {
            char b[200];
            wsprintfA(b, "BP hits: draw pair %d, screens created %d, menu labels %d, screen texts %d; other single steps %d; cleared %d; drawing thread %u; threads %d",
                hwHits[0].exchange(0), hwHits[1].exchange(0), hwHits[2].exchange(0), hwHits[3].exchange(0), otherSteps.exchange(0), clearedSeen.exchange(0), (unsigned)drawThread, (int)armedBefore.size());
            Log(b);
            lastReport = now;
        }
    }
}
static bool InstallDrawPairBreakpoint() {
    if (memcmp((void*)kDrawPair, kDrawPairPrologue, sizeof kDrawPairPrologue) != 0) return false;
    bpAddr[0] = kDrawPair;
    if (memcmp((void*)kDrawLabel, kDrawLabelPrologue, sizeof kDrawLabelPrologue) == 0) bpAddr[2] = kDrawLabel;
    if (memcmp((void*)kUidCtor, kUidCtorPrologue, sizeof kUidCtorPrologue) == 0) bpAddr[1] = kUidCtor;
    else { BYTE b[4]{}; SafeCopy(b, (void*)kUidCtor, 4); char s[64]; wsprintfA(s, "Screen constructor not unpacked yet (%02X %02X %02X %02X), waiting", b[0], b[1], b[2], b[3]); Log(s); }
    if (!AddVectoredExceptionHandler(1, BreakpointHandler)) return false;
    CloseHandle(CreateThread(nullptr, 0, BreakpointWorker, nullptr, 0, nullptr));
    return true;
}
static bool InstallDrawPairHook() {
    BYTE* target = (BYTE*)kDrawPair;
    if (memcmp(target, kDrawPairPrologue, sizeof kDrawPairPrologue) != 0) return false;
    BYTE* tramp = (BYTE*)VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, target, 8); tramp[8] = 0xE9; *(DWORD*)(tramp + 9) = (DWORD)(target + 8) - (DWORD)(tramp + 13);
    drawPairTramp = tramp;
    DWORD old; VirtualProtect(target, 8, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xE9; *(DWORD*)(target + 1) = (DWORD)&DrawPairHook - (DWORD)(target + 5); target[5] = target[6] = target[7] = 0x90;
    VirtualProtect(target, 8, old, &old); FlushInstructionCache(GetCurrentProcess(), target, 8);
    return true;
}

// ---------- controller and keyboard ----------
// Navigation presses (d-pad, left stick, A, B, shoulders, and the arrow keys, Enter and Escape) let a text
// speak again right away, and tell the menu tracker which way the cursor should have moved.
enum NavDir { NavNone, NavUp, NavDown, NavLeft, NavRight, NavConfirm, NavBack, NavOther };
static const char* kNavNames[] = { "none", "up", "down", "left", "right", "confirm", "back", "other" };
static std::atomic<DWORD> lastNavTick{ 0 };
static std::atomic<WORD> gPadButtons{ 0 };      // controller 1's buttons, for the beacon controls (L3)
static std::atomic<DWORD> gInputThread{ 0 };    // the mod's own XInput polling, which the turn hook leaves alone
static std::atomic<int> gPadLX{ 0 }, gPadLY{ 0 }, gPadLT{ 0 }, gPadRT{ 0 }; // controller 1's left stick and triggers
static std::atomic<int> gLoading{ 0 };           // a loading screen (uIdNowLoading) is up
static std::atomic<int> gGameOver{ 0 };          // the game over screen (uIdGameover) is up
static std::atomic<unsigned long long> lastPress{ 0 }; // tick << 8 | NavDir, published as one value
static void Press(NavDir d) { DWORD t = GetTickCount(); lastNavTick = t; lastPress = ((unsigned long long)t << 8) | d; }
static DWORD WINAPI InputWorker(void*) {
    struct Pad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
    struct State { DWORD packet; Pad pad; };
    using GetState = DWORD(WINAPI*)(DWORD, State*);
    HMODULE xi = LoadLibraryW(L"xinput1_3.dll");
    auto xget = xi ? (GetState)GetProcAddress(xi, "XInputGetState") : nullptr;
    Log(xget ? "Controller polling on" : "xinput1_3.dll missing, controller polling off");
    if (!xget) return 0;
    WORD prev[4]{}; int prevDir[4]{};
    bool keyWas[8]{};
    gInputThread = GetCurrentThreadId();
    static const int keys[8] = { VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_ESCAPE, VK_BACK, VK_SPACE };
    static const NavDir keyDir[8] = { NavUp, NavDown, NavLeft, NavRight, NavConfirm, NavBack, NavBack, NavConfirm };
    for (;;) {
        Sleep(15);
        for (DWORD i = 0; i < 4; i++) {
            State s{}; if (xget(i, &s) != 0) continue;
            WORD b = s.pad.buttons;
            if (i == 0) { gPadButtons = b; gPadLX = s.pad.lx; gPadLY = s.pad.ly; gPadLT = s.pad.lt; gPadRT = s.pad.rt; }
            int dir = s.pad.ly > 16000 ? NavUp : s.pad.ly < -16000 ? NavDown : s.pad.lx > 16000 ? NavRight : s.pad.lx < -16000 ? NavLeft : 0;
            WORD pressed = b & ~prev[i];
            if (pressed & 0x0001) Press(NavUp); else if (pressed & 0x0002) Press(NavDown);
            else if (pressed & 0x0004) Press(NavLeft); else if (pressed & 0x0008) Press(NavRight);
            else if (pressed & 0x1000) Press(NavConfirm); else if (pressed & 0x2000) Press(NavBack);
            else if (pressed & 0x0300) Press(NavOther);                                   // LB, RB
            else if (dir && dir != prevDir[i]) Press((NavDir)dir);
            prev[i] = b; prevDir[i] = dir;
        }
        DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        for (int k = 0; k < 8; k++) {
            bool down = pid == GetCurrentProcessId() && (GetAsyncKeyState(keys[k]) & 0x8000);
            if (down && !keyWas[k]) Press(keyDir[k]);
            keyWas[k] = down;
        }
    }
}

// ---------- menu tracker ----------
// RE5's menus draw their entries as pictures, so the text hook hears only the button legends. Like RE6
// Access, the cursor is found in the screen's own object. 0.5 is the learning step:
//   - every screen unit created (DR1) is followed; its class comes from its vtable (src\uid_classes.inc);
//     "MENU open" and "MENU closed" are logged;
//   - its object is copied every 15 ms;
//   - 150 ms after each press, bytes that stepped by exactly one since just before the press are logged
//     as "PRESS <dir> <class> +offset:old->new". Bytes that change with no press nearby (timers, animation)
//     are left out.
#include "uid_classes.inc"
static const char* UidClass(DWORD vt, DWORD* size) {
    for (auto& c : kUidClasses) if (c.vtable == vt) { if (size) *size = c.size; return c.name; }
    return nullptr;
}
static bool SafeRead(const void* src, void* dst, size_t n) { return SafeCopy(dst, src, n); }
// Any MT object's class, read from the game's own type records: vtable +10h is getDTI, which is
// "mov eax, <DTI>; ret"; a DTI holds the class name at +4 and the object size in the low 24 bits of +1Ch.
// The name is copied into a small cache so the pointer stays valid.
static const char* RuntimeClass(DWORD vt, DWORD* size) {
    static std::unordered_map<DWORD, std::pair<std::string, DWORD>> cache;
    static std::mutex cacheLock;
    std::lock_guard<std::mutex> guard(cacheLock);
    auto it = cache.find(vt);
    if (it != cache.end()) { if (size) *size = it->second.second; return it->second.first.empty() ? nullptr : it->second.first.c_str(); }
    std::string name; DWORD sz = 0;
    DWORD fn = 0; BYTE code[6]{}; DWORD dti = 0, namePtr = 0, sizeWord = 0; char buf[64]{};
    if (vt >= 0x00F4A000 && vt < 0x010CA000 && SafeRead((void*)(vt + 0x10), &fn, 4) && fn >= 0x00401000 && fn < 0x00F4A000 &&
        SafeRead((void*)fn, code, 6) && code[0] == 0xB8 && code[5] == 0xC3) {
        dti = *(DWORD*)(code + 1);
        if (SafeRead((void*)(dti + 4), &namePtr, 4) && SafeRead((void*)(dti + 0x1C), &sizeWord, 4) && SafeRead((void*)namePtr, buf, 63)) {
            buf[63] = 0; name = buf; sz = sizeWord & 0xFFFFFF;
        }
    }
    cache[vt] = { name, sz };
    if (size) *size = sz;
    return name.empty() ? nullptr : cache[vt].first.c_str();
}
// ---------- menu cursor speech (0.6) ----------
// The 0.5 logs showed the cursor of uIdTitle00 and uIdOption06 at +48h, stepping by one per press, the
// same place as RE6's start-up menus. The entries themselves are pictures, so they're named from tables
// here (in the order the game's messages list them) or from [MenuNames] in re5access.ini, for example
// uIdTitle00.0=Start; without a name an entry is "item N".
struct MenuNames { const char* cls; const char* screen; std::vector<const char*> entries; };
static const MenuNames kMenuNames[] = {
    { "uIdTitle00", "Title menu", {} },
    // The main menu is a 3D model (top01, title_01_e) with its words in menu_text_pc_360_BM, so it never
    // draws a message. Its entries, in the order the PC texture lists them: analysis\png.
    // 0.11: the log names the screen opened after the title menu uIdTopMenu00 (its class isn't in
    // uid_classes.inc, found by the type records), so the names go there; uIdTitle01 kept in case.
    { "uIdTopMenu00", "Main menu", { "Play game", "Records", "Leaderboards", "Library", "Options", "Credits" } },
    { "uIdTitle01", "Main menu", { "Play game", "Records", "Leaderboards", "Library", "Options", "Credits" } },
    // 0.12: the screen before each chapter (Organize, Buy, Sell, Upgrade, Ready); the entries are messages,
    // so the menu focus names them.
    { "uIdItemBox00", "Item management", {} },
    { "uIdOption06", "System settings", { "Screen resolution", "Display mode", "Vertical sync", "Refresh rate", "Framerate",
                                           "Anti-aliasing", "Motion blur", "Shadow detail", "Texture detail", "Overall quality" } },
};
// Units that are HUD or notices, not menus: their +48h isn't a cursor.
static bool IsMenuClass(const char* n) {
    if (strncmp(n, "uId", 3) != 0) return false;
    static const char* skip[] = { "uIdCockpit", "uIdWpSlot", "uIdScope", "uIdNowLoading", "uIdAlert", "uIdSaving", "uIdBase", "uIdTutorial" };
    for (auto s : skip) if (!strncmp(n, s, strlen(s))) return false;
    return true;
}
static std::string EntryName(const char* cls, int index) {
    wchar_t key[96], val[128]{}; wsprintfW(key, L"%S.%d", cls, index);
    if (GetPrivateProfileStringW(L"MenuNames", key, L"", val, 128, iniPath.c_str()) && val[0]) {
        char u[256]; WideCharToMultiByte(CP_UTF8, 0, val, -1, u, sizeof u, nullptr, nullptr); return u;
    }
    for (auto& m : kMenuNames) if (!strcmp(m.cls, cls) && index >= 0 && index < (int)m.entries.size()) return m.entries[index];
    return "item " + std::to_string(index + 1);
}
static const char* ScreenName(const char* cls) {
    for (auto& m : kMenuNames) if (!strcmp(m.cls, cls)) return m.screen;
    return nullptr;
}
static std::atomic<DWORD> lastCursorSpeech{ 0 }; // the text announcer holds back descriptions right after it
static std::atomic<DWORD> lastFocusSpeech{ 0 };  // the menu focus spoke a real entry name (0.8)
static std::atomic<int> gMenusOpen{ 0 };          // menu screens alive (not HUD): button legends are skipped then
// Texts of messages menus drew as entries in the last 2 seconds: the text announcer leaves these to the
// menu focus, which says only the highlighted one.
static std::unordered_map<std::string, DWORD> menuLabels;
static std::mutex menuLabelLock;
static bool IsMenuLabel(const std::string& t, DWORD now) {
    std::lock_guard<std::mutex> guard(menuLabelLock);
    auto it = menuLabels.find(t); return it != menuLabels.end() && now - it->second < 2000;
}

struct Tracked {
    DWORD addr = 0, firstSeen = 0, vtable = 0, size = 0;
    int cursor = -1, pauseState = -1; bool isMenu = false;
    const char* name = nullptr;
    std::deque<std::pair<DWORD, std::vector<BYTE>>> shots; // (tick, copy), the last 400 ms
    std::vector<BYTE> noisy;                                 // offsets that change without presses
};
static DWORD WINAPI MenuWorker(void*) {
    std::vector<Tracked> units;
    struct CursorSpeak { DWORD tick; const char* name; int index; };
    std::vector<CursorSpeak> cursorPending;
    unsigned long long handled = 0;
    struct Pending { DWORD tick; NavDir dir; } pending{ 0, NavNone };
    for (;;) {
        Sleep(15);
        DWORD now = GetTickCount();
        { std::vector<DWORD> fresh; { std::lock_guard<std::mutex> guard(unitLock); fresh.swap(newUnits); }
          for (DWORD a : fresh) { bool have = false; for (auto& u : units) if (u.addr == a) { have = true; u.name = nullptr; u.firstSeen = now; u.shots.clear(); } if (!have) { Tracked t; t.addr = a; t.firstSeen = now; units.push_back(std::move(t)); } } }
        unsigned long long p = lastPress;
        if (p != handled) { handled = p; pending = { (DWORD)(p >> 8), (NavDir)(p & 0xFF) }; }
        DWORD lastPressTick = (DWORD)(handled >> 8);
        for (size_t i = 0; i < units.size();) {
            Tracked& u = units[i];
            DWORD vt = 0;
            bool readable = SafeRead((void*)u.addr, &vt, 4);
            if (!u.name) {
                // Wait 100 ms so the constructor has finished and the vtable is the final class's.
                DWORD size = 0; const char* n = readable && now - u.firstSeen >= 100 ? RuntimeClass(vt, &size) : nullptr;
                if (!n && readable && now - u.firstSeen >= 100) n = UidClass(vt, &size);
                if (n) {
                    u.name = n; u.vtable = vt; u.size = size < 0x40 ? 0x40 : size > 0x2000 ? 0x2000 : size; u.noisy.assign(u.size, 0);
                    u.isMenu = IsMenuClass(n) && u.size >= 0x4C;
                    DWORD f[8]{}; SafeRead((void*)(u.addr + 0x40), f, sizeof f);
                    char b[160]; wsprintfA(b, " +40: %X %X %X %X %X %X %X %X", f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
                    Log(std::string("MENU open ") + n + " at " + Hex(u.addr) + " size " + Hex(u.size) + b);
                    if (u.isMenu) {
                        BYTE c = 0; SafeRead((void*)(u.addr + 0x48), &c, 1); u.cursor = c;
                        if (const char* s = ScreenName(n)) Speak(s, false);
                    }
                } else if (now - u.firstSeen > 3000) { Log("MENU unknown object at " + Hex(u.addr) + ", vtable " + Hex(vt)); units.erase(units.begin() + i); continue; }
                i++; continue;
            }
            if (!readable || vt != u.vtable) { Log(std::string("MENU closed ") + u.name + " at " + Hex(u.addr)); units.erase(units.begin() + i); continue; }
            std::vector<BYTE> shot(u.size);
            if (!SafeRead((void*)u.addr, shot.data(), u.size)) { i++; continue; }
            // The cursor: a change of +48h within a second of a direction press speaks the entry.
            if (u.isMenu) {
                int c = shot[0x48];
                if (c != u.cursor) {
                    NavDir d = (NavDir)(handled & 0xFF);
                    bool byPress = now - lastPressTick < 1000 && d >= NavUp && d <= NavRight;
                    Log(std::string("MENU ") + u.name + " cursor " + std::to_string(u.cursor) + " -> " + std::to_string(c) + (byPress ? "" : " (no press)"));
                    // Spoken 300 ms later, and only if the menu focus (FocusWorker) didn't name the entry by then.
                    if (byPress && c < 64) cursorPending.push_back({ now, u.name, c });
                    u.cursor = c;
                }
            }
            // Changes with no press in the last 400 ms are noise.
            if (!u.shots.empty() && now - lastPressTick > 400) {
                auto& prev = u.shots.back().second;
                for (DWORD k = 0; k < u.size; k++) if (prev[k] != shot[k] && u.noisy[k] < 255) u.noisy[k]++;
            }
            u.shots.emplace_back(now, std::move(shot));
            while (!u.shots.empty() && now - u.shots.front().first > 400) u.shots.pop_front();
            i++;
        }
        { int n = 0, l = 0, g = 0, s = 0;
          for (auto& u : units) {
              if (!u.name) continue;
              // 0.12: uIdPause00 is made when a stage loads and lives, hidden, all through play, which kept the
              // guide quiet in 0.11. The logs show +14h is 1 while the pause menu shows and drops to 0 when it
              // closes, so only then does it count.
              if (!strncmp(u.name, "uIdPause", 8)) {
                  BYTE st[2]{}; SafeRead((void*)(u.addr + 0x14), &st[0], 1); SafeRead((void*)(u.addr + 0x3C), &st[1], 1);
                  int state = st[0] | st[1] << 8;
                  if (state != u.pauseState) { Log("PAUSE +14=" + std::to_string(st[0]) + " +3C=" + std::to_string(st[1]) + (st[0] == 1 ? " (showing)" : " (hidden)")); u.pauseState = state; }
                  if (st[0] == 1) n++;
                  continue;
              }
              if (u.isMenu) n++;
              if (!strncmp(u.name, "uIdNowLoading", 13)) l++;
              if (!strncmp(u.name, "uIdGameover", 11)) g++;
              if (!strncmp(u.name, "uIdItemBox", 10) || !strncmp(u.name, "uIdShop", 7)) s++;
          }
          gMenusOpen = n; gLoading = l; gGameOver = g; gShopOpen = s; gScreenTextWanted = n > 0; }
        for (size_t k = 0; k < cursorPending.size();) {
            auto& p = cursorPending[k];
            if (now - p.tick < 300) { k++; continue; }
            if ((int)(lastFocusSpeech - p.tick) < 0) { Speak(EntryName(p.name, p.index), true); lastCursorSpeech = now; }
            cursorPending.erase(cursorPending.begin() + k);
        }
        // 150 ms after a press: compare each screen with its copy from 30 ms before the press.
        if (pending.dir != NavNone && now - pending.tick >= 150) {
            for (auto& u : units) {
                if (!u.name || u.shots.size() < 2) continue;
                const std::vector<BYTE>* before = nullptr;
                for (auto& s : u.shots) if ((int)(pending.tick - 30 - s.first) >= 0) before = &s.second;
                if (!before) continue;
                const std::vector<BYTE>& after = u.shots.back().second;
                std::string found; int n = 0;
                for (DWORD k = 0; k < u.size && n < 16; k++) {
                    if (u.noisy[k] >= 3) continue;
                    int d = (int)(signed char)(after[k] - (*before)[k]);
                    if (d != 1 && d != -1) continue;
                    // only the low byte of a value: the next byte unchanged
                    char b[48]; wsprintfA(b, " +%X:%d->%d", k, (*before)[k], after[k]); found += b; n++;
                }
                if (n) Log(std::string("PRESS ") + kNavNames[pending.dir] + " " + u.name + found);
            }
            pending.dir = NavNone;
        }
    }
}

// ---------- menu focus (0.8) ----------
// Every call to 009E5DE0 (DR2) is a screen drawing message N in colour C. The calls are grouped by screen
// and by the code that made them (one entry loop draws all of a list's entries from the same place). In a
// group of two or more entries, the one whose colour differs from the rest is under the cursor: that's
// what the menu code does (00A272F6). When it changes, its text is spoken, from the game's own English
// messages (mes_system_e). A list's value column (ON, OFF, 1920x1080...) is a group of its own, so the
// highlighted row's value is spoken after its name.
#include "system_messages.inc"
static std::string MessageText(int id) {
    if (id >= 0 && id < (int)(sizeof kSystemMessages / sizeof *kSystemMessages)) return kSystemMessages[id];
    return std::string();
}
static DWORD WINAPI FocusWorker(void*) {
    struct Entry { DWORD colour, seen, order; };
    struct Group { std::unordered_map<int, Entry> entries; int focus = -1; DWORD created = 0, order = 0; };
    std::unordered_map<unsigned long long, Group> groups;
    std::unordered_map<DWORD, DWORD> unitColour;      // a screen's highlight colour, once a group showed it
    std::unordered_map<int, bool> unknownTold;
    DWORD orderCounter = 0;
    for (;;) {
        Sleep(30);
        std::vector<LabelDraw> draws; { std::lock_guard<std::mutex> guard(labelLock); draws.swap(labelDraws); }
        DWORD now = GetTickCount();
        { std::lock_guard<std::mutex> guard(menuLabelLock);
          std::unordered_map<int, bool> done;
          for (auto& d : draws) if (!done[d.message]) { done[d.message] = true; std::string t = MessageText(d.message); if (!t.empty()) menuLabels[Tidy(t)] = now; } }
        for (auto& d : draws) {
            unsigned long long key = ((unsigned long long)d.unit << 32) | d.caller;
            Group& g = groups[key];
            if (!g.created) { g.created = now; g.order = ++orderCounter; }
            auto it = g.entries.find(d.message);
            if (it == g.entries.end()) g.entries[d.message] = { d.colour, d.tick, ++orderCounter };
            else { it->second.colour = d.colour; it->second.seen = d.tick; }
        }
        // Which entry stands out in each group.
        struct Change { DWORD order; int message; };
        std::vector<Change> changes;
        for (auto gi = groups.begin(); gi != groups.end();) {
            Group& g = gi->second; DWORD unit = (DWORD)(gi->first >> 32);
            for (auto e = g.entries.begin(); e != g.entries.end();) { if (now - e->second.seen > 600) e = g.entries.erase(e); else ++e; }
            if (g.entries.empty()) { if (now - g.created > 2000) { gi = groups.erase(gi); continue; } ++gi; continue; }
            if (g.entries.size() < 2) { ++gi; continue; }
            std::unordered_map<DWORD, int> count;
            for (auto& e : g.entries) count[e.second.colour]++;
            int focus = -1;
            if (count.size() == 2) {
                auto a = count.begin(), b = std::next(a);
                DWORD lone = 0; bool found = false;
                if (a->second == 1 && b->second > 1) { lone = a->first; found = true; }
                else if (b->second == 1 && a->second > 1) { lone = b->first; found = true; }
                else if (a->second == 1 && b->second == 1 && unitColour.count(unit)) { lone = unitColour[unit]; found = count.count(lone) > 0; }
                if (found) { for (auto& e : g.entries) if (e.second.colour == lone) focus = e.first; unitColour[unit] = lone; }
            } else if (count.size() > 2 && unitColour.count(unit) && count.count(unitColour[unit]) && count[unitColour[unit]] == 1) {
                for (auto& e : g.entries) if (e.second.colour == unitColour[unit]) focus = e.first;
            }
            if (focus >= 0 && focus != g.focus) {
                g.focus = focus;
                changes.push_back({ g.order, focus });
                std::string t = MessageText(focus);
                char b[120]; wsprintfA(b, "FOCUS unit=%08X from=%08X message %d (%X), %d entries: ", unit, (DWORD)gi->first, focus, focus, (int)g.entries.size());
                Log(b + (t.empty() ? std::string("(no text)") : t));
            }
            ++gi;
        }
        if (!changes.empty()) {
            std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) { return a.order < b.order; });
            std::string say;
            for (auto& c : changes) { std::string t = MessageText(c.message); if (t.empty()) continue; if (!say.empty()) say += ", "; say += t; }
            if (!say.empty()) { Speak(say, true); lastFocusSpeech = now; lastCursorSpeech = now; }
        }
    }
}

// 0.13: every text that appears in play (subtitles, pickups, "We need a key", "Used the ...") is also handed
// to the guide, which finishes steps and notes locked doors from them.
static std::mutex gameTextLock;
static std::deque<std::string> gameTexts;
static void NoteGameText(const std::string& t) {
    if (t.empty()) return;
    std::lock_guard<std::mutex> guard(gameTextLock);
    if (gameTexts.size() < 200) gameTexts.push_back(t);
}
static std::vector<std::string> TakeGameTexts() {
    std::lock_guard<std::mutex> guard(gameTextLock);
    std::vector<std::string> v(gameTexts.begin(), gameTexts.end()); gameTexts.clear(); return v;
}

// ---------- screen text (0.12) ----------
// Every text drawn while a menu is open comes through DR3 with its place and colour. This worker:
//   - logs each new one once ("SCREEN (x,y) colour ...: text"), to learn the screens from;
//   - on the item management screen (buy, sell, upgrade, organize) passes them to the announcer, which
//     speaks texts as they appear (descriptions, prices, money, quantities, "Purchase this item?");
//   - groups texts by column: in a column of two or more where one text has a colour of its own, that one is
//     under the cursor, as with the menu focus. When it changes it's spoken with the texts on the same row
//     to its right (price, number held), and the column's other rows are left out of the announcer;
//   - R3 or F9 reads everything on screen, top to bottom.
static std::unordered_map<std::string, DWORD> shopLabels;
static std::mutex shopLabelLock;
static bool IsShopLabel(const std::string& t, DWORD now) {
    std::lock_guard<std::mutex> guard(shopLabelLock);
    auto it = shopLabels.find(t); return it != shopLabels.end() && now - it->second < 1500;
}
static DWORD WINAPI ScreenWorker(void*) {
    struct Item { DWORD seen; float x, y; DWORD colour; std::string speech; bool button; };
    std::unordered_map<std::string, Item> current;   // by logged text
    struct Group { std::unordered_map<std::string, std::pair<DWORD, DWORD>> entries; std::string focus; DWORD colour = 0; };
    std::unordered_map<int, Group> groups;            // by column
    std::unordered_map<std::string, bool> logged;
    bool readWas = false; int shopWas = 0;
    for (;;) {
        Sleep(30);
        std::vector<ScreenDraw> draws; { std::lock_guard<std::mutex> guard(screenLock); draws.swap(screenDraws); }
        DWORD now = GetTickCount();
        bool shop = gShopOpen > 0;
        if (shop != (shopWas > 0)) { Log(shop ? "SHOP screen text on" : "SHOP screen text off"); shopWas = shop; }
        std::vector<TextEvent> forward;
        std::unordered_map<std::string, bool> doneThisTick;
        for (auto& d : draws) {
            Decoded dec;
            if (!DecodeRaw(d.pairs, dec) || dec.pairs == 0) continue;
            std::string speech = Tidy(dec.speech);
            if (speech.empty() && dec.buttons.empty()) continue;
            if (doneThisTick[dec.log]) continue;
            doneThisTick[dec.log] = true;
            if (logged.size() < 4000 && !logged[dec.log]) {
                logged[dec.log] = true;
                char b[120]; sprintf_s(b, "SCREEN (%d,%d) colour %08X from %08X: ", (int)d.x, (int)d.y, d.colour, d.caller);
                Log(b + dec.log);
            }
            Item& it = current[dec.log]; it.seen = now; it.x = d.x; it.y = d.y; it.colour = d.colour; it.speech = speech; it.button = dec.startsWithButton;
            if (!dec.startsWithButton && !speech.empty()) {
                Group& g = groups[(int)floorf(d.x / 8.0f)];
                g.entries[speech] = { d.colour, now };
            }
            if (shop) { TextEvent e{ d.tick, nullptr, d.caller, 3, {} }; e.decoded = true; e.dec = dec; forward.push_back(std::move(e)); }
        }
        // The highlighted row of each list.
        struct Said { float x, y; std::string text; };
        std::vector<Said> said;
        for (auto gi = groups.begin(); gi != groups.end();) {
            Group& g = gi->second;
            for (auto e = g.entries.begin(); e != g.entries.end();) { if (now - e->second.second > 600) e = g.entries.erase(e); else ++e; }
            if (g.entries.empty()) { gi = groups.erase(gi); continue; }
            bool dr2 = false; for (auto& e : g.entries) if (IsMenuLabel(e.first, now)) dr2 = true; // the menu focus has it
            std::string focus;
            if (!dr2 && g.entries.size() >= 2) {
                std::unordered_map<DWORD, int> count; for (auto& e : g.entries) count[e.second.first]++;
                DWORD lone = 0; bool found = false;
                if (count.size() == 2) {
                    auto a = count.begin(), b = std::next(a);
                    if (a->second == 1 && b->second > 1) { lone = a->first; found = true; }
                    else if (b->second == 1 && a->second > 1) { lone = b->first; found = true; }
                    else if (a->second == 1 && b->second == 1 && g.colour && count.count(g.colour)) { lone = g.colour; found = true; }
                } else if (count.size() > 2 && g.colour && count.count(g.colour) && count[g.colour] == 1) { lone = g.colour; found = true; }
                if (found) { for (auto& e : g.entries) if (e.second.first == lone) focus = e.first; g.colour = lone; }
            }
            if (!focus.empty() && shop) {
                { std::lock_guard<std::mutex> guard(shopLabelLock); for (auto& e : g.entries) shopLabels[e.first] = now; }
                if (focus != g.focus) {
                    float fx = 0, fy = 0; for (auto& c : current) if (c.second.speech == focus && now - c.second.seen < 300) { fx = c.second.x; fy = c.second.y; }
                    said.push_back({ fx, fy, focus });
                    Log("SHOP focus " + focus + " (" + std::to_string(g.entries.size()) + " rows, column " + std::to_string(gi->first * 8) + ")");
                }
                g.focus = focus;
            }
            ++gi;
        }
        if (!said.empty()) {
            std::sort(said.begin(), said.end(), [](const Said& a, const Said& b) { return a.x < b.x; });
            std::vector<std::string> parts;
            auto add = [&](const std::string& t) { if (std::find(parts.begin(), parts.end(), t) != parts.end()) return false; parts.push_back(t); return true; };
            for (auto& s : said) {
                if (!add(s.text)) continue;
                // The rest of its row: texts level with it, to its right (price, number held).
                std::vector<std::pair<float, std::string>> row;
                for (auto& c : current) {
                    const Item& o = c.second;
                    if (now - o.seen > 300 || o.button || o.speech == s.text || o.x <= s.x || fabsf(o.y - s.y) > 6) continue;
                    row.push_back({ o.x, o.speech });
                }
                std::sort(row.begin(), row.end());
                for (auto& r : row) if (add(r.second)) { std::lock_guard<std::mutex> guard(shopLabelLock); shopLabels[r.second] = now; }
            }
            std::string say; for (auto& p : parts) { if (!say.empty()) say += ", "; say += p; }
            Speak(say, true); lastFocusSpeech = now; lastCursorSpeech = now;
        }
        if (!forward.empty()) {
            std::lock_guard<std::mutex> guard(eventLock);
            for (auto& e : forward) if (events.size() < 8192) events.push_back(std::move(e));
        }
        // R3 or F9: everything on screen, top to bottom, left to right.
        DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        bool readNow = (gPadButtons & 0x0080) || (pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_F9) & 0x8000));
        if (readNow && !readWas && gScreenTextWanted) {
            std::vector<const Item*> all;
            for (auto& c : current) if (now - c.second.seen < 500 && !c.second.button && !c.second.speech.empty()) all.push_back(&c.second);
            std::sort(all.begin(), all.end(), [](const Item* a, const Item* b) {
                int ra = (int)floorf(a->y / 10), rb = (int)floorf(b->y / 10);
                return ra != rb ? ra < rb : a->x < b->x;
            });
            std::string say; std::vector<std::string> parts;
            for (auto* i : all) { if (std::find(parts.begin(), parts.end(), i->speech) != parts.end()) continue; parts.push_back(i->speech); if (!say.empty()) say += ", "; say += i->speech; }
            Log("READ screen: " + say);
            Speak(say.empty() ? "No text on screen" : say, true); lastCursorSpeech = now;
        }
        readWas = readNow;
        for (auto it = current.begin(); it != current.end();) { if (now - it->second.seen > 2000) it = current.erase(it); else ++it; }
        { std::lock_guard<std::mutex> guard(shopLabelLock);
          for (auto it = shopLabels.begin(); it != shopLabels.end();) { if (now - it->second > 5000) it = shopLabels.erase(it); else ++it; } }
    }
}

// ---------- announcing ----------
// The game redraws text every frame. A text speaks when it appears (it wasn't drawn in the last 700 ms).
// Button legends and texts without letters are logged only. A text that reappears with no navigation press
// since it last spoke waits 10 seconds, which stops blinking texts from looping.
static DWORD WINAPI AnnounceWorker(void*) {
    struct Seen { DWORD lastDrawn = 0, spoken = 0; };
    std::unordered_map<std::string, Seen> seen;
    DWORD lastSpoke = 0, lastClean = GetTickCount();
    std::vector<std::pair<DWORD, std::string>> held;
    for (;;) {
        Sleep(30);
        std::deque<TextEvent> batch;
        { std::lock_guard<std::mutex> guard(eventLock); batch.swap(events); }
        DWORD now = GetTickCount();
        std::string say; bool navSinceSpeech = lastNavTick > lastSpoke;
        std::unordered_map<const WORD*, bool> done;
        bool shopMode = gShopOpen > 0;
        for (auto& e : batch) {
            Decoded d;
            if (e.decoded) d = e.dec;
            else if (!e.ready.empty()) { d.speech = d.log = e.ready; d.pairs = 1; d.hasLetters = true; }
            else if (done.count(e.start)) continue;
            else if ((done[e.start] = true), !DecodeRaw(e.start, d) || d.pairs == 0) {
                // Logged once per start address, to see what these are.
                static std::unordered_map<const WORD*, bool> told;
                if (told.size() < 200 && !told[e.start]) {
                    told[e.start] = true; WORD w[8]{}; SafeCopy(w, e.start, sizeof w);
                    char b[160]; wsprintfA(b, "TEXT undecoded at %08X from=%08X slot=%d: %04X %04X %04X %04X %04X %04X %04X %04X", (DWORD)e.start, e.caller, e.slot, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                    Log(b);
                }
                continue;
            }
            std::string text = Tidy(d.speech);
            Seen& s = seen[d.log];
            // Gone for under 1.5 s counts as still there: some descriptions fade out and back every 1.2 s.
            bool appeared = !s.lastDrawn || now - s.lastDrawn > 1500;
            s.lastDrawn = now;
            if (!appeared) continue;
            char head[64]; wsprintfA(head, "TEXT slot=%d from=%08X ", e.slot, e.caller);
            Log(head + d.log);
            if (gMenusOpen == 0) NoteGameText(Tidy(d.speech));
            // In play (no menu open) button icons are prompts and QTEs: icons alone say "Press A" ("Press L T and
            // R T"), icons with words say "A, Run". In menus they're legends and stay quiet.
            bool inPlay = gMenusOpen == 0;
            if (inPlay && !d.buttons.empty()) {
                std::string keys;
                for (size_t k = 0; k < d.buttons.size(); k++) { if (k) keys += k + 1 == d.buttons.size() ? " and " : ", "; keys += d.buttons[k]; }
                text = d.hasLetters ? keys + ", " + text : "Press " + keys;
                // Prompts and QTEs are urgent: said at once, cutting off anything else, even if heard recently.
                Log("PROMPT " + text);
                Speak(text, true); s.spoken = now; lastSpoke = now; lastCursorSpeech = now;
                continue;
            }
            {   // Placeholder texts the game never meant to show.
                std::string low = text; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
                if (low.find("dummy") != std::string::npos) continue;
            }
            // On the item management screen numbers count too: prices, money, how many.
            if (text.empty() || (!d.hasLetters && !(shopMode && d.hasDigits)) || d.startsWithButton) continue;
            // Said in the last 10 seconds: quiet, press or not; in the shop a press since lets an item's details
            // be heard again when the cursor comes back to it.
            if (s.spoken && now - s.spoken < 10000 && !(shopMode && lastNavTick > s.spoken)) continue;
            s.spoken = now;
            held.push_back({ now, text });
        }
        // New texts wait 120 ms, so the menu focus can claim the ones that are menu entries (it says only the
        // highlighted entry); what's left is spoken.
        std::vector<std::string> parts;
        for (size_t k = 0; k < held.size();) {
            if (now - held[k].first < 120) { k++; continue; }
            const std::string& t = held[k].second;
            if (!IsMenuLabel(t, now) && !IsShopLabel(t, now) && std::find(parts.begin(), parts.end(), t) == parts.end()) parts.push_back(t);
            held.erase(held.begin() + k);
        }
        // A piece that's part of a longer one (the two text hooks can catch the same text from different
        // starts) is left out.
        for (auto& t : parts) {
            bool inside = false;
            for (auto& o : parts) if (&o != &t && o.size() > t.size() && o.find(t) != std::string::npos && t.find_first_not_of("0123456789 ,.x") != std::string::npos) inside = true;
            if (!inside) { if (!say.empty()) say += ", "; say += t; }
        }
        // Right after a menu entry was spoken, text (its description) queues behind it instead of cutting it off.
        if (!say.empty()) { Speak(say, now - lastCursorSpeech > 500 && (navSinceSpeech || now - lastSpoke > 2000)); lastSpoke = now; }
        if (now - lastClean > 30000) {
            for (auto it = seen.begin(); it != seen.end();) { if (now - it->second.lastDrawn > 60000) it = seen.erase(it); else ++it; }
            lastClean = now;
        }
    }
}

static std::atomic<bool> inputCreated{ false };
static DWORD WINAPI StartupWorker(void*) {
    CloseHandle(CreateThread(nullptr, 0, InputWorker, nullptr, 0, nullptr));
    if (!GetPrivateProfileIntW(L"RE5Access", L"DumpCode", 0, iniPath.c_str())) return 0;
    // Wait for the game to open DirectInput (its window is up by then), then a little longer so the
    // unpacker is certainly done, and dump once.
    for (int i = 0; i < 600 && !inputCreated; i++) Sleep(100);
    Sleep(5000);
    LogModules();
    DumpImage(inputCreated ? "after DirectInput started" : "after 60 seconds");
    Speak("R E 5 Access: game code saved", false);
    return 0;
}

#include "beacon.inl"

// ---------- startup ----------
static void Start() {
    wchar_t path[MAX_PATH]{}; GetModuleFileNameW(self, path, MAX_PATH); dllDir = path; dllDir = dllDir.substr(0, dllDir.find_last_of(L"\\/") + 1);
    wchar_t local[MAX_PATH]{}; GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH); dataDir = std::wstring(local) + L"\\RE5 Access\\";
    CreateDirectoryW(dataDir.c_str(), nullptr);
    iniPath = dllDir + L"re5access.ini";
    RotateLogs();
    if (!GetPrivateProfileIntW(L"RE5Access", L"Enabled", 1, iniPath.c_str())) { Log("Disabled by re5access.ini"); return; }
    InstallCrashLogging();
    Log("RE5 Access " VERSION " loaded");
    { SYSTEMTIME t; GetLocalTime(&t); char b[64]; wsprintfA(b, "Session started %04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute); Log(b); }
    { wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH); char a[MAX_PATH * 2]; WideCharToMultiByte(CP_UTF8, 0, exe, -1, a, sizeof a, nullptr, nullptr); Log(std::string("Game: ") + a); }
    wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, SpeechWorker, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, StartupWorker, nullptr, 0, nullptr));
    // The game's code is unpacked only after the loader runs, so the hook waits for it in its own thread.
    CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD {
        for (int i = 0; i < 600; i++) {
            if (memcmp((void*)kDrawPair, kDrawPairPrologue, sizeof kDrawPairPrologue) == 0) break;
            Sleep(50);
        }
        // HookMode=patch is the 0.2 code patch, which the game's integrity check catches; kept for testing.
        wchar_t mode[16]{}; GetPrivateProfileStringW(L"RE5Access", L"HookMode", L"breakpoint", mode, 16, iniPath.c_str());
        bool patch = !lstrcmpiW(mode, L"patch");
        if (!lstrcmpiW(mode, L"off")) { Log("HookMode=off: no hooks, speech only"); Speak("R E 5 Access loaded, hooks off"); return 0; }
        if (patch ? InstallDrawPairHook() : InstallDrawPairBreakpoint()) {
            Log(std::string("Text hook installed at ") + Hex(kDrawPair) + (patch ? " (code patch)" : " (hardware breakpoint)"));
            CloseHandle(CreateThread(nullptr, 0, AnnounceWorker, nullptr, 0, nullptr));
            CloseHandle(CreateThread(nullptr, 0, MenuWorker, nullptr, 0, nullptr));
            CloseHandle(CreateThread(nullptr, 0, FocusWorker, nullptr, 0, nullptr));
            CloseHandle(CreateThread(nullptr, 0, ScreenWorker, nullptr, 0, nullptr));
            if (GetPrivateProfileIntW(L"Beacons", L"Enabled", 1, iniPath.c_str())) beacon::Start();
            Speak("R E 5 Access loaded");
        } else {
            Log("Text hook failed: unexpected bytes at " + Hex(kDrawPair) + ", unsupported game version");
            Speak("R E 5 Access: unsupported game version, speech off");
        }
        return 0;
    }, nullptr, 0, nullptr));
}

// ---------- dinput8 proxy ----------
using DI8Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID* out, LPUNKNOWN outer) {
    static DI8Create real = [] {
        wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
        HMODULE m = LoadLibraryW((std::wstring(sys) + L"\\dinput8.dll").c_str());
        return m ? (DI8Create)GetProcAddress(m, "DirectInput8Create") : nullptr;
    }();
    if (!inputCreated.exchange(true)) Log("Game opened DirectInput");
    return real ? real(inst, ver, riid, out, outer) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        self = h; DisableThreadLibraryCalls(h);
        // 0.16: the logs show the mod starting twice in one game process (the game unloads and loads dinput8
        // again), which wiped the guide's state mid-game. Pinned, this module is never unloaded.
        { HMODULE pinned = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&DllMain, &pinned); }
        Start();
    } else if (reason == DLL_PROCESS_DETACH) {
        CrashLog("Game closing"); // no lock: other threads are already gone
    }
    return TRUE;
}
