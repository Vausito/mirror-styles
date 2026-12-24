// Finds the game's "shared" script in memory. MIT license, (c) 2026 Vausito. The same file is used by several of my mods.
// Where the script is changes from one start to the next, and on some runners it is not at a round (1 MB) address: that is
// what the older versions missed. So: ask the game first (ask), and search the memory only when it gives no answer (search).
// Everything is read with peek() (ReadProcessMemory): nothing of the game is hooked or changed here.
// The file that includes this one gives:
//   peek(from, to, size)  copies memory, false if it is not readable
//   state(base)           0 = not the script, 1 = original, 2 = ours, 3 = mixed
//   CODE, SPAN, FIRST     bytes from the base to the code, to the end of the last place checked, and to the first place checked
typedef unsigned long long u64; typedef unsigned int u32;
static const u32 SHARED = 0x08D17348;
template <class T> static bool get(u64 a, T& v) { return a > 0xFFFF && a < 0x7FFFFFFF0000ULL && peek((void*)a, &v, sizeof v); }

// ---- ask the game
// While a script runs, its thread is in the game's TLS block (+0x1478). Script thread: first program +0x20, top frame
// +0x48, one frame every 0x38 bytes {u64 where it is, u64 program}. Program: name +0x10, code +0xE8, size +0xF8, the
// programs it uses at +0x148 (24 bytes each, program first), how many at +0x144.
static u32 g_asked = 0, g_running = 0;  // for the log: times asked, times a script was running
static u64 g_spots[8192]; static int g_nspots = 0;  // every place where the game could keep the running script thread
static u64 g_spot = 0;                              // the right one, once seen

static bool program(u64 p, u32& name, u64& code) {
    char c; u32 size; return get(p + 0x10, name) && name && get(p + 0xE8, code) && get(p + 0xF8, size) && size > 16 && size < 0x8000000 && get(code, c) && get(code + size - 1, c);
}
static u64 imported(u64 p) {
    u64 table, q, code; u32 n, name; if (!get(p + 0x148, table) || !table || !get(p + 0x144, n)) return 0;
    n &= 0xFFFF; if (n > 1024) return 0;
    for (u32 i = 0; i < n && get(table + 24ull * i, q); i++) if (get(q + 0x10, name) && name == SHARED && program(q, name, code)) return code;
    return 0;
}
// 0 = not a script thread, 1 = one, but "shared" is not in sight, 2 = found
static int from_thread(u64 th, u64& code) {
    u64 top, c, seen[13]; int n = 0; u32 name;
    if (!get(th + 0x48, top) || !top) return 0;
    for (int i = 0; i < 12; i++) {
        u64 q[2]; if (!get(top - 0x38ull * i, q) || !q[0] || !q[1] || !program(q[1], name, c) || q[0] < c || q[0] - c >= 0x8000000) break;
        if (name == SHARED) { code = c; return 2; }
        seen[n++] = q[1];
    }
    if (!n) return 0;
    u64 root; if (get(th + 0x20, root) && root) seen[n++] = root;
    for (int i = 0; i < n; i++) if (u64 x = imported(seen[i])) { code = x; return 2; }
    return 1;
}
static void list_spots() {  // TLS block +0x1478, for each block of each thread
    typedef LONG(NTAPI * Query)(HANDLE, int, void*, ULONG, ULONG*);
    static Query query = (Query)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    g_nspots = 0; if (!query) return;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); if (s == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 t; t.dwSize = sizeof t;
    for (BOOL ok = Thread32First(s, &t); ok; ok = Thread32Next(s, &t)) {
        if (t.th32OwnerProcessID != GetCurrentProcessId()) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, t.th32ThreadID); if (!h) continue;
        struct { u64 status, teb, rest[4]; } b = {}; u64 tls = 0, blocks[128] = {}, v;
        if (query(h, 0, &b, 48, 0) >= 0 && get(b.teb + 0x58, tls) && tls) {
            size_t n = sizeof blocks, page = 0x1000 - (tls & 0xFFF);
            if (!peek((void*)tls, blocks, n) && page < n) peek((void*)tls, blocks, page);
            for (u64 k : blocks) if (g_nspots < 8192 && k && get(k + 0x1478, v)) g_spots[g_nspots++] = k + 0x1478;
        }
        CloseHandle(h);
    }
    CloseHandle(s);
}
// Base of the script the game uses, or 0. A script only runs for a part of each frame, so this looks many times in a row
// (about 0.1 s, or 1 s without a 1 ms timer).
static unsigned char* ask() {
    if (!g_spot) list_spots();
    bool any = false; g_asked++;
    for (int pass = 0; pass < 60; pass++, Sleep(1)) {
        for (int i = 0; i < (g_spot ? 1 : g_nspots); i++) {
            u64 at = g_spot ? g_spot : g_spots[i], th, code; if (!get(at, th) || !th) continue;
            int k = from_thread(th, code); if (!k) continue;
            if (!any) { any = true; g_running++; }
            g_spot = at; if (k == 2) return (unsigned char*)code - 0x180;  // the code is 0x180 bytes into the script file
            break;
        }
    }
    if (!any) g_spot = 0;  // that thread may be gone: look at all of them next time
    return 0;
}

// ---- search the memory
// Goes through the whole memory once, every 64 KB (the smallest step between two allocations). A place is only looked at when
// everything from it to the last byte we check is committed, readable and not a guard page (a script can span several
// neighbouring regions), and when its first page is in RAM (reading the others would make the game use more memory).
struct Found { unsigned char *original, *other; int originals, others; };
static Found search() {
    const DWORD readable = PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READ | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
    static PSAPI_WORKING_SET_EX_INFORMATION w[1024]; int n = 0; const u64 step = 0x10000;
    Found r = {}; MEMORY_BASIC_INFORMATION m; u64 a = 0, end = 0, next = 0; u32 regions = 0, batches = 0;  // [.., end) = readable run so far, next = next place in it
    auto flush = [&] {
        if (n && K32QueryWorkingSetEx(GetCurrentProcess(), w, n * sizeof w[0])) for (int i = 0; i < n; i++) {
            if (!w[i].VirtualAttributes.Valid) continue;
            unsigned char* base = (unsigned char*)w[i].VirtualAddress - FIRST; int x = state(base);
            if (x == 1) { r.originals++; r.original = base; } else if (x) { r.others++; r.other = base; }
        }
        n = 0; if (++batches % 32 == 0) Sleep(1);
    };
    while (VirtualQuery((void*)a, &m, sizeof m) == sizeof m) {
        u64 b = (u64)m.BaseAddress, e = b + m.RegionSize;
        if (e <= a) break;
        if (m.State == MEM_COMMIT && m.Type != MEM_IMAGE && (m.Protect & readable) && !(m.Protect & (PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE))) {
            if (b != end) next = (b + step - 1) & ~(step - 1);  // a new run starts here
            end = e;
            for (; next + SPAN <= end; next += step) { if (n == 1024) flush(); w[n++].VirtualAddress = (void*)(next + FIRST); }
        }
        a = e;
        if (++regions % 4096 == 0) Sleep(1);  // let the game's own memory calls through
    }
    flush();
    return r;
}

// ---- both, called often: a place worth watching, or 0
// present: a known place has the script. lost: ms since the last time one had it.
struct Finder {
    DWORD asked, searched; bool answered; unsigned char* said;  // said: what the game answered last
    unsigned char* look(bool present, DWORD lost) {
        DWORD now = GetTickCount();
        if (now - asked >= (present ? (answered ? 60000u : 20000u) : lost > 600000 ? 30000u : lost < 120000 || g_spot ? 2000u : 10000u)) {
            said = ask(); answered = said != 0; asked = GetTickCount();
            if (said) return state(said) ? said : 0;
        }
        // The search costs more: not when the game answers, and less often when its scripts can be seen running without this one (menus).
        if (!answered && now - searched >= (present ? 60000u : lost < 300000 && !g_spot ? 5000u : 30000u)) {
            Found f = search(); searched = GetTickCount();
            // more than one original copy: cannot tell which one the game uses, so wait for the next time
            return f.originals == 1 ? f.original : !present && !f.originals && f.others == 1 ? f.other : 0;
        }
        return 0;
    }
    // True once for each script the game uses that is not as we know it, when it has been so for 15 s (not whole yet before that).
    bool unknown() {
        static unsigned char* at = 0; static DWORD since = 0; static bool told = false;
        if (!said || state(said)) { at = 0; return false; }
        if (at != said) { at = said; since = GetTickCount(); told = false; }
        if (told || GetTickCount() - since < 15000) return false;
        return told = true;
    }
};
