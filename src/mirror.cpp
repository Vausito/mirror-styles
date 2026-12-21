// Mirror Styles - GTA VI (v1.0.2.1) single-player plugin for VISE.
//
// What it does, entirely in memory (no game file is changed or shipped):
//  1. Safehouse mirror lists: the game loads catalog_shop_sp as-is in memory. The mirror's lists
//     (Lucia hair / makeup, Jason hair / beard) are {u64 address, u16 count, u16 capacity} headers.
//     We copy each original list to our own buffer, append the Magazine styles and every salon /
//     barber style the tracker script (mirror_tracker.luau) has seen in the inventory, and point the
//     header to it. New purchases are appended live.
//  2. Free at the mirror: the mirror only applies styles with the mirror tariff. For the styles we add,
//     the salon tariff is renamed to the mirror tariff and the salon price set to 0 (catalog_price_sp).
//  3. "Current hair is too short": the game's "shared" script compares the wanted hair length with the
//     worn piece, found by two hashes. At 8 places those hashes are replaced so the piece is never
//     found (infinite length) and any length can be chosen. Patched only once the script has been
//     intact in memory for 5 s (patching while the game is still loading it crashes the game).
//
// Every write first checks the expected value; if it differs, nothing is written.
// Files next to the plugin: mirror.txt (data), mirror.log (log).
// Tracker data: ..\scripts\.data\mirror_tracker.json (written by VISE storage).
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include "sites.h"

static char g_dir[MAX_PATH];
static std::string g_logPath, g_cfgPath, g_trackerPath;

// ---------------------------------------------------------------- log
static char g_lastLine[512];
static SRWLOCK g_logLock = SRWLOCK_INIT;
static void logf(const char* fmt, ...) {
    AcquireSRWLockExclusive(&g_logLock);
    char m[512]; va_list a; va_start(a, fmt); vsnprintf(m, sizeof m, fmt, a); va_end(a);
    if (strcmp(m, g_lastLine) != 0) {  // never the same line twice in a row
        strcpy(g_lastLine, m);
        FILE* f = fopen(g_logPath.c_str(), "a");
        if (f) { SYSTEMTIME t; GetLocalTime(&t); fprintf(f, "%02d:%02d:%02d %s\n", t.wHour, t.wMinute, t.wSecond, m); fclose(f); }
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

static bool hexbytes(const char* s, unsigned char* out, size_t n) {
    for (size_t i = 0; i < n; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return false; out[i] = (unsigned char)v; }
    return true;
}

// ---------------------------------------------------------------- data (mirror.txt)
struct Style { std::string who, list; unsigned id; size_t tariffOff; bool owned; };
struct List { size_t off; unsigned n0; unsigned long long* header; unsigned char* buf; unsigned n, cap; };

static size_t g_shopOff; static unsigned char g_shopSig[48];
static std::vector<size_t> g_priceSig;
static std::vector<Style> g_styles;
static std::map<std::string, List> g_lists;                                  // list name -> list
static std::map<unsigned, std::vector<std::pair<size_t, unsigned>>> g_cost;  // style -> (price offset, salon price)
static const unsigned char SALON[4] = {0x6b,0xec,0x6f,0xc9}, MIRROR[4] = {0x3b,0x58,0x79,0x3b};

static bool readConfig() {
    FILE* f = fopen(g_cfgPath.c_str(), "r");
    if (!f) { logf("%s not found: nothing to do", g_cfgPath.c_str()); return false; }
    char l[512], a[64], b[128], c[64]; unsigned long long x, y; int d;
    while (fgets(l, sizeof l, f)) {
        if (sscanf(l, "SHOP %llx %127s", &x, b) == 2) { g_shopOff = (size_t)x; hexbytes(b, g_shopSig, 48); }
        else if (sscanf(l, "LIST %63s %llx %llx", a, &x, &y) == 3) g_lists[a] = {(size_t)x, (unsigned)y, 0, 0, 0, 0};
        else if (sscanf(l, "STYLE %63s %llx %63s %llx %d", a, &x, c, &y, &d) == 5) g_styles.push_back({a, c, (unsigned)x, (size_t)y, d != 0});
        else if (sscanf(l, "COST %llx %llx %x", &x, &y, (unsigned*)&d) == 3) g_cost[(unsigned)x].push_back({(size_t)y, (unsigned)d});
        else if (strncmp(l, "PRICE", 5) == 0) { char* p = l + 5; char* e; for (;;) { unsigned long long v = strtoull(p, &e, 16); if (e == p) break; g_priceSig.push_back((size_t)v); p = e; } }
    }
    fclose(f);
    logf("data: %zu styles, %zu lists, %zu price checkpoints", g_styles.size(), g_lists.size(), g_priceSig.size());
    return !g_styles.empty();
}

// ---------------------------------------------------------------- finding the catalogs in memory
static bool isShop(unsigned char* b, size_t size) {
    if (size < g_shopOff + 48) return false;
    __try { return memcmp(b + g_shopOff, g_shopSig, 48) == 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool isPrices(unsigned char* b, size_t size) {
    if (g_priceSig.empty()) return false;
    __try {
        for (size_t o : g_priceSig) {
            if (size < o + 4) return false;
            if (memcmp(b + o, SALON, 4) != 0 && memcmp(b + o, MIRROR, 4) != 0) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// a memory region that starts with the catalog file (the game loads it as-is)
static unsigned char* findRegion(bool (*match)(unsigned char*, size_t), const char* what) {
    unsigned char* addr = 0; MEMORY_BASIC_INFORMATION mbi; unsigned char* res = 0; int n = 0;
    while (VirtualQuery(addr, &mbi, sizeof mbi) == sizeof mbi) {
        unsigned char* b = (unsigned char*)mbi.BaseAddress;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & PAGE_READWRITE) && !(mbi.Protect & (PAGE_GUARD | PAGE_WRITECOMBINE | PAGE_NOCACHE))
            && match(b, mbi.RegionSize)) { n++; if (!res) res = b; }
        unsigned char* next = b + mbi.RegionSize; if (next <= addr) break; addr = next;
    }
    if (n != 1) { logf("%s: %d region(s) found, nothing written", what, n); return 0; }
    logf("%s found at %p", what, res);
    return res;
}

static unsigned char* g_shop; static unsigned char* g_prices;
static bool stillThere(unsigned char* b, bool (*match)(unsigned char*, size_t)) {
    if (!b) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(b, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT) return false;
    return match(b, mbi.RegionSize - (size_t)(b - (unsigned char*)mbi.BaseAddress));
}

// ---------------------------------------------------------------- mirror lists
static const unsigned char ENTRY_TAIL[20] = {0xc4,0x60,0xb3,0xd3};  // after the id: c460b3d3 then 16 zero bytes

static void writeEntry(unsigned char* p, unsigned id) { memcpy(p, &id, 4); memcpy(p + 4, ENTRY_TAIL, 20); }

// header of an original list: the only {shop+off, n0, n0} value in the region
static unsigned long long* findHeader(unsigned char* b, size_t size, const List& L) {
    unsigned long long want = (unsigned long long)(b + L.off); unsigned long long* res = 0; int n = 0;
    __try {
        for (size_t i = 0; i + 16 <= size; i += 8) {
            unsigned long long* q = (unsigned long long*)(b + i);
            if (*q == want && *(unsigned short*)(q + 1) == L.n0 && *((unsigned short*)(q + 1) + 1) == L.n0) { n++; res = q; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return n == 1 ? res : 0;
}

static bool contains(const List& L, unsigned id) {
    for (unsigned k = 0; k < L.n; k++) if (memcmp(L.buf + 24 * k, &id, 4) == 0) return true;
    return false;
}

static void publish(List& L) {  // count and capacity in one u32 write, after the entries
    MemoryBarrier();
    *(volatile unsigned*)(L.header + 1) = L.n | (L.n << 16);
}

// builds every list; false if the catalog is not (yet) there
static bool buildLists() {
    MEMORY_BASIC_INFORMATION mbi;
    if (!g_shop || VirtualQuery(g_shop, &mbi, sizeof mbi) != sizeof mbi) return false;
    size_t size = mbi.RegionSize - (size_t)(g_shop - (unsigned char*)mbi.BaseAddress);
    for (auto& kv : g_lists) {
        List& L = kv.second;
        if (!L.header) {
            L.header = findHeader(g_shop, size, L);
            if (!L.header) { logf("%s: original list header (%zx, %u) not found, nothing written", kv.first.c_str(), L.off, L.n0); return false; }
        }
    }
    for (auto& kv : g_lists) {
        List& L = kv.second;
        unsigned total = L.n0; for (auto& s : g_styles) if (s.list == kv.first) total++;
        L.cap = total;
        if (!L.buf) L.buf = (unsigned char*)VirtualAlloc(0, (size_t)total * 24 + 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!L.buf) { logf("out of memory"); return false; }
        __try { memcpy(L.buf, g_shop + L.off, (size_t)L.n0 * 24); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        L.n = L.n0;
        for (auto& s : g_styles) if (s.list == kv.first && s.owned && !contains(L, s.id)) writeEntry(L.buf + 24 * L.n++, s.id);
        *(volatile unsigned long long*)L.header = (unsigned long long)L.buf;  // the first n0 entries are identical: safe
        publish(L);
        logf("%s: list of %u styles (%u original) at %p, header %p", kv.first.c_str(), L.n, L.n0, L.buf, L.header);
    }
    return true;
}

static bool listStillOurs(const List& L) {
    __try { return *L.header == (unsigned long long)L.buf; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---------------------------------------------------------------- free at the mirror (idempotent)
static bool makeFree(const Style& s) {
    if (!s.tariffOff) return true;
    if (!stillThere(g_prices, isPrices)) g_prices = findRegion(isPrices, "price catalog");
    if (!g_prices) { logf("%08X: tariff not changed yet (price catalog not found)", s.id); return false; }
    __try {
        unsigned char* p = g_prices + s.tariffOff;
        if (memcmp(p, MIRROR, 4) == 0) { /* already free */ }
        else if (memcmp(p, SALON, 4) == 0) { memcpy(p, MIRROR, 4); logf("%08X: mirror tariff set at %zx", s.id, s.tariffOff); }
        else logf("%08X: tariff at %zx = %02x%02x%02x%02x unexpected, not changed", s.id, s.tariffOff, p[0], p[1], p[2], p[3]);
        for (auto& c : g_cost[s.id]) {  // the salon price stays attached to the tariff: set it to 0, or the mirror charges it
            unsigned* q = (unsigned*)(g_prices + c.first);
            if (*q == 0) continue;
            if (*q == c.second) { *q = 0; logf("%08X: price %u set to 0 at %zx", s.id, c.second, c.first); }
            else logf("%08X: price at %zx = %u unexpected (expected %u), not changed", s.id, c.first, *q, c.second);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("price catalog access error"); g_prices = 0; return false; }
    return true;
}

static bool g_built;
static bool addStyle(Style& s) {
    if (!g_built) return false;  // not yet: retried next round
    auto it = g_lists.find(s.list); if (it == g_lists.end()) return true;
    List& L = it->second;
    if (!contains(L, s.id)) {
        if (L.n >= L.cap) { logf("list %s full", s.list.c_str()); return true; }
        writeEntry(L.buf + 24 * L.n++, s.id);
        __try { publish(L); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("header write error"); return false; }
        logf("%s %08X added to %s (%u styles)", s.who.c_str(), s.id, s.list.c_str(), L.n);
    }
    makeFree(s);
    return true;
}

// tracker file: {"jason":{"96D6A1F0":true},"lucia":{"59A05B59":true}}
static std::set<std::pair<std::string, unsigned>> readTracker() {
    std::set<std::pair<std::string, unsigned>> r;
    FILE* f = fopen(g_trackerPath.c_str(), "rb"); if (!f) return r;
    std::string t; char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof buf, f)) > 0) t.append(buf, n); fclose(f);
    std::string who;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] != '"') continue;
        size_t j = t.find('"', i + 1); if (j == std::string::npos) break;
        std::string w = t.substr(i + 1, j - i - 1);
        if (w == "lucia" || w == "jason") who = w;
        else if (w.size() == 8 && !who.empty() && strspn(w.c_str(), "0123456789abcdefABCDEF") == 8) r.insert({who, (unsigned)strtoul(w.c_str(), 0, 16)});
        i = j;
    }
    return r;
}

static DWORD WINAPI catalogThread(LPVOID) {
    if (!readConfig()) return 0;
    FILETIME seen = {0, 0};
    bool tariffsDone = false; DWORD pricesSeenAt = 0, shopSeenAt = 0;
    for (;;) {
        // lists: 5 s after the shop catalog shows up (not while it is loading)
        if (!g_built) {
            if (!stillThere(g_shop, isShop)) { g_shop = findRegion(isShop, "shop catalog"); shopSeenAt = g_shop ? GetTickCount() : 0; }
            else if (GetTickCount() - shopSeenAt > 5000) g_built = buildLists();
        } else {
            for (auto& kv : g_lists) {  // the game put its own list back (catalog reloaded): start over
                if (!listStillOurs(kv.second)) {
                    logf("%s: list reset by the game, rebuilding", kv.first.c_str());
                    for (auto& k2 : g_lists) k2.second.header = 0;
                    g_built = false; g_shop = 0; break;
                }
            }
        }
        // mirror tariff + price 0 for the Magazine styles and the styles already tracked
        if (!tariffsDone && !pricesSeenAt) {
            if (!stillThere(g_prices, isPrices)) g_prices = findRegion(isPrices, "price catalog");
            if (g_prices) { pricesSeenAt = GetTickCount(); logf("price catalog seen: tariffs in 5 s"); }
        }
        if (!tariffsDone && pricesSeenAt && GetTickCount() - pricesSeenAt > 5000) {
            bool ok = true; int n = 0;
            for (auto& s : g_styles) if (s.owned && s.tariffOff) { if (!makeFree(s)) { ok = false; break; } n++; }
            if (ok) { tariffsDone = true; logf("tariffs of %d styles checked", n); }
        }
        // new purchases seen by the tracker
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(g_trackerPath.c_str(), GetFileExInfoStandard, &fa) && CompareFileTime(&fa.ftLastWriteTime, &seen) != 0) {
            bool pending = false;
            for (auto& t : readTracker())
                for (auto& s : g_styles)
                    if (!s.owned && s.who == t.first && s.id == t.second) {
                        if (g_built) logf("new purchase: %s %08X", s.who.c_str(), s.id);
                        if (addStyle(s)) s.owned = true; else pending = true;
                    }
            if (!pending) seen = fa.ftLastWriteTime;
        }
        Sleep(2000);
    }
}

// ---------------------------------------------------------------- "hair too short" rule (shared script)
namespace hairrule {
static const int N = sizeof g_sites / sizeof g_sites[0];
static const unsigned char PATCH[4] = {0x1e,0x0f,0x3c,0xad};
static const ULONG_PTR CODE = 0x182;  // script file offset of the code section

// 0 = not this script; 1 = original; 2 = patched; 3 = mixed
static int state(unsigned char* base) {
    int o = 0, c = 0;
    __try {
        if (*(unsigned short*)(base + CODE + g_sites[0].code - 24) != *(const unsigned short*)g_sites[0].before) return 0;
        for (int s = 0; s < N; s++) {
            unsigned char* p = base + CODE + g_sites[s].code;
            if (memcmp(p - 24, g_sites[s].before, 24) != 0) return 0;
            if (memcmp(p, g_sites[s].orig, 4) == 0) o++; else if (memcmp(p, PATCH, 4) == 0) c++; else return 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return o == N ? 1 : c == N ? 2 : 3;
}

// the script is not always at the start of a reservation: try every aligned address of private RW regions
static unsigned char* find(int* st, ULONG_PTR step) {
    unsigned char* a = 0; unsigned char* res = 0; int n = 0; MEMORY_BASIC_INFORMATION m;
    while (VirtualQuery(a, &m, sizeof m) == sizeof m) {
        if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE && (m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))
            && !(m.Protect & PAGE_GUARD)) {
            unsigned char* end = (unsigned char*)m.BaseAddress + m.RegionSize;
            unsigned char* b = (unsigned char*)(((ULONG_PTR)m.BaseAddress + step - 1) & ~(step - 1));
            for (; b < end; b += step) { int x = state(b); if (x) { n++; res = b; *st = x; } }
        }
        unsigned char* nx = (unsigned char*)m.BaseAddress + m.RegionSize; if (nx <= a) break; a = nx;
    }
    return n == 1 ? res : 0;
}

static bool originalAt(unsigned char* b) {
    MEMORY_BASIC_INFORMATION m;
    if (VirtualQuery(b + CODE + g_sites[N - 1].code, &m, sizeof m) != sizeof m || m.State != MEM_COMMIT) return false;
    if (VirtualQuery(b, &m, sizeof m) != sizeof m || m.State != MEM_COMMIT) return false;
    return state(b) == 1;
}
static void patchAt(unsigned char* b, DWORD t0) {
    __try { for (int s = 0; s < N; s++) memcpy(b + CODE + g_sites[s].code, PATCH, 4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("hair rule: write error"); return; }
    logf("hair rule: script patched at %p, %lu ms after plugin load: %s", b, GetTickCount() - t0, state(b) == 2 ? "OK" : "UNEXPECTED");
}

// keeps watching: if the game reloads the script (same address or elsewhere), patch it again.
// Patching WHILE the game loads the script crashes it, so wait until it has been intact for 5 s.
static DWORD WINAPI thread(LPVOID) {
    DWORD t0 = GetTickCount(), lastScan = 0, since = 0;
    unsigned char* usual = (unsigned char*)0x230A000000ULL;  // where the game usually puts it
    unsigned char* target = 0;                              // original script seen here, waiting
    for (;;) {
        unsigned char* found = 0;
        if (originalAt(target ? target : usual)) found = target ? target : usual;
        else if (GetTickCount() - lastScan > 1000) {
            lastScan = GetTickCount();
            int st = 0; unsigned char* b = find(&st, 0x100000);
            if (b && st == 1) found = b;
        }
        if (found) {
            if (found != target) { target = found; since = GetTickCount(); logf("hair rule: original script seen at %p, patching in 5 s", found); }
            else if (GetTickCount() - since >= 5000) { patchAt(target, t0); since = GetTickCount(); }
        } else if (target && state(target) != 1) {
            since = GetTickCount();  // patched, or being rewritten: restart the wait if the original comes back
        }
        Sleep(20);
    }
}
}  // namespace hairrule

BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID) {
    if (r == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        GetModuleFileNameA(h, g_dir, MAX_PATH);
        char* s = strrchr(g_dir, '\\'); if (s) s[1] = 0;
        g_logPath = std::string(g_dir) + "mirror.log";
        g_cfgPath = std::string(g_dir) + "mirror.txt";
        g_trackerPath = std::string(g_dir) + "..\\scripts\\.data\\mirror_tracker.json";
        logf("Mirror Styles loaded");
        CloseHandle(CreateThread(0, 0, catalogThread, 0, 0, 0));
        CloseHandle(CreateThread(0, 0, hairrule::thread, 0, 0, 0));
    }
    return TRUE;
}
