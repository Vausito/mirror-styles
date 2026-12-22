// Mirror Styles - GTA VI (v1.0.2.1) single-player plugin for VISE.
//
// What it does, entirely in memory (no game file is changed or shipped):
//  1. Safehouse mirror lists: in the shop catalog the game uses, the mirror's lists (Lucia hair / makeup,
//     Jason hair / beard) are {u64 address, u16 count, u16 capacity} headers. We copy each list to our own
//     buffer, append the Magazine styles and every salon / barber style the tracker script
//     (mirror_tracker.luau) has seen in the inventory, and point the header to it. New purchases are
//     appended live.
//  2. Free at the mirror: the mirror only applies styles with the mirror tariff. For the styles we add,
//     the salon tariff is renamed to the mirror tariff and the salon price set to 0 (price catalog).
//  3. "Current hair is too short": the game's "shared" script compares the wanted hair length with the
//     worn piece, found by two hashes. At 8 places those hashes are replaced so the piece is never
//     found (infinite length) and any length can be chosen. Patched only once the script has been
//     intact in memory for 5 s (patching while the game is still loading it crashes the game).
//
// Every write first checks the expected value; if it differs, nothing is written.
// Files next to the plugin: mirror.txt (data), mirror.log (log).
// Tracker data: ..\scripts\.data\mirror_tracker.json (written by VISE storage).
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include "sites.h"
typedef unsigned long long u64;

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

// ---------------------------------------------------------------- data (mirror.txt)
struct Style { std::string who, list; unsigned id; bool owned, told; };
// A mirror list, by name: its menu (Lucia's mirror, Jason's mirror) and its page in that menu.
struct List { unsigned menu, page; u64 header; unsigned char* buf; unsigned n, cap; };

static std::vector<Style> g_styles;
static std::map<std::string, List> g_lists = {  // list name -> list
    {"lucia-30EB82C6", {0xF5244559, 0x30EB82C6}}, {"lucia-114C7BD5", {0xF5244559, 0x114C7BD5}},
    {"jason-30EB82C6", {0xE993EC0D, 0x30EB82C6}}, {"jason-509DE9C8", {0xE993EC0D, 0x509DE9C8}}};

static bool readConfig() {
    FILE* f = fopen(g_cfgPath.c_str(), "r");
    if (!f) { logf("%s not found: nothing to do", g_cfgPath.c_str()); return false; }
    char l[512], a[64], c[64], x[32], y[32]; unsigned id;
    while (fgets(l, sizeof l, f)) {
        int k = sscanf(l, "STYLE %63s %x %63s %31s %31s", a, &id, c, x, y);  // 1.0.0 and 1.0.1 files have a position before the last field
        if (k >= 4 && g_lists.count(c)) g_styles.push_back({a, c, id, strcmp(k == 5 ? y : x, "1") == 0, false});
    }
    fclose(f);
    logf("data: %zu styles", g_styles.size());
    return !g_styles.empty();
}

// ---------------------------------------------------------------- the catalogs the game uses
// The game keeps the address of the shop catalog and of the price catalog it uses. 1.0.0 and 1.0.1 searched the memory for
// the original files and used fixed positions: another mod (Wardrobe Studio) can load its own catalogs next to them.
// A list in a catalog = {u64 address, u16 count, u16 capacity}.
//  shop:   +0x10 menus {u32 id; +8 pages} (40 bytes); page: +0 key, +0x18 child pages, +0x28 rows {u32 item, ...} (24 bytes)
//  prices: +0x30 {u32 item; +0x18 costs} (40 bytes), sorted; cost (48 bytes): +0 name, +0x10 {u32 currency, u32 amount}
static const u64 R_SHOP = 0xABB8E50, R_PRICES = 0xABB9AA8;
static const unsigned SALON = 0xC96FEC6B, MIRROR = 0x3B79583B, CASH = 0x7C407083;
static const unsigned char ROW_TAIL[20] = {0xc4,0x60,0xb3,0xd3};  // a row after the item: c460b3d3 then 16 zero bytes
struct Head { u64 p; unsigned short n, cap; unsigned pad; };

// Copies memory without ever raising an exception: false if any byte is not readable. A plain read under __try is not
// enough here: LMB and VODKA log every access violation before __except sees it (1.0.0 flooded their logs that way).
static bool peek(const void* src, void* dst, size_t n) {
    SIZE_T got = 0; return ReadProcessMemory(GetCurrentProcess(), src, dst, n, &got) && got == n;
}
static bool ptr(u64 p) { return p >= 0x10000 && p < 0x7FFFFFFF0000ULL && !(p & 3); }
static bool writable(u64 at, size_t n) {
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery((void*)at, &m, sizeof m) == sizeof m && m.State == MEM_COMMIT && (m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))
        && !(m.Protect & PAGE_GUARD) && at + n <= (u64)m.BaseAddress + m.RegionSize;
}
// writes 4 or 8 bytes at once; false: could not
static bool put(u64 at, u64 value, int size) {
    __try { if (size == 8) *(volatile u64*)at = value; else *(volatile unsigned*)at = (unsigned)value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// reads a whole list; false: not readable, or not a list
static bool listAt(u64 at, unsigned size, std::vector<unsigned char>& out, Head* h) {
    if (!peek((void*)at, h, sizeof *h) || h->cap < h->n) return false;
    out.resize((size_t)h->n * size);
    return !h->n || (ptr(h->p) && peek((void*)h->p, out.data(), out.size()));
}

// the game module: the one whose code reads the two addresses above (checked at several places, one may be hooked by another mod)
static bool reads(const unsigned char* at, u64 target) {  // mov reg, [rip + target]
    unsigned char b[7]; int d;
    if (!peek(at, b, 7) || (b[0] & 0xFB) != 0x48 || b[1] != 0x8B || (b[2] & 0xC7) != 5) return false;
    memcpy(&d, b + 3, 4); return (u64)at + 7 + (long long)d == target;
}
static bool isGame(unsigned char* m) {
    static const unsigned shop[] = {0x3E9B22A, 0x3E9B510, 0x3E9B7A6, 0x3E9B895, 0x3E9B905, 0x3E9BF1B}, prices[] = {0x1868FF1, 0x18D6BD9, 0x1B604C1, 0x1D1E225, 0x1DF7634, 0x20A0691};
    int s = 0, p = 0;
    for (unsigned r : shop) s += reads(m + r, (u64)m + R_SHOP);
    for (unsigned r : prices) p += reads(m + r, (u64)m + R_PRICES);
    return s >= 2 && p >= 2;
}
static unsigned char* findGame() {
    if (HMODULE vh = GetModuleHandleW(L"ViceHook.dll"))
        if (void* (*g)() = (void* (*)())GetProcAddress(vh, "getGameBase")) { unsigned char* m = (unsigned char*)g(); if (m && isGame(m)) return m; }
    static HMODULE all[2048]; DWORD n = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), all, sizeof all, &n)) return 0;
    for (DWORD i = 0; i < n / sizeof(HMODULE) && i < 2048; i++) if (isGame((unsigned char*)all[i])) return (unsigned char*)all[i];
    return 0;
}

static unsigned char* g_game;
// A catalog in use. ready() is true once the game has used the same one for 5 s (it is not being loaded any more).
struct Catalog {
    const char* name; u64 where, root; DWORD since; bool told;
    bool ready() {
        u64 r = 0; if (!peek(g_game + where, &r, 8) || !ptr(r)) r = 0;
        if (r != root) { root = r; since = GetTickCount(); told = false; return false; }
        if (!root || GetTickCount() - since < 5000) return false;
        if (!told) { told = true; logf("%s catalog in use: %p", name, (void*)root); }
        return true;
    }
};
static Catalog g_shop = {"shop", R_SHOP}, g_prices = {"price", R_PRICES};

// ---------------------------------------------------------------- mirror lists
static bool walk(u64 page, unsigned menu, int depth, int& budget, std::map<std::string, u64>& found, bool& twice) {
    unsigned key; Head h; std::vector<unsigned char> v;
    if (depth > 12 || --budget < 0 || !ptr(page) || !peek((void*)page, &key, 4)) return false;
    for (auto& kv : g_lists) if (kv.second.menu == menu && kv.second.page == key) twice |= !found.insert({kv.first, page + 0x28}).second;
    if (!listAt(page + 0x18, 8, v, &h)) return false;
    for (unsigned i = 0; i < h.n; i++) if (!walk(*(u64*)&v[8 * i], menu, depth + 1, budget, found, twice)) return false;
    return true;
}

static bool has(const std::vector<unsigned char>& rows, unsigned id) {
    for (size_t i = 0; i + 24 <= rows.size(); i += 24) if (memcmp(&rows[i], &id, 4) == 0) return true;
    return false;
}
static void writeEntry(unsigned char* p, unsigned id) { memcpy(p, &id, 4); memcpy(p + 4, ROW_TAIL, 20); }

static bool publish(const List& L) {  // count and capacity in one write, after the entries
    MemoryBarrier();
    return put(L.header + 8, L.n | (L.n << 16), 4);
}

// Our list is in place and still has our styles. Another mod may have made it longer since: then it is copied again (rebuild).
static bool listStillOurs(const List& L) {
    Head h; return L.header && peek((void*)L.header, &h, sizeof h) && h.p == (u64)L.buf && h.n == L.n;
}

// Builds every list from the one in use, whatever is in it, plus our styles. Everything is ready before the first write.
static bool buildLists() {
    static const char* told = 0;
    auto once = [](const char* t) { if (told != t) { told = t; logf("shop catalog: %s, nothing written", t); } return false; };
    Head h, hp; std::vector<unsigned char> menus, v; std::map<std::string, u64> found; int budget = 65536; bool twice = false;
    if (!listAt(g_shop.root + 0x10, 40, menus, &h)) return once("not as expected");
    for (unsigned i = 0; i < h.n; i++) {
        unsigned id = *(unsigned*)&menus[40 * i]; bool ours = false; for (auto& kv : g_lists) ours |= kv.second.menu == id;
        if (!ours) continue;
        if (!listAt(h.p + 40ull * i + 8, 8, v, &hp)) return once("not as expected");
        for (unsigned j = 0; j < hp.n; j++) if (!walk(*(u64*)&v[8 * j], id, 1, budget, found, twice)) return once("not as expected");
    }
    if (twice || found.size() != g_lists.size()) return once("mirror lists not found");
    struct New { List* l; List n; unsigned before; const char* name; }; std::vector<New> todo;
    auto drop = [&](const char* t) { for (New& x : todo) VirtualFree(x.n.buf, 0, MEM_RELEASE); return once(t); };
    for (auto& kv : g_lists) {
        u64 at = found[kv.first]; std::vector<unsigned char> rows;
        if ((at & 7) || !listAt(at, 24, rows, &h) || !h.n || h.n > 4096 || !writable(at, 16)) return drop("a mirror list is not as expected");
        for (unsigned i = 0; i < h.n; i++) if (memcmp(&rows[24 * i + 4], ROW_TAIL, 20) != 0) return drop("a mirror list has unknown rows");
        List N = kv.second; N.header = at; N.n = h.n; N.cap = h.n;
        for (auto& s : g_styles) if (s.list == kv.first && !has(rows, s.id)) N.cap++;
        N.buf = (unsigned char*)VirtualAlloc(0, (size_t)N.cap * 24, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!N.buf) return drop("out of memory");
        memcpy(N.buf, rows.data(), rows.size());
        for (auto& s : g_styles) if (s.list == kv.first && s.owned && !has(rows, s.id)) writeEntry(N.buf + 24 * N.n++, s.id);
        todo.push_back({&kv.second, N, h.n, kv.first.c_str()});
    }
    u64 now = 0; if (!peek(g_game + R_SHOP, &now, 8) || now != g_shop.root) return drop("changed meanwhile");
    for (New& x : todo) {
        if (!put(x.n.header, (u64)x.n.buf, 8) || !publish(x.n)) { logf("header write error"); return false; }  // the first entries are identical: safe
        *x.l = x.n;  // the previous buffer, if any, is never freed: the game may still be reading it
        logf("%s: list of %u styles (%u already there), header %p", x.name, x.n.n, x.before, (void*)x.n.header);
    }
    told = 0;
    return true;
}

// ---------------------------------------------------------------- free at the mirror (idempotent)
// The style's salon cost gets the mirror's cost name and an amount of 0. A style that already has a mirror cost: only its amount.
static bool makeFree(Style& s) {
    Head h, hc; unsigned key = 0;
    auto bad = [&](const char* t) { if (!s.told) { s.told = true; logf("%08X: %s, not changed", s.id, t); } return false; };
    if (!peek((void*)(g_prices.root + 0x30), &h, sizeof h) || !ptr(h.p)) return bad("price catalog not as expected");
    unsigned lo = 0, hi = h.n;
    while (lo < hi) { unsigned m = (lo + hi) / 2; if (!peek((void*)(h.p + 40ull * m), &key, 4)) return bad("price catalog not readable"); if (key < s.id) lo = m + 1; else hi = m; }
    if (lo >= h.n || !peek((void*)(h.p + 40ull * lo), &key, 4) || key != s.id) return bad("no price in the catalog");
    u64 entry = h.p + 40ull * lo + 0x18; std::vector<unsigned char> costs, items;
    if (!listAt(entry, 48, costs, &h)) return bad("price not as expected");
    int at = -1;
    for (unsigned want : {MIRROR, SALON}) for (unsigned i = 0; i < h.n && at < 0; i++) if (*(unsigned*)&costs[48 * i] == want) at = (int)i;
    if (at < 0) return bad("no salon price");
    if (!listAt(h.p + 48ull * at + 0x10, 8, items, &hc)) return bad("price not as expected");
    unsigned amount = 0;
    for (unsigned i = 0; i < hc.n; i++) if (*(unsigned*)&items[8 * i] == CASH) { amount += *(unsigned*)&items[8 * i + 4]; *(unsigned*)&items[8 * i + 4] = 0; }
    if (amount || *(unsigned*)&costs[48 * at] == SALON) {
        // Other mods' styles can share this price record: the style gets a copy of its own, the shared one is left alone.
        // Never freed, like the lists: the game may still be reading it.
        if ((entry & 7) || !writable(entry, 8)) return bad("price could not be written");
        unsigned char* own = (unsigned char*)VirtualAlloc(0, costs.size() + items.size() + 8, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!own) return bad("out of memory");
        *(unsigned*)&costs[48 * at] = MIRROR; *(unsigned short*)&costs[48 * at + 0x1A] = hc.n;
        if (hc.n) *(u64*)&costs[48 * at + 0x10] = (u64)own + costs.size();
        memcpy(own, costs.data(), costs.size()); if (hc.n) memcpy(own + costs.size(), items.data(), items.size());
        if (!put(entry, (u64)own, 8)) { VirtualFree(own, 0, MEM_RELEASE); return bad("price could not be written"); }
        logf("%08X: price %u set to 0, mirror cost set", s.id, amount);
    }
    s.told = false;
    return true;
}

static bool g_built;
static bool addStyle(Style& s) {
    if (!g_built) return false;  // not yet: retried next round
    List& L = g_lists[s.list];
    std::vector<unsigned char> rows(L.buf, L.buf + 24ull * L.n);
    if (has(rows, s.id)) return true;
    if (L.n >= L.cap) { logf("list %s full", s.list.c_str()); return true; }
    writeEntry(L.buf + 24 * L.n++, s.id);
    if (!publish(L)) { logf("header write error"); return false; }
    logf("%s %08X added to %s (%u styles)", s.who.c_str(), s.id, s.list.c_str(), L.n);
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
    for (DWORD t0 = GetTickCount(), told = 0; !(g_game = findGame()); Sleep(2000))
        if (!told && GetTickCount() - t0 > 180000) { told = 1; logf("game code not recognised after 3 minutes (other game version?): mirror lists not changed"); }
    logf("game found at %p", g_game);
    FILETIME seen = {0, 0}; DWORD lastBuild = GetTickCount() - 5000; int freed = -1;
    for (;; Sleep(2000)) {
        // new purchases seen by the tracker
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(g_trackerPath.c_str(), GetFileExInfoStandard, &fa) && CompareFileTime(&fa.ftLastWriteTime, &seen) != 0) {
            bool pending = false;
            for (auto& t : readTracker())
                for (auto& s : g_styles)
                    if (!s.owned && s.who == t.first && s.id == t.second) { if (addStyle(s)) s.owned = true; else pending = true; }
            if (!pending) seen = fa.ftLastWriteTime;
        }
        // lists: built again when the game uses another catalog, or when it (or another mod) changed them
        if (g_shop.ready()) {
            bool ok = g_built; for (auto& kv : g_lists) ok = ok && listStillOurs(kv.second);
            if (!ok && GetTickCount() - lastBuild >= 5000) {
                if (g_built) logf("mirror lists reset, rebuilding");
                lastBuild = GetTickCount(); g_built = buildLists();
            }
        } else g_built = false;
        // mirror cost + price 0 for the Magazine styles and the styles already tracked
        if (g_prices.ready()) {
            int n = 0; for (auto& s : g_styles) if (s.owned) n += makeFree(s);
            if (n != freed) { freed = n; logf("%d styles free at the mirror", n); }
        }
    }
}

// ---------------------------------------------------------------- "hair too short" rule (shared script)
namespace hairrule {
static const int N = sizeof g_sites / sizeof g_sites[0];
static const unsigned char PATCH[4] = {0x1e,0x0f,0x3c,0xad};
static const ULONG_PTR CODE = 0x182;  // script file offset of the code section

static const ULONG_PTR SPAN = CODE + 0x9bbfb4 + 4;  // bytes from the base to the last one checked (last of g_sites)

// 0 = not this script; 1 = original; 2 = patched; 3 = mixed
static int state(unsigned char* base) {
    int o = 0, c = 0;
    for (int s = 0; s < N; s++) {
        unsigned char x[28];
        if (!peek(base + CODE + g_sites[s].code - 24, x, 28) || memcmp(x, g_sites[s].before, 24) != 0) return 0;
        if (memcmp(x + 24, g_sites[s].orig, 4) == 0) o++; else if (memcmp(x + 24, PATCH, 4) == 0) c++; else return 0;
    }
    return o == N ? 1 : c == N ? 2 : 3;
}

static void patch(unsigned char* b, DWORD t0) {
    __try { for (int s = 0; s < N; s++) memcpy(b + CODE + g_sites[s].code, PATCH, 4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("hair rule: write error"); return; }
    logf("hair rule: script patched at %p, %lu ms after plugin load: %s", b, GetTickCount() - t0, state(b) == 2 ? "OK" : "UNEXPECTED");
}

// Goes through the whole memory once. A place is only looked at when everything from it to the last byte we check is
// committed, readable and not a guard page (a script can span several neighbouring regions). Reading past the end of a
// region is what 1.0.0 did wrong: access violations, and it used up the stack guard pages of other threads.
struct Found { unsigned char *original, *other; int originals, others; };
static Found search() {
    Found r = {}; MEMORY_BASIC_INFORMATION m; const ULONG_PTR step = 0x100000; const DWORD readable =
        PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READ | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
    ULONG_PTR a = 0, end = 0, next = 0; unsigned regions = 0;  // [.., end) = readable run so far, next = next place in it
    while (VirtualQuery((void*)a, &m, sizeof m) == sizeof m) {
        ULONG_PTR b = (ULONG_PTR)m.BaseAddress, e = b + m.RegionSize;
        if (e <= a) break;
        if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE && (m.Protect & readable) && !(m.Protect & PAGE_GUARD)) {
            if (b != end) next = (b + step - 1) & ~(step - 1);  // a new run starts here
            end = e;
            for (; next + SPAN <= end; next += step) {
                int x = state((unsigned char*)next);
                if (x == 1) { r.originals++; r.original = (unsigned char*)next; }
                else if (x) { r.others++; r.other = (unsigned char*)next; }
            }
        }
        a = e;
        if (++regions % 4096 == 0) Sleep(1);  // let the game's own memory calls through
    }
    return r;
}

// Watches a few known places (cheap) and searches the whole memory only when needed:
//  - script not found: every 5 s, then every 30 s after 5 minutes;
//  - script found: once a minute, in case the game loads a new copy elsewhere while the old one stays in memory.
// Writing WHILE the game loads the script crashes it, so a copy must stay original for 5 s before it is patched.
struct Place { unsigned char* at; int st; DWORD since; bool told; };
static DWORD WINAPI thread(LPVOID) {
    const DWORD t0 = GetTickCount();
    Place p[8] = {{(unsigned char*)0x230A000000ULL}};  // where the script usually loads
    int n = 1; DWORD lastSearch = t0 - 5000, lostAt = t0; bool present = false, ever = false, told = false;
    for (;;) {
        DWORD now = GetTickCount(); bool here = false, waiting = false;
        for (int i = 0; i < n; i++) {
            int st = state(p[i].at);
            if (st != p[i].st) {
                p[i].st = st; p[i].since = now; p[i].told = false;
                if (st == 1) logf("hair rule: original script found at %p, patching in 5 s", p[i].at);
            } else if (st == 1 && now - p[i].since >= 5000) {
                patch(p[i].at, t0); p[i].st = state(p[i].at); p[i].since = now;
            } else if (st == 3 && !p[i].told && now - p[i].since >= 10000) {
                p[i].told = true; logf("hair rule: script at %p is partly changed (another mod?): not touching it", p[i].at);
            }
            if (p[i].st) here = true;
            if (p[i].st == 1) waiting = true;
        }
        if (present && !here) lostAt = now;
        present = here; if (here) ever = true;
        DWORD every = present ? 60000 : now - lostAt < 300000 ? 5000 : 30000;
        if (!waiting && now - lastSearch >= every) {
            Found f = search(); lastSearch = GetTickCount();
            // more than one original copy: cannot tell which one the game uses, so wait for the next search
            unsigned char* a = f.originals == 1 ? f.original : !present && !f.originals && f.others == 1 ? f.other : 0;
            for (int i = 0; i < n; i++) if (p[i].at == a) a = 0;  // already watched
            if (a) {
                int i = n; if (n < 8) n++; else for (i = 1; i < 7 && p[i].st; i++) {}  // full: reuse a place left empty
                p[i] = {a};
                continue;
            }
        }
        if (!ever && !told && now - t0 > 180000) { told = true; logf("hair rule: script not found after 3 minutes (not in a save yet, or other game version)"); }
        Sleep(waiting ? 20 : 250);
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
        logf("Mirror Styles 1.0.2 loaded");
        CloseHandle(CreateThread(0, 0, catalogThread, 0, 0, 0));
        CloseHandle(CreateThread(0, 0, hairrule::thread, 0, 0, 0));
    }
    return TRUE;
}
