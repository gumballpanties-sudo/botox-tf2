#include "crashlog.h"
#include "../globals/pinned_thread.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdint>
#include <direct.h>

// Everything here runs from inside a fault, so it uses no CRT allocation, no std::string, no
// DebugLog and no engine pointer. WriteFile, a stack buffer and the loader's own module list.

// Overridable so tests/crashlog_test.cpp can point the same code at a scratch file instead of
// appending its deliberate faults to the log someone is about to read a real crash out of.
#ifndef CRASHLOG_DIR
#define CRASHLOG_DIR  "C:\\botox-tf2"
#endif
#ifndef CRASHLOG_FILE
#define CRASHLOG_FILE "C:\\botox-tf2\\crash.log"
#endif

// ---- state -------------------------------------------------------------------------------
static CRITICAL_SECTION s_cs;
static bool      s_csInit   = false;
static HANDLE    s_hFile    = INVALID_HANDLE_VALUE;
static bool      s_fileTried= false;       // OPEN failed once -> stop retrying every fault
static bool      s_header   = false;       // session banner written
static uintptr_t s_selfBase = 0;
static uintptr_t s_selfEnd  = 0;
static int       s_records  = 0;
static PVOID     s_veh      = nullptr;
static void    (*volatile s_fatalHook)() = nullptr;

void CrashLog_SetFatalHook(void (*fn)()) { s_fatalHook = fn; }

static constexpr int  k_maxRecords = 64;       // a crash loop must not fill the disk
static constexpr int  k_maxHitches = 32;
static constexpr int  k_maxFrames  = 32;
static constexpr DWORD k_hitchMs   = 100;      // main-thread frame gap worth a line

// ---- breadcrumbs -------------------------------------------------------------------------
// Literal pointers only, so the ring needs no copy and no lifetime. Written without a lock:
// a torn ring costs one garbled breadcrumb in a log, never a fault of its own.
static constexpr int k_marks = 16;
static const char* volatile s_mark[k_marks] = {};
static volatile LONG        s_markNext = 0;

void CrashLog_Mark(const char* tag)
{
    if (!tag) return;
    const LONG i = InterlockedIncrement(&s_markNext) - 1;
    s_mark[(unsigned)i & (k_marks - 1)] = tag;
}

// ---- file --------------------------------------------------------------------------------
// Opened on the FIRST record, never in DllMain: the loader lock is no place for CreateFile.
static void OpenFile()
{
    if (s_hFile != INVALID_HANDLE_VALUE || s_fileTried) return;
    s_fileTried = true;
    _mkdir(CRASHLOG_DIR);
    s_hFile = CreateFileA(CRASHLOG_FILE, FILE_APPEND_DATA,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (s_hFile == INVALID_HANDLE_VALUE) return;
    // A file that grew past a megabyte is old sessions nobody reads. Start it over rather
    // than let it grow without bound; the current session is the one being debugged.
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(s_hFile, &sz) && sz.QuadPart > (1 << 20)) {
        CloseHandle(s_hFile);
        s_hFile = CreateFileA(CRASHLOG_FILE, FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
}

static void Out(const char* fmt, ...)
{
    OpenFile();
    if (s_hFile == INVALID_HANDLE_VALUE) return;
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    int n = _vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)sizeof(buf) - 2;
    buf[n]     = '\n';
    buf[n + 1] = '\0';
    DWORD w = 0;
    WriteFile(s_hFile, buf, (DWORD)(n + 1), &w, nullptr);
}

static void Banner()
{
    if (s_header) return;
    s_header = true;
    SYSTEMTIME t{}; GetLocalTime(&t);
    Out("");
    Out("======== botox session %04d-%02d-%02d %02d:%02d:%02d  pid %lu  botox.dll %p..%p ========",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
        GetCurrentProcessId(), (void*)s_selfBase, (void*)s_selfEnd);
}

void CrashLog_Note(const char* fmt, ...)
{
    if (!s_csInit) return;
    char buf[512];
    va_list ap; va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    EnterCriticalSection(&s_cs);
    Banner();
    SYSTEMTIME t{}; GetLocalTime(&t);
    Out("[%02d:%02d:%02d] %s", t.wHour, t.wMinute, t.wSecond, buf);
    LeaveCriticalSection(&s_cs);
}

// ---- address -> module + RVA ---------------------------------------------------------------
// Module NAME plus offset, because the dll is loaded at a random base and a bare address means
// nothing later. botox.dll's own offsets resolve against build\Release\botox.map (/MAP is on).
static const char* ModuleOf(uintptr_t a, char* out, size_t cap, uintptr_t* rva)
{
    HMODULE hm = nullptr;
    if (a >= 0x10000 &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)a, &hm) && hm)
    {
        char path[MAX_PATH];
        const DWORD n = GetModuleFileNameA(hm, path, MAX_PATH);
        const char* name = path;
        for (DWORD i = 0; i < n; ++i)
            if (path[i] == '\\' || path[i] == '/') name = path + i + 1;
        _snprintf(out, cap, "%s", name);
        out[cap - 1] = '\0';
        *rva = a - (uintptr_t)hm;
        return out;
    }
    _snprintf(out, cap, "<unmapped>");
    out[cap - 1] = '\0';
    *rva = a;
    return out;
}

// ---- stack walk ----------------------------------------------------------------------------
// RtlVirtualUnwind, not dbghelp: no SymInitialize, no pdb, no lock, and it is the same unwinder
// the OS itself uses, so optimised frame-pointer-less x64 code walks correctly.
// SEH-only function -- no C++ objects here (C2712).
static bool UnwindStep(CONTEXT* ctx)
{
    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION rf = nullptr;
    __try {
        rf = RtlLookupFunctionEntry(ctx->Rip, &imageBase, nullptr);
        if (!rf) {                                   // leaf: return address sits at [rsp]
            const DWORD64 ret = *(DWORD64*)ctx->Rsp;
            ctx->Rip  = ret;
            ctx->Rsp += 8;
            return ret != 0;
        }
        PVOID   handler = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx->Rip, rf, ctx,
                         &handler, &establisher, nullptr);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return ctx->Rip != 0;
}

static int Backtrace(const CONTEXT* from, uintptr_t* out, int cap)
{
    CONTEXT ctx = *from;
    int n = 0;
    while (n < cap && ctx.Rip >= 0x10000) {
        out[n++] = (uintptr_t)ctx.Rip;
        if (!UnwindStep(&ctx)) break;
    }
    return n;
}

static void PrintMarks()
{
    char line[1024];
    int  n = 0;
    line[0] = '\0';
    const LONG next = s_markNext;
    for (int k = k_marks; k > 0 && n < (int)sizeof(line) - 80; --k) {
        const char* m = s_mark[(unsigned)(next - k) & (k_marks - 1)];
        if (!m) continue;
        // _snprintf answers -1 on truncation, which would walk n backwards -- clamp, don't add
        const int w = _snprintf(line + n, sizeof(line) - n - 1, "%s%s", n ? " > " : "", m);
        if (w <= 0) break;
        n += w;
        line[n] = '\0';
    }
    Out("   marks: %s", n ? line : "(none)");
}

static void PrintStack(const uintptr_t* frames, int n)
{
    Out("   stack:");
    for (int i = 0; i < n; ++i) {
        char      mod[64];
        uintptr_t rva = 0;
        ModuleOf(frames[i], mod, sizeof(mod), &rva);
        const bool ours = frames[i] >= s_selfBase && frames[i] < s_selfEnd;
        Out("     %02d  %s+0x%IX%s", i, mod, rva, ours ? "   <<< botox" : "");
    }
    if (n == 0) Out("     (no frames)");
}

// ---- which exceptions are worth a record ----------------------------------------------------
// First-chance handlers see EVERY exception, including the ones dih's own __try guards are there
// to swallow and the C++ throws the game does by the thousand. Only the codes that actually end
// a process get a record, and each (code, address) pair only once -- a guarded probe that faults
// in a loop then costs one line, not a log file.
static bool Fatal(DWORD c)
{
    switch (c) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_NONCONTINUABLE_EXCEPTION:
        return true;
    default:
        return false;
    }
}

static const char* CodeName(DWORD c)
{
    switch (c) {
    case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "DATATYPE_MISALIGNMENT";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:    return "FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:         return "IN_PAGE_ERROR";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_PRIV_INSTRUCTION:      return "PRIV_INSTRUCTION";
    case EXCEPTION_STACK_OVERFLOW:        return "STACK_OVERFLOW";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "NONCONTINUABLE";
    default:                              return "?";
    }
}

static bool SeenBefore(DWORD code, uintptr_t addr)
{
    static DWORD     seenCode[64];
    static uintptr_t seenAddr[64];
    static int       seenN = 0;
    for (int i = 0; i < seenN; ++i)
        if (seenCode[i] == code && seenAddr[i] == addr) return true;
    if (seenN < 64) { seenCode[seenN] = code; seenAddr[seenN] = addr; ++seenN; }
    return false;
}

static void Record(EXCEPTION_RECORD* er, CONTEXT* ctx)
{
    Banner();
    ++s_records;

    char      mod[64];
    uintptr_t rva = 0;
    const uintptr_t at = (uintptr_t)er->ExceptionAddress;
    ModuleOf(at, mod, sizeof(mod), &rva);

    SYSTEMTIME t{}; GetLocalTime(&t);
    char what[128] = {};
    if ((er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
         er->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && er->NumberParameters >= 2)
    {
        const ULONG_PTR op = er->ExceptionInformation[0];
        _snprintf(what, sizeof(what), " %s 0x%IX",
                  op == 0 ? "reading" : op == 1 ? "writing" : "executing",
                  (uintptr_t)er->ExceptionInformation[1]);
    }

    // The flag that decides who gets blamed: is dih anywhere on this stack at all.
    uintptr_t frames[k_maxFrames];
    const int nf = Backtrace(ctx, frames, k_maxFrames);
    bool ours = at >= s_selfBase && at < s_selfEnd;
    for (int i = 0; i < nf && !ours; ++i)
        ours = frames[i] >= s_selfBase && frames[i] < s_selfEnd;

    Out("");
    Out("[%02d:%02d:%02d] %s (0x%08lX)%s  at %s+0x%IX  thread %lu%s",
        t.wHour, t.wMinute, t.wSecond, CodeName(er->ExceptionCode),
        (unsigned long)er->ExceptionCode, what, mod, rva,
        GetCurrentThreadId(), ours ? "   *** botox on stack ***" : "");
    Out("   rax=%016IX rbx=%016IX rcx=%016IX rdx=%016IX",
        (uintptr_t)ctx->Rax, (uintptr_t)ctx->Rbx, (uintptr_t)ctx->Rcx, (uintptr_t)ctx->Rdx);
    Out("   rsi=%016IX rdi=%016IX rbp=%016IX rsp=%016IX",
        (uintptr_t)ctx->Rsi, (uintptr_t)ctx->Rdi, (uintptr_t)ctx->Rbp, (uintptr_t)ctx->Rsp);
    Out("   r8 =%016IX r9 =%016IX r10=%016IX r11=%016IX",
        (uintptr_t)ctx->R8, (uintptr_t)ctx->R9, (uintptr_t)ctx->R10, (uintptr_t)ctx->R11);
    PrintMarks();
    PrintStack(frames, nf);
    if (s_records == k_maxRecords)
        Out("   (record cap reached -- no further crash records this session)");
}

static LONG CALLBACK Veh(EXCEPTION_POINTERS* ep)
{
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (!Fatal(ep->ExceptionRecord->ExceptionCode))        return EXCEPTION_CONTINUE_SEARCH;
    if (s_records >= k_maxRecords || !s_csInit)            return EXCEPTION_CONTINUE_SEARCH;

    EnterCriticalSection(&s_cs);
    if (!SeenBefore(ep->ExceptionRecord->ExceptionCode,
                    (uintptr_t)ep->ExceptionRecord->ExceptionAddress)) {
        Record(ep->ExceptionRecord, ep->ContextRecord);
        if (auto fn = s_fatalHook) fn();
    }
    LeaveCriticalSection(&s_cs);

    // Never handled here. This only watches -- swallowing a fault the game meant to catch (or
    // meant to die on) would turn a readable crash into a hang.
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---- hitch trace ------------------------------------------------------------------------------
// ---- spans ---------------------------------------------------------------------------------
// Per-tag max / sum / count since the last summary. Written from the game thread and the render
// thread without a lock: a torn number costs one odd figure in a diagnostic line.
// frameMs = worst run since the last main-thread frame: HITCH lines blame THAT frame, not the
// window max (that one repeated a stale 500 ms vgui/runframe under every later hitch).
struct Span { const char* tag; double maxMs, sumMs; long n; double frameMs; };
static constexpr int k_spans = 48;   // was 32: every main-thread hook carries one now
static Span s_span[k_spans];
static int  s_spanCount = 0;
static LARGE_INTEGER s_spanFreq{};

void CrashLog_Span(const char* tag, double ms)
{
    if (!tag) return;
    int i = 0;
    for (; i < s_spanCount; ++i) if (s_span[i].tag == tag) break;
    if (i == s_spanCount) { if (i >= k_spans) return; s_span[i] = { tag, 0, 0, 0, 0 }; ++s_spanCount; }
    if (ms > s_span[i].maxMs) s_span[i].maxMs = ms;
    if (ms > s_span[i].frameMs) s_span[i].frameMs = ms;
    s_span[i].sumMs += ms; ++s_span[i].n;
}
CrashSpan::CrashSpan(const char* t) : tag(t), t0(0)
{
    if (!s_spanFreq.QuadPart) QueryPerformanceFrequency(&s_spanFreq);
    LARGE_INTEGER c{}; QueryPerformanceCounter(&c); t0 = c.QuadPart;
}
CrashSpan::~CrashSpan()
{
    LARGE_INTEGER c{}; QueryPerformanceCounter(&c);
    if (s_spanFreq.QuadPart) CrashLog_Span(tag, double(c.QuadPart - t0) * 1000.0 / double(s_spanFreq.QuadPart));
}

static constexpr double k_stutterMs   = 33.0;    // one frame of 30 fps
static constexpr double k_spanNoteMs  = 4.0;     // a span worth naming even in a smooth window
// 3 hours of 10 s windows: 180 (30 min) went blind right where "worse after a long stream" lives.
// ~300 bytes each, under the 1 MB reset in OpenFile.
static constexpr int    k_maxSummaries = 1080;

// The 4 worst single runs this window. Spans nest (overlay/build holds ov/*), so the one
// worst span is always the parent -- the runners-up name the child that made it slow.
// frame = true: this frame's runs only (HITCH), plus how much of the gap no span covers.
static void PrintTopSpans(bool frame = false, double gapMs = 0)
{
    const auto v = [frame](int i) { return frame ? s_span[i].frameMs : s_span[i].maxMs; };
    int top[4] = { -1, -1, -1, -1 };
    for (int i = 0; i < s_spanCount; ++i)
        for (int k = 0; k < 4; ++k)
            if (top[k] < 0 || v(i) > v(top[k])) {
                for (int j = 3; j > k; --j) top[j] = top[j - 1];
                top[k] = i;
                break;
            }
    char line[256]; int n = 0; line[0] = '\0';
    for (int k = 0; k < 4 && top[k] >= 0 && v(top[k]) >= 0.5; ++k) {
        const int w = _snprintf(line + n, sizeof(line) - n - 1, "%s%s %.1f", n ? ", " : "", s_span[top[k]].tag, v(top[k]));
        if (w <= 0) break;
        n += w; line[n] = '\0';
    }
    // spans nest, so the top one alone bounds what dll code ran; the rest of the gap is the engine
    // (map load, vgui, material / sound loads) or a path with no span
    if (frame && gapMs > 0)
        Out("   spans: %s | unspanned ~%.0f ms", n ? line : "(all < 0.5 ms)", gapMs - (top[0] >= 0 ? v(top[0]) : 0.0));
    else
        Out("   spans: %s", n ? line : "(all < 0.5 ms)");
}

// Every 10 s: the window's stutter frames + the spans that stood out. Caller holds nothing.
static void StutterSummary(double worstFrameMs, int stutterFrames, double windowMs)
{
    static int s_summaries = 0;
    double worstMax = 0; int iMax = -1; double worstSum = 0; int iSum = -1;
    for (int i = 0; i < s_spanCount; ++i) {
        if (s_span[i].maxMs > worstMax) { worstMax = s_span[i].maxMs; iMax = i; }
        if (s_span[i].sumMs > worstSum) { worstSum = s_span[i].sumMs; iSum = i; }
    }
    const bool say = (stutterFrames > 0 || worstMax >= k_spanNoteMs) && s_summaries < k_maxSummaries;
    if (say) {
        ++s_summaries;
        EnterCriticalSection(&s_cs);
        Banner();
        SYSTEMTIME t{}; GetLocalTime(&t);
        // a stream / recorder hook in the Present chain: Discord injects when the stream starts, so per line
        const int capture = (GetModuleHandleW(L"DiscordHook64.dll") ? 1 : 0) | (GetModuleHandleW(L"graphics-hook64.dll") ? 2 : 0) |
                            (GetModuleHandleW(L"nvspcap64.dll") ? 4 : 0);
        Out("[%02d:%02d:%02d] STUTTER %d frame(s) >= %.0f ms in %.0f s, worst %.0f ms | worst span %s %.1f ms"
            " (x%ld, %.0f ms total) | busiest %s %.0f ms total (x%ld, %.1f avg) | capture=%d",
            t.wHour, t.wMinute, t.wSecond, stutterFrames, k_stutterMs, windowMs / 1000.0, worstFrameMs,
            iMax >= 0 ? s_span[iMax].tag : "-", worstMax, iMax >= 0 ? s_span[iMax].n : 0L, iMax >= 0 ? s_span[iMax].sumMs : 0.0,
            iSum >= 0 ? s_span[iSum].tag : "-", worstSum, iSum >= 0 ? s_span[iSum].n : 0L,
            (iSum >= 0 && s_span[iSum].n) ? s_span[iSum].sumMs / s_span[iSum].n : 0.0, capture);
        PrintTopSpans();
        if (s_summaries == k_maxSummaries) Out("   (stutter summary cap reached -- no further lines)");
        LeaveCriticalSection(&s_cs);
    }
    for (int i = 0; i < s_spanCount; ++i) { s_span[i].maxMs = 0; s_span[i].sumMs = 0; s_span[i].n = 0; }
}

// ---- stall sampler -------------------------------------------------------------------------
// HITCH is written when the frame finally ends, and its spans only say which hook of ours was on
// top -- cm/move, ev/fire, fsn/hats, present/slowtick each swallowed a whole multi-second freeze
// (12-04..12-09), a different one every time, so the span names the victim, not the cause. This
// looks DURING the freeze: a watchdog sees no frame for 750 ms, suspends the main thread for one
// stack walk, resumes it, then prints. Walk while suspended (stack holds still, no lock taken but
// ntdll's unwind tables); print after resume (s_cs + the loader's module list, which the frozen
// thread could be holding).
static volatile LONG64 s_beat     = 0;      // QPC of the main thread's last frame
static DWORD           s_mainTid  = 0;
static volatile bool   s_stallStop = false;
static constexpr double k_stallMs       = 750.0;
static constexpr double k_stallRepeatMs = 2000.0;   // a long freeze gets a sample every 2 s ...
static constexpr int    k_stallPerGap   = 4;        // ... up to 4: map loads should not eat the cap
static constexpr int    k_maxStalls     = 64;
static constexpr int    k_stallFrames   = 20;

static int SampleMain(HANDLE th, uintptr_t* frames, int cap)
{
    if (SuspendThread(th) == (DWORD)-1) return -1;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    const int n = GetThreadContext(th, &ctx) ? Backtrace(&ctx, frames, cap) : 0;
    ResumeThread(th);
    return n;
}

static void StallWatch()
{
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                           FALSE, s_mainTid);
    if (!th) return;
    LARGE_INTEGER f{}; QueryPerformanceFrequency(&f);
    LONG64 seen = 0;
    int    inGap = 0, total = 0;
    double nextMs = k_stallMs;
    while (!s_stallStop && total < k_maxStalls) {
        Sleep(100);
        const LONG64 beat = s_beat;
        if (beat != seen) { seen = beat; inGap = 0; nextMs = k_stallMs; continue; }
        LARGE_INTEGER now{}; QueryPerformanceCounter(&now);
        const double age = double(now.QuadPart - beat) * 1000.0 / double(f.QuadPart);
        if (age < nextMs || inGap >= k_stallPerGap) continue;

        uintptr_t fr[k_stallFrames];
        const int n = SampleMain(th, fr, k_stallFrames);
        if (n < 0) break;
        ++inGap; ++total;
        nextMs = age + k_stallRepeatMs;
        bool ours = false;
        for (int i = 0; i < n && !ours; ++i) ours = fr[i] >= s_selfBase && fr[i] < s_selfEnd;

        EnterCriticalSection(&s_cs);
        Banner();
        SYSTEMTIME t{}; GetLocalTime(&t);
        Out("");
        Out("[%02d:%02d:%02d] STALL main thread %.0f ms without a frame (sample %d)%s",
            t.wHour, t.wMinute, t.wSecond, age, inGap, ours ? "   *** botox on stack ***" : "");
        if (inGap == 1) PrintMarks();
        PrintStack(fr, n);
        if (total == k_maxStalls) Out("   (stall cap reached -- no further stall samples)");
        LeaveCriticalSection(&s_cs);
    }
    CloseHandle(th);
}

void CrashLog_StallOff() { s_stallStop = true; }

void CrashLog_Frame()
{
    if (!s_csInit) return;
    static LARGE_INTEGER s_freq{};
    static LARGE_INTEGER s_last{};
    static LARGE_INTEGER s_window{};
    static int    s_hitches = 0;
    static int    s_stutterFrames = 0;
    static double s_worstFrame = 0;
    if (!s_freq.QuadPart) { QueryPerformanceFrequency(&s_freq); if (!s_freq.QuadPart) return; }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    s_beat = now.QuadPart;
    if (!s_mainTid) {   // first frame: this IS the main thread. Pinned: eject unmaps after it exits
        s_mainTid = GetCurrentThreadId();
        if (HANDLE h = CreatePinnedThread([] { StallWatch(); })) CloseHandle(h);
    }
    const LONGLONG prev = s_last.QuadPart;
    s_last = now;
    if (!prev) { s_window = now; return; }

    const double ms = double(now.QuadPart - prev) * 1000.0 / double(s_freq.QuadPart);
    if (ms >= k_stutterMs) { ++s_stutterFrames; if (ms > s_worstFrame) s_worstFrame = ms; }
    const double windowMs = double(now.QuadPart - s_window.QuadPart) * 1000.0 / double(s_freq.QuadPart);
    if (windowMs >= 10000.0) {
        StutterSummary(s_worstFrame, s_stutterFrames, windowMs);
        s_window = now; s_stutterFrames = 0; s_worstFrame = 0;
    }

    // this frame's span maxima are read below (hitch) and then dropped either way
    struct FrameReset { ~FrameReset() { for (int i = 0; i < s_spanCount; ++i) s_span[i].frameMs = 0; } } _reset;
    if (s_hitches >= k_maxHitches) return;
    if (ms < (double)k_hitchMs) return;
    ++s_hitches;

    EnterCriticalSection(&s_cs);
    Banner();
    SYSTEMTIME t{}; GetLocalTime(&t);
    Out("");
    Out("[%02d:%02d:%02d] HITCH %.0f ms on the main thread (vgui frame gap)",
        t.wHour, t.wMinute, t.wSecond, ms);
    PrintMarks();
    PrintTopSpans(true, ms);   // runs inside this gap only
    if (s_hitches == k_maxHitches) Out("   (hitch cap reached -- no further hitch lines)");
    LeaveCriticalSection(&s_cs);
}

// ---- install ------------------------------------------------------------------------------
// Called from DllMain, under the loader lock: PE headers off hSelfModule (no psapi call), a
// critical section, and AddVectoredExceptionHandler. No file, no CRT, no thread.
void CrashLog_Install(void* hSelfModule)
{
    if (s_csInit) return;
    s_selfBase = (uintptr_t)hSelfModule;
    s_selfEnd  = s_selfBase + 0x1000;
    if (s_selfBase) {
        auto* dos = (IMAGE_DOS_HEADER*)s_selfBase;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            auto* nt = (IMAGE_NT_HEADERS*)(s_selfBase + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE)
                s_selfEnd = s_selfBase + nt->OptionalHeader.SizeOfImage;
        }
    }
    InitializeCriticalSection(&s_cs);
    s_csInit = true;
    s_veh = AddVectoredExceptionHandler(1, Veh);   // 1 = first in line, before anyone's __except
}

// Eject, right before the dll unmaps: a VEH left registered would be the process's next
// exception jumping into freed pages. The lock is NOT deleted (same reason as DebugLog_Shutdown).
void CrashLog_Uninstall()
{
    s_stallStop = true;   // watchdog exits within 100 ms; it is pinned, so no join needed
    if (s_veh) { RemoveVectoredExceptionHandler(s_veh); s_veh = nullptr; }
    if (!s_csInit) return;
    EnterCriticalSection(&s_cs);
    if (s_hFile != INVALID_HANDLE_VALUE) { CloseHandle(s_hFile); s_hFile = INVALID_HANDLE_VALUE; }
    s_fileTried = true;   // never reopen
    LeaveCriticalSection(&s_cs);
}
