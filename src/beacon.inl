// ---------- beacons (0.9) ----------
// A Last of Us style guide to the objective: a route over the stage's nav mesh, beacons along it every few
// metres, a ping that comes from the next beacon's direction, and a button to turn to it.
//
// Where everything comes from (no game code is changed):
// - Stage: the stage archive the game opens, Image\Archive\sNNN.arc, seen by a hook on KernelBase's
//   CreateFileW/CreateFileA (Windows' code, not the game's).
// - Objectives: src\stage_goals.inc, every stage's rGoalPos (analysis\goals.ps1). Each goal has a
//   position, a marker type (0 = where to go), a story flag and a story progress range.
// - Player: the sPlayer singleton, found by scanning the game's data sections for a pointer to an object
//   of that class; inside it, the first uPl0* object (Chris or Sheva). uCoord fields: mPos at +30h,
//   mQuat at +40h (property registrations at 00489A57 and 00489B2B).
// - Story progress: unknown yet. Candidates (dwords of sScenario and sBioMain inside the stage's goal
//   ranges) are logged as PROGRESS lines; until one is confirmed, goals are taken in order: the next
//   destination goal (marker 0) the player hasn't stood at yet.
// - Nav mesh: the rNavigationMesh (4EF19843) in the stage archive. RE5's is version 2: "NAV\0", u32 2,
//   u32 0, u32 vertices, u32 cells, u32 1, vertices as f32 x y z (cm), then per cell u32 index, u32, u32,
//   u32 corners, u32 vertex[corners], u32 links, per link u32 cell, u32 0, u32 edge, f32 metres.
// - Sound: DirectSound, tones made here. Turning: right stick X fed through a hook on xinput1_3.dll's
//   XInputGetState (Windows' DLL).
namespace beacon {
#include "stage_steps.inc"
#include "stage_keys.inc"
#include "stage_objects.inc"
static bool HasAny(const std::string& lowText, const char* list) {
    if (!list || !*list) return false;
    std::string s = list;
    for (size_t a = 0; a <= s.size();) {
        size_t b = s.find('|', a); if (b == std::string::npos) b = s.size();
        std::string w = s.substr(a, b - a);
        if (!w.empty() && lowText.find(w) != std::string::npos) return true;
        a = b + 1;
    }
    return false;
}

struct V3 { float x, y, z; };
static float FlatDist(const V3& a, const V3& b) { float x = a.x - b.x, z = a.z - b.z; return sqrtf(x * x + z * z); }
static std::string P(const V3& v) { char b[64]; sprintf_s(b, "(%.0f %.0f %.0f)", v.x, v.y, v.z); return b; }

// ---- archives: raw deflate (from RE6 Access) ----
struct Inflater {
    const BYTE* src = nullptr; size_t len = 0, pos = 0; unsigned buf = 0; int cnt = 0; std::vector<BYTE>* out = nullptr; bool err = false;
    struct Huff { short count[16]; short sym[320]; };
    unsigned Bits(int n) {
        while (cnt < n) { if (pos >= len) { err = true; return 0; } buf |= (unsigned)src[pos++] << cnt; cnt += 8; }
        unsigned v = buf & ((1u << n) - 1); buf >>= n; cnt -= n; return v;
    }
    static void Build(Huff& h, const BYTE* lens, int n) {
        short offs[16]; memset(h.count, 0, sizeof h.count);
        for (int i = 0; i < n; i++) h.count[lens[i]]++;
        h.count[0] = 0; offs[1] = 0;
        for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + h.count[l];
        for (int i = 0; i < n; i++) if (lens[i]) h.sym[offs[lens[i]]++] = (short)i;
    }
    int Decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= (int)Bits(1); if (err) return -1;
            int c = h.count[l];
            if (code - c < first) return h.sym[index + (code - first)];
            index += c; first += c; first <<= 1; code <<= 1;
        }
        err = true; return -1;
    }
    bool Codes(const Huff& lit, const Huff& dist) {
        static const short lb[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
        static const BYTE le[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
        static const short db[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
        static const BYTE de[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
        for (;;) {
            int s = Decode(lit); if (s < 0) return false;
            if (s < 256) out->push_back((BYTE)s);
            else if (s == 256) return true;
            else {
                s -= 257; if (s >= 29) return false;
                int L = lb[s] + (int)Bits(le[s]);
                int d = Decode(dist); if (d < 0 || d >= 30) return false;
                size_t D = db[d] + Bits(de[d]); if (err || D > out->size()) return false;
                size_t from = out->size() - D;
                for (int i = 0; i < L; i++) out->push_back((*out)[from + i]);
            }
        }
    }
    bool Run() {
        for (;;) {
            unsigned last = Bits(1), type = Bits(2); if (err) return false;
            if (type == 0) {
                buf = 0; cnt = 0;
                if (pos + 4 > len) return false;
                unsigned n = src[pos] | (src[pos + 1] << 8); pos += 4;
                if (pos + n > len) return false;
                out->insert(out->end(), src + pos, src + pos + n); pos += n;
            } else if (type == 1) {
                BYTE l[320]; int i = 0;
                for (; i < 144; i++) l[i] = 8; for (; i < 256; i++) l[i] = 9; for (; i < 280; i++) l[i] = 7; for (; i < 288; i++) l[i] = 8;
                Huff lit, dist; Build(lit, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                Build(dist, l, 30);
                if (!Codes(lit, dist)) return false;
            } else if (type == 2) {
                int nlen = (int)Bits(5) + 257, ndist = (int)Bits(5) + 1, ncode = (int)Bits(4) + 4;
                if (err || nlen > 286 || ndist > 30) return false;
                static const BYTE ord[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
                BYTE lens[320] = {};
                for (int i = 0; i < ncode; i++) lens[ord[i]] = (BYTE)Bits(3);
                Huff lc; Build(lc, lens, 19);
                int idx = 0;
                while (idx < nlen + ndist) {
                    int s = Decode(lc); if (s < 0) return false;
                    if (s < 16) { lens[idx++] = (BYTE)s; continue; }
                    int rep; BYTE v = 0;
                    if (s == 16) { if (!idx) return false; v = lens[idx - 1]; rep = 3 + (int)Bits(2); }
                    else if (s == 17) rep = 3 + (int)Bits(3);
                    else rep = 11 + (int)Bits(7);
                    if (err || idx + rep > nlen + ndist) return false;
                    while (rep--) lens[idx++] = v;
                }
                Huff lit, dist; Build(lit, lens, nlen); Build(dist, lens + nlen, ndist);
                if (!Codes(lit, dist)) return false;
            } else return false;
            if (last) return true;
        }
    }
};
static bool Unpack(const BYTE* src, size_t len, size_t size, std::vector<BYTE>& out) {
    out.clear(); out.reserve(size);
    if (len >= 2 && (src[0] & 0x0F) == 8 && ((src[0] << 8) | src[1]) % 31 == 0) { Inflater f; f.src = src + 2; f.len = len - 2; f.out = &out; return f.Run(); }
    out.assign(src, src + len); return true;
}
static thread_local bool ownOpen = false; // our own archive reads don't count as the game loading a stage
static bool ReadArcEntry(const std::wstring& path, DWORD type, std::vector<BYTE>& out, std::string& name) {
    ownOpen = true;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    ownOpen = false;
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = false; DWORD got = 0; BYTE head[8];
    if (ReadFile(f, head, 8, &got, nullptr) && got == 8 && !memcmp(head, "ARC", 3)) {
        int count = *(WORD*)(head + 6);
        std::vector<BYTE> table(count * 0x50);
        if (ReadFile(f, table.data(), (DWORD)table.size(), &got, nullptr) && got == table.size()) {
            for (int i = 0; i < count && !ok; i++) {
                const BYTE* e = &table[i * 0x50];
                if (*(DWORD*)(e + 64) != type) continue;
                DWORD packed = *(DWORD*)(e + 68), size = *(DWORD*)(e + 72) & 0x00FFFFFF, at = *(DWORD*)(e + 76);
                if (packed > 64u << 20 || size > 64u << 20) continue;
                std::vector<BYTE> raw(packed);
                SetFilePointer(f, (LONG)at, nullptr, FILE_BEGIN);
                if (!ReadFile(f, raw.data(), packed, &got, nullptr) || got != packed) continue;
                char n[65]; memcpy(n, e, 64); n[64] = 0; name = n;
                ok = Unpack(raw.data(), raw.size(), size, out);
            }
        }
    }
    CloseHandle(f);
    return ok;
}

// ---- nav mesh ----
struct Cell { int v0, nv, l0, nl; V3 c; };
struct NLink { int to, edge; float cost; };
// 0.13: steep[c] marks wall cells. RE5's enemies climb walls and hop ledges, so the mesh joins the floor to
// rooftops through cells standing almost upright (s102: 0 -> 144 -> 287 cm in a few centimetres). The
// player can't walk those, so routes leave them out.
// 0.18: blocked[c] marks cells found shut in play (a door that clangs and never opens): routes go round them
// while they're marked.
// 0.18: bridges are the stage's ladders and dives (src\stage_objects.inc), joining mesh cells the AI's links
// don't: the foot of a ladder to its top, a window dive to the floor beyond. kind: 0 ladder, 1 dive.
struct Bridge { int from, to; V3 a, b; int kind; float cost; };
struct Mesh { int stage = -1; std::vector<V3> verts; std::vector<int> pv; std::vector<Cell> cells; std::vector<NLink> links; std::vector<char> steep, blocked;
              std::vector<Bridge> bridges; std::vector<std::vector<int>> bridgesFrom; };
static bool ParseNav(const std::vector<BYTE>& b, Mesh& m) {
    if (b.size() < 0x18 || memcmp(b.data(), "NAV", 3) != 0) return false;
    DWORD nv = *(const DWORD*)&b[0x0C], nc = *(const DWORD*)&b[0x10];
    size_t p = 0x18;
    if (nv > 200000 || nc > 400000 || p + (size_t)nv * 12 > b.size()) return false;
    m.verts.resize(nv);
    for (DWORD i = 0; i < nv; i++, p += 12) memcpy(&m.verts[i], &b[p], 12);
    auto u32 = [&](DWORD& v) { if (p + 4 > b.size()) return false; v = *(const DWORD*)&b[p]; p += 4; return true; };
    for (DWORD i = 0; i < nc; i++) {
        DWORD idx, a, c, n; if (!u32(idx) || !u32(a) || !u32(c) || !u32(n) || n < 3 || n > 16) return false;
        Cell cell{ (int)m.pv.size(), (int)n, 0, 0, {} };
        V3 sum{};
        for (DWORD k = 0; k < n; k++) { DWORD v; if (!u32(v) || v >= nv) return false; m.pv.push_back((int)v); sum.x += m.verts[v].x; sum.y += m.verts[v].y; sum.z += m.verts[v].z; }
        cell.c = { sum.x / n, sum.y / n, sum.z / n };
        DWORD nl; if (!u32(nl) || nl > 64) return false;
        cell.l0 = (int)m.links.size(); cell.nl = (int)nl;
        for (DWORD k = 0; k < nl; k++) {
            DWORD to, z, edge, cost; if (!u32(to) || !u32(z) || !u32(edge) || !u32(cost)) return false;
            float f; memcpy(&f, &cost, 4);
            m.links.push_back({ (int)to, (int)edge, f });
        }
        m.cells.push_back(cell);
    }
    for (auto& l : m.links) if (l.to < 0 || l.to >= (int)nc) l.to = -1;
    // Each cell's slope from its normal (Newell's method): steeper than about 53 degrees is a wall.
    m.steep.assign(m.cells.size(), 0);
    for (size_t i = 0; i < m.cells.size(); i++) {
        const Cell& c = m.cells[i]; double nx = 0, ny = 0, nz = 0;
        for (int k = 0; k < c.nv; k++) {
            const V3& a = m.verts[m.pv[c.v0 + k]]; const V3& b = m.verts[m.pv[c.v0 + (k + 1) % c.nv]];
            nx += (a.y - b.y) * (a.z + b.z); ny += (a.z - b.z) * (a.x + b.x); nz += (a.x - b.x) * (a.y + b.y);
        }
        double len = sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-3 && fabs(ny) / len < 0.6) m.steep[i] = 1;
    }
    return true;
}
static float Cross(const V3& a, const V3& b, const V3& c) { return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x); }
static bool Inside(const Mesh& m, const Cell& c, const V3& p) {
    bool pos = false, neg = false;
    for (int k = 0; k < c.nv; k++) {
        const V3& a = m.verts[m.pv[c.v0 + k]]; const V3& b = m.verts[m.pv[c.v0 + (k + 1) % c.nv]];
        float s = Cross(a, b, p); if (s > 0) pos = true; else if (s < 0) neg = true;
    }
    return !(pos && neg);
}
// The cell under a point: one that contains it on the ground plan, nearest in height (within 3 m);
// otherwise the nearest cell centre within 6 m.
static int FindCell(const Mesh& m, const V3& p) {
    int best = -1; float bestDy = 300;
    for (size_t i = 0; i < m.cells.size(); i++) {
        const Cell& c = m.cells[i]; float dy = fabsf(c.c.y - p.y);
        if (!m.steep.empty() && m.steep[i]) continue; // never stand anyone on a wall
        if (dy < bestDy && Inside(m, c, p)) { best = (int)i; bestDy = dy; }
    }
    if (best >= 0) return best;
    float bestD = 2000; // goals often sit on a door or ledge just off the mesh
    for (size_t i = 0; i < m.cells.size(); i++) {
        if (!m.steep.empty() && m.steep[i]) continue;
        const Cell& c = m.cells[i]; float d = FlatDist(c.c, p) + fabsf(c.c.y - p.y) * 2;
        if (d < bestD) { bestD = d; best = (int)i; }
    }
    return best;
}
// 0.18: the stage's ladders and dives as bridges between cells. A ladder joins the cell at its foot to the
// nearest walkable cell at its top (foot + height, within 2.5 m across and 1.5 m in height), both ways. A dive
// joins the cell where it's pressed to the first walkable cell ahead of it (1.5 to 4 m along its facing,
// up to 3 m lower), one way. Returns how many were added.
static int NearCell(const Mesh& m, const V3& p, float maxFlat, float maxDy, int notCell = -1) {
    int best = -1; float bd = 1e30f;
    for (size_t i = 0; i < m.cells.size(); i++) {
        if ((int)i == notCell || (!m.steep.empty() && m.steep[i])) continue;
        const V3& c = m.cells[i].c; float f = FlatDist(c, p), dy = fabsf(c.y - p.y);
        if (f > maxFlat || dy > maxDy) continue;
        float d = f + dy * 2; if (d < bd) { bd = d; best = (int)i; }
    }
    return best;
}
static int BuildBridges(Mesh& m, int stage) {
    m.bridges.clear(); m.bridgesFrom.assign(m.cells.size(), {});
    auto add = [&](int a, int b, V3 pa, V3 pb, int kind, float cost) {
        if (a < 0 || b < 0 || a == b) return;
        m.bridgesFrom[a].push_back((int)m.bridges.size()); m.bridges.push_back({ a, b, pa, pb, kind, cost });
    };
    for (auto& o : kStageObjects) {
        if (o.stage != stage) continue;
        V3 p{ o.x, o.y, o.z };
        if (o.kind == 0 && o.h > 50) {
            V3 top{ o.x, o.y + o.h, o.z };
            int a = NearCell(m, p, 200, 120), b = NearCell(m, top, 250, 150, a);
            if (a >= 0 && b >= 0 && fabsf(m.cells[b].c.y - m.cells[a].c.y) > 100) {
                V3 landing = m.cells[b].c;
                add(a, b, p, landing, 0, o.h / 100 + 4); add(b, a, landing, p, 0, o.h / 100 + 4);
            }
        } else if (o.kind == 1) {
            int a = NearCell(m, p, 200, 150);
            V3 dir{ sinf(o.angle), 0, cosf(o.angle) };
            int b = -1;
            for (float d = 150; d <= 400 && b < 0; d += 50) {
                V3 q{ o.x + dir.x * d, o.y, o.z + dir.z * d };
                int c = NearCell(m, q, 120, 300, a);
                if (c >= 0 && m.cells[c].c.y <= o.y + 100) b = c;
            }
            if (a >= 0 && b >= 0) add(a, b, p, m.cells[b].c, 1, 3);
        }
    }
    return (int)m.bridges.size();
}
// A* over cells. When the goal's cell can't be reached (the mesh comes in pieces, joined in play by doors,
// ladders and jumps the AI doesn't walk), the path goes to the reached cell nearest the goal and *partial is set.
static std::vector<int> AStar(const Mesh& m, int from, int to, bool* partial = nullptr) {
    std::vector<float> g(m.cells.size(), 1e30f); std::vector<int> prev(m.cells.size(), -1);
    typedef std::pair<float, int> Q; std::priority_queue<Q, std::vector<Q>, std::greater<Q>> open;
    g[from] = 0; open.push({ 0.f, from });
    const V3& goal = m.cells[to].c;
    int nearest = from; float nearestD = FlatDist(m.cells[from].c, goal) + fabsf(m.cells[from].c.y - goal.y);
    if (partial) *partial = false;
    while (!open.empty()) {
        Q q = open.top(); open.pop(); int c = q.second;
        if (c == to) break;
        float h = FlatDist(m.cells[c].c, goal) / 100; if (q.first > g[c] + h + 0.01f) continue;
        float d = FlatDist(m.cells[c].c, goal) + fabsf(m.cells[c].c.y - goal.y);
        if (d < nearestD) { nearestD = d; nearest = c; }
        const Cell& cell = m.cells[c];
        for (int k = 0; k < cell.nl; k++) {
            const NLink& l = m.links[cell.l0 + k]; if (l.to < 0) continue;
            if (!m.blocked.empty() && m.blocked[l.to] && l.to != to) continue; // found shut in play
            float ng = g[c] + (l.cost > 0 ? l.cost : FlatDist(cell.c, m.cells[l.to].c) / 100);
            // A wall cell costs as much as 60 m of walking: a way round is taken when there is one; when there
            // isn't (a ladder, a ledge with a Climb or Jump prompt) the route still goes there.
            if (!m.steep.empty() && m.steep[l.to] && !m.steep[c]) ng += 60;
            if (ng < g[l.to]) { g[l.to] = ng; prev[l.to] = c; open.push({ ng + FlatDist(m.cells[l.to].c, goal) / 100, l.to }); }
        }
        if (c < (int)m.bridgesFrom.size())
            for (int bi : m.bridgesFrom[c]) {
                const Bridge& br = m.bridges[bi]; int t = br.to;
                if (!m.blocked.empty() && m.blocked[t] && t != to) continue;
                float ng = g[c] + br.cost;
                if (ng < g[t]) { g[t] = ng; prev[t] = c; open.push({ ng + FlatDist(m.cells[t].c, goal) / 100, t }); }
            }
    }
    std::vector<int> path;
    int end = to;
    if (g[to] >= 1e29f) { if (!partial || nearest == from) return path; *partial = true; end = nearest; }
    for (int c = end; c >= 0; c = prev[c]) path.push_back(c);
    std::reverse(path.begin(), path.end());
    return path;
}
// String pulling ("simple stupid funnel") through the shared edges, with corners pulled 40 cm off walls.
static std::vector<V3> Funnel(const Mesh& m, const std::vector<int>& cells, const V3& start, const V3& end) {
    struct Portal { V3 l, r; };
    std::vector<Portal> portals; portals.push_back({ start, start });
    for (size_t i = 0; i + 1 < cells.size(); i++) {
        const Cell& c = m.cells[cells[i]]; int e = -1;
        for (int k = 0; k < c.nl; k++) if (m.links[c.l0 + k].to == cells[i + 1]) { e = m.links[c.l0 + k].edge; break; }
        if (e < 0 && cells[i] < (int)m.bridgesFrom.size()) {
            // A bridge (ladder, dive): the path goes through its two ends.
            for (int bi : m.bridgesFrom[cells[i]]) if (m.bridges[bi].to == cells[i + 1]) {
                portals.push_back({ m.bridges[bi].a, m.bridges[bi].a }); portals.push_back({ m.bridges[bi].b, m.bridges[bi].b }); break;
            }
            continue;
        }
        if (e < 0 || e >= c.nv) continue;
        V3 a = m.verts[m.pv[c.v0 + e]], b = m.verts[m.pv[c.v0 + (e + 1) % c.nv]];
        // Pull both ends 40 cm toward each other, so corners keep off walls.
        float len = FlatDist(a, b), pull = len > 80 ? 40 / len : 0.5f;
        V3 a2{ a.x + (b.x - a.x) * pull, a.y + (b.y - a.y) * pull, a.z + (b.z - a.z) * pull };
        V3 b2{ b.x + (a.x - b.x) * pull, b.y + (a.y - b.y) * pull, b.z + (a.z - b.z) * pull };
        V3 mid{ (a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2 };
        // r is to the right of the way from the cell's centre to the edge (Cross < 0 with this Cross).
        if (Cross(c.c, mid, a2) < 0) portals.push_back({ b2, a2 }); else portals.push_back({ a2, b2 });
    }
    portals.push_back({ end, end });
    std::vector<V3> pts; pts.push_back(start);
    V3 apex = start, left = portals[0].l, right = portals[0].r; size_t ai = 0, li = 0, ri = 0;
    for (size_t i = 1; i < portals.size() && pts.size() < 512; i++) {
        const V3& l = portals[i].l; const V3& r = portals[i].r;
        if (Cross(apex, right, r) >= 0) {
            if ((apex.x == right.x && apex.z == right.z) || Cross(apex, left, r) < 0) { right = r; ri = i; }
            else { pts.push_back(left); apex = left; ai = li; left = right = apex; li = ri = ai; i = ai; continue; }
        }
        if (Cross(apex, left, l) <= 0) {
            if ((apex.x == left.x && apex.z == left.z) || Cross(apex, right, l) > 0) { left = l; li = i; }
            else { pts.push_back(right); apex = right; ai = ri; left = right = apex; li = ri = ai; i = ai; continue; }
        }
    }
    if (pts.empty() || FlatDist(pts.back(), end) > 1) pts.push_back(end);
    return pts;
}

// ---- game state ----
static std::atomic<int> stageFromFile{ -1 };
using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static CreateFileWFn realCreateFileW; static CreateFileAFn realCreateFileA;
template <class C> static void NoteFile(const C* name) {
    if (ownOpen || !name) return;
    // ...\Image\Archive\sNNN.arc
    int n = 0; while (name[n] && n < 1024) n++;
    if (n < 9) return;
    const C* e = name + n - 8; // "sNNN.arc"
    if ((e[0] == 's' || e[0] == 'S') && e[1] >= '0' && e[1] <= '9' && e[2] >= '0' && e[2] <= '9' && e[3] >= '0' && e[3] <= '9' &&
        e[4] == '.' && (e[5] | 32) == 'a' && (e[6] | 32) == 'r' && (e[7] | 32) == 'c' && (e[-1] == '\\' || e[-1] == '/')) {
        int s = (e[1] - '0') * 100 + (e[2] - '0') * 10 + (e[3] - '0');
        if (stageFromFile.exchange(s) != s) { char b[64]; wsprintfA(b, "STAGE file s%03d.arc opened", s); Log(b); }
    }
}
static HANDLE WINAPI CreateFileWHook(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t) { NoteFile(n); return realCreateFileW(n, a, s, sa, c, f, t); }
static HANDLE WINAPI CreateFileAHook(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t) { NoteFile(n); return realCreateFileA(n, a, s, sa, c, f, t); }
// Hot-patch a Windows function that starts "mov edi,edi; push ebp; mov ebp,esp" (8B FF 55 8B EC).
static void* HotPatch(void* target, void* hook) {
    static const BYTE pro[5] = { 0x8B, 0xFF, 0x55, 0x8B, 0xEC };
    BYTE* t = (BYTE*)target; if (!t) return nullptr;
    BYTE* tr = (BYTE*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE); if (!tr) return nullptr;
    if (!memcmp(t, pro, 5)) { memcpy(tr, t, 5); tr[5] = 0xE9; *(DWORD*)(tr + 6) = (DWORD)(t + 5) - (DWORD)(tr + 10); }
    // Already hooked by someone else (Steam's overlay hooks XInputGetState): chain to their jump's target.
    else if (t[0] == 0xE9) { DWORD dest = (DWORD)(t + 5) + *(DWORD*)(t + 1); tr[0] = 0xE9; *(DWORD*)(tr + 1) = dest - (DWORD)(tr + 5); }
    else { VirtualFree(tr, 0, MEM_RELEASE); return nullptr; }
    DWORD old; VirtualProtect(t, 5, PAGE_EXECUTE_READWRITE, &old);
    t[0] = 0xE9; *(DWORD*)(t + 1) = (DWORD)hook - (DWORD)(t + 5);
    VirtualProtect(t, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), t, 5);
    return tr;
}
static std::string FirstBytes(void* p) { BYTE b[6]{}; SafeCopy(b, p, 6); char s[32]; wsprintfA(s, "%02X %02X %02X %02X %02X %02X", b[0], b[1], b[2], b[3], b[4], b[5]); return s; }

// Singletons: a global slot in the game's writable sections that points to an object of the class.
static DWORD FindSingletonSlot(const char* cls) {
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr);
    auto nt = (IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_WRITE) || (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        DWORD start = (DWORD)base + sec[i].VirtualAddress, size = sec[i].Misc.VirtualSize;
        std::vector<DWORD> buf(size / 4);
        if (!SafeCopy(buf.data(), (void*)start, buf.size() * 4)) continue;
        for (size_t k = 0; k < buf.size(); k++) {
            DWORD p = buf[k]; if (p < 0x01D30000 || p >= 0x7FFF0000 || (p & 3)) continue;
            DWORD vt = 0; if (!SafeRead((void*)p, &vt, 4) || vt < 0x00F4A000 || vt >= 0x010CA000) continue;
            const char* n = RuntimeClass(vt, nullptr);
            if (n && !strcmp(n, cls)) return start + (DWORD)k * 4;
        }
    }
    return 0;
}
static DWORD ReadPtr(DWORD a) { DWORD v = 0; SafeRead((void*)a, &v, 4); return v; }
static bool ClassIs(DWORD obj, const char* prefix) {
    DWORD vt = ReadPtr(obj); if (vt < 0x00F4A000 || vt >= 0x010CA000) return false;
    const char* n = RuntimeClass(vt, nullptr); return n && !strncmp(n, prefix, strlen(prefix));
}

// ---- sound ----
struct Sound {
    IDirectSound8* ds = nullptr;
    IDirectSoundBuffer* ping = nullptr, * chime = nullptr, * goal = nullptr, * edge = nullptr;
    IDirectSoundBuffer* pool[8]{}; int next = 0;
    IDirectSoundBuffer* Make(const std::vector<short>& pcm) {
        WAVEFORMATEX wf{ WAVE_FORMAT_PCM, 1, 44100, 88200, 2, 16, 0 };
        DSBUFFERDESC d{ sizeof d, DSBCAPS_CTRLPAN | DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLFREQUENCY | DSBCAPS_GLOBALFOCUS, (DWORD)pcm.size() * 2, 0, &wf };
        IDirectSoundBuffer* b = nullptr;
        if (FAILED(ds->CreateSoundBuffer(&d, &b, nullptr))) return nullptr;
        void* p1; DWORD n1; void* p2; DWORD n2;
        if (SUCCEEDED(b->Lock(0, d.dwBufferBytes, &p1, &n1, &p2, &n2, 0))) { memcpy(p1, pcm.data(), n1); b->Unlock(p1, n1, p2, n2); }
        return b;
    }
    static void Tone(std::vector<short>& out, float hz, float ms, float amp) {
        int n = (int)(44100 * ms / 1000);
        for (int i = 0; i < n; i++) {
            float t = i / 44100.f, env = fminf(1.f, i / 200.f) * expf(-t * 1000 / ms * 3);
            out.push_back((short)(sinf(6.2831853f * hz * t) * env * amp * 32767));
        }
    }
    bool Init() {
        HMODULE m = LoadLibraryW(L"dsound.dll");
        auto create = m ? (HRESULT(WINAPI*)(LPCGUID, IDirectSound8**, LPUNKNOWN))GetProcAddress(m, "DirectSoundCreate8") : nullptr;
        if (!create || FAILED(create(nullptr, &ds, nullptr))) return false;
        HWND w = FindWindowW(L"MTFramework", nullptr); if (!w) w = GetDesktopWindow();
        ds->SetCooperativeLevel(w, DSSCL_PRIORITY);
        std::vector<short> a; Tone(a, 1050, 90, 0.6f); ping = Make(a);
        std::vector<short> b; Tone(b, 880, 70, 0.5f); Tone(b, 1320, 110, 0.5f); chime = Make(b);
        std::vector<short> c; Tone(c, 660, 90, 0.5f); Tone(c, 880, 90, 0.5f); Tone(c, 1320, 220, 0.5f); goal = Make(c);
        std::vector<short> e; Tone(e, 300, 160, 0.5f); edge = Make(e);
        return ping && chime && goal;
    }
    // pan -1 (left) .. 1 (right); volume 0..1; pitch factor.
    void Play(IDirectSoundBuffer* src, float pan, float vol, float pitch) {
        if (!ds || !src) return;
        IDirectSoundBuffer*& b = pool[next]; next = (next + 1) % 8;
        if (b) { b->Stop(); b->Release(); b = nullptr; }
        if (FAILED(ds->DuplicateSoundBuffer(src, &b)) || !b) return;
        b->SetPan((LONG)(fmaxf(-1, fminf(1, pan)) * 6000));
        b->SetVolume(vol <= 0.01f ? -6000 : (LONG)(2000 * log10f(vol)));
        b->SetFrequency((DWORD)(44100 * pitch));
        b->SetCurrentPosition(0); b->Play(0, 0, 0);
    }
};

// ---- turning: XInput hook ----
struct XPad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
struct XState { DWORD packet; XPad pad; };
using XGetFn = DWORD(WINAPI*)(DWORD, XState*);
static XGetFn realXGet;
static std::atomic<int> injectRX{ 0 }, injectLX{ 0 }; // what to put on the sticks while turning
static DWORD WINAPI XGetHook(DWORD i, XState* s) {
    DWORD r = realXGet(i, s);
    if (r == 0 && s && i == 0 && GetCurrentThreadId() != gInputThread) {
        int rx = injectRX, lx = injectLX;
        if (rx && abs(s->pad.rx) < 8000) s->pad.rx = (SHORT)rx;
        if (lx && abs(s->pad.lx) < 8000) s->pad.lx = (SHORT)lx;
    }
    return r;
}

// ---- the guide ----
#include "stage_goals.inc"
static float Wrap(float a) { while (a > 3.14159265f) a -= 6.2831853f; while (a < -3.14159265f) a += 6.2831853f; return a; }
static std::string Direction(float rel, bool flip) {
    float d = rel * 57.29578f; if (flip) d = -d;
    // rel > 0: toward +X of the player's forward; in MT's right-handed space that's the player's left.
    const char* side = d > 0 ? "left" : "right"; float a = fabsf(d);
    if (a < 20) return "ahead"; if (a < 70) return std::string("ahead ") + side; if (a < 110) return side;
    if (a < 160) return std::string("behind ") + side; return "behind";
}
// Area names by stage number (analysis\objectives-research.md: the community area IDs are the sNNN numbers).
static const char* AreaName(int s) {
    switch (s) {
    case 100: return "Civilian Checkpoint"; case 115: return "Back Alley"; case 116: return "Back Alley"; case 114: return "Public Assembly";
    case 102: return "Urban District"; case 117: return "Abandoned Building"; case 103: return "Furnace Facility";
    case 118: return "Storage Facility"; case 104: return "The Bridge"; case 113: return "The Port"; case 105: return "Shanty Town"; case 106: return "Train Yard";
    case 119: return "Train Station"; case 107: return "The Mines"; case 108: return "Mining Area"; case 109: return "Savanna"; case 111: return "Savanna, Ndesu";
    case 200: return "Marshlands"; case 202: return "Village"; case 201: return "Execution Ground"; case 207: return "Oil Field, Refinery";
    case 203: return "Oil Field, Control Facility"; case 209: return "Oil Field, Dock"; case 204: return "Oil Field, Drilling Facilities"; case 205: return "Patrol Boat";
    case 313: return "Caves"; case 300: return "Ancient Village"; case 301: return "Labyrinth"; case 302: return "Worship Area"; case 303: return "Pyramid";
    case 312: return "Underground Garden"; case 305: return "Progenitor Virus House"; case 304: return "Experimental Facility"; case 310: return "Power Station";
    case 316: return "Experimental Facility Passage"; case 307: return "Missile Area, 1st Floor"; case 308: return "Uroboros Research Facility";
    case 314: return "Missile Area, 2nd Floor"; case 315: return "Moving Platform"; case 311: return "Monarch Room Entrance"; case 309: return "Monarch Room";
    case 500: return "Ship Deck"; case 501: return "Ship Hold"; case 503: return "Main Deck"; case 504: return "Bridge"; case 511: return "Bridge Deck";
    case 512: return "Bridge"; case 505: return "Engine Room"; case 506: return "Hangar"; case 508: return "Volcano";
    case 700: return "Mansion"; case 701: return "Prison"; case 705: return "Underground"; case 706: return "Wesker"; case 702: case 703: case 704: return "Desperate Escape";
    }
    return nullptr;
}
static std::string Meters(float cm) { int m = (int)(cm / 100 + 0.5f); return m <= 1 ? "1 meter" : std::to_string(m) + " meters"; }

// ---- enemies (0.11) ----
// Enemies are uEm* objects (uEm0d, uEm10 ... the Majini, dogs, bosses). They're found from the sEnemy
// singleton: pointers in its first 16 KB, directly or one array deep. Story characters share the prefix
// (uEm88Josh, uEm95Kirk, uEm97Butcher...) and are left out by name, as are model parts and dummies.
struct Enemy { DWORD obj; V3 pos; const char* name; };
static bool EnemyClass(DWORD obj, const char** out) {
    DWORD vt = ReadPtr(obj); if (vt < 0x00F4A000 || vt >= 0x010CA000) return false;
    const char* n = RuntimeClass(vt, nullptr); if (!n || strncmp(n, "uEm", 3) != 0) return false;
    static const char* skip[] = { "Excella", "Josh", "Spencer", "Dechant", "Dave", "Marchant", "Wife", "Kirk", "Butcher", "Dummy", "Parts", "Animal" };
    for (auto s : skip) if (strstr(n, s)) return false;
    *out = n; return true;
}
static std::vector<Enemy> FindEnemies(DWORD sEnemy) {
    std::vector<Enemy> out; std::vector<DWORD> seen;
    std::vector<DWORD> m(0x1000); if (!sEnemy || !SafeCopy(m.data(), (void*)sEnemy, m.size() * 4)) return out;
    auto add = [&](DWORD p) {
        const char* n; if (std::find(seen.begin(), seen.end(), p) != seen.end() || !EnemyClass(p, &n)) return;
        seen.push_back(p); Enemy e{ p, {}, n }; if (SafeRead((void*)(p + 0x30), &e.pos, 12)) out.push_back(e);
    };
    for (DWORD p : m) {
        if (p < 0x01D30000 || p >= 0x7FFF0000 || (p & 3)) continue;
        const char* n; if (EnemyClass(p, &n)) { add(p); continue; }
        DWORD arr[64]; if (!SafeCopy(arr, (void*)p, sizeof arr)) continue;
        for (DWORD q : arr) if (q >= 0x01D30000 && q < 0x7FFF0000 && !(q & 3)) add(q);
    }
    return out;
}

// ---- keys lying in the world (0.16) ----
// A key that's still lying in the level is a live object of its item class (uIt0509 for the Old Building Key):
// its vtable first, its position at +30h. Picked up, the object is gone; a checkpoint restart puts it back. So
// whether a key still has to be fetched is read from the game, not guessed from texts.
// KeyVtables: one pass over the game's image. Every vtable's slot +10h is getDTI ("mov eax, DTI; ret"), and a
// DTI has the class name at +4. Vtables of classes named uIt05xx (the key items) are kept, by item ID.
static std::unordered_map<int, DWORD> keyVtables; // item ID (500h-5FFh) -> vtable
// img: a copy of the image that loads at lo, size bytes (the running game's, or analysis\re5-unpacked.exe offline).
static void KeyVtablesFrom(const std::vector<BYTE>& img, DWORD lo, DWORD size) {
    // Every address is checked as an offset into the copy (no "addr + n > hi", which wraps near 4 GB: the
    // first 0.16 crashed here).
    auto inImg = [&](DWORD a, DWORD n) { return a >= lo && a - lo < size && size - (a - lo) >= n; };
    for (DWORD o = 0x1000; o + 4 <= size; o += 4) {
        DWORD fn = *(DWORD*)&img[o];
        if (fn - lo < 0x1000 || !inImg(fn, 6)) continue;
        const BYTE* c = &img[fn - lo];
        if (c[0] != 0xB8 || c[5] != 0xC3) continue;
        DWORD dti = *(const DWORD*)(c + 1);
        if (!inImg(dti, 8)) continue;
        DWORD namePtr = *(const DWORD*)&img[dti - lo + 4];
        if (!inImg(namePtr, 8)) continue;
        const char* n = (const char*)&img[namePtr - lo];
        if (strncmp(n, "uIt05", 5) != 0 || !isxdigit((unsigned char)n[5]) || !isxdigit((unsigned char)n[6]) || n[7]) continue;
        int id = (int)strtol(n + 3, nullptr, 16);
        DWORD vt = lo + o - 0x10;
        if (!keyVtables.count(id)) keyVtables[id] = vt;
    }
    Log("KEY classes: " + std::to_string(keyVtables.size()) + " key item vtables found");
}
static void KeyVtables() {
    static bool done = false; if (done) return; done = true;
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr);
    auto nt = (IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    DWORD size = nt->OptionalHeader.SizeOfImage;
    std::vector<BYTE> img(size, 0);
    for (DWORD off = 0; off < size; off += 0x1000) SafeCopy(&img[off], base + off, 0x1000);
    KeyVtablesFrom(img, (DWORD)base, size);
}
// 0.17: what's in hand. Each character (uPl00ChrisNormal, uPl01ShebaNormal: sPlayer +24h, +28h) carries its
// items as a list of 30h-byte slots from +21A0h: +4 the slot's class marker (01042778h on this build), +8 the
// item ID, +0Ch the count (read in play: Chris 201h x20, 102h x10, 305h x1; Sheva 201h x30, 102h x10, 106h x3).
// The 0.16 test (is the key's object still in the world?) was wrong: a picked-up key's object stays. So a key
// is held when either character's list has it.
static std::vector<int> HeldItems(DWORD sPlayer) {
    std::vector<int> ids;
    if (!sPlayer) return ids;
    DWORD slots[0x40]{}; if (!SafeCopy(slots, (void*)sPlayer, sizeof slots)) return ids;
    std::vector<DWORD> seen;
    for (DWORD p : slots) {
        if (p < 0x01D30000 || (p & 3) || std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
        DWORD vt = 0; if (!SafeRead((void*)p, &vt, 4)) continue;
        const char* n = RuntimeClass(vt, nullptr); if (!n || strncmp(n, "uPl", 3) != 0) continue;
        seen.push_back(p);
        DWORD inv[0x600 / 4]{}; if (!SafeCopy(inv, (void*)(p + 0x2100), sizeof inv)) continue;
        // The marker is taken from the first slot (+21A4h), so another build's class address still works.
        DWORD marker = inv[(0x21A4 - 0x2100) / 4];
        if (marker < 0x00F4A000 || marker >= 0x01D30000) continue;
        for (int k = 1; k + 2 < (int)(sizeof inv / 4); k++)
            if (inv[k] == marker && inv[k + 1] > 0 && inv[k + 1] < 0x1000 && inv[k + 2] > 0 && inv[k + 2] < 10000) ids.push_back((int)inv[k + 1]);
    }
    return ids;
}
struct KeyObj { DWORD obj; int id; V3 pos; };
// Every live key object: committed private read-write memory, read in 64 KB pieces. About a second for the
// whole game, so it's done only when needed (a new stage, a locked door, back from a restart, a minute on).
static std::vector<KeyObj> ScanKeyObjects() {
    std::vector<KeyObj> out;
    if (keyVtables.empty()) return out;
    std::unordered_map<DWORD, int> byVt; for (auto& k : keyVtables) byVt[k.second] = k.first;
    static std::vector<DWORD> buf(0x4000);
    for (DWORD a = 0x10000; a < 0xFFFE0000;) {
        MEMORY_BASIC_INFORMATION mi{}; if (!VirtualQuery((void*)a, &mi, sizeof mi)) break;
        DWORD rb = (DWORD)mi.BaseAddress, rs = (DWORD)mi.RegionSize; if (!rs) break;
        DWORD end = rb + rs; if (end < rb) end = 0xFFFFF000; // the top region: no wrap past 4 GB
        bool rw = mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD);
        if (rw && rs <= 0x40000000) {
            for (DWORD p = rb; p < end && p >= rb; p += 0x10000) {
                DWORD n = end - p; if (n > 0x10000) n = 0x10000;
                DWORD b0 = (DWORD)buf.data(), b1 = b0 + (DWORD)buf.size() * 4;
                if (p < b1 && p + n > b0) continue; // our own copy buffer: old copies of objects, not objects
                if (!SafeCopy(buf.data(), (void*)p, n)) continue;
                for (DWORD k = 0; k < n / 4; k++) {
                    auto it = byVt.find(buf[k]); if (it == byVt.end()) continue;
                    KeyObj o{ p + k * 4, it->second, {} };
                    if (!SafeRead((void*)(o.obj + 0x30), &o.pos, 12)) continue;
                    if (!(fabsf(o.pos.x) < 200000 && fabsf(o.pos.y) < 50000 && fabsf(o.pos.z) < 200000)) continue;
                    if (o.pos.x == 0 && o.pos.y == 0 && o.pos.z == 0) continue; // a template, not in the world
                    out.push_back(o);
                }
            }
        }
        if (end <= a || end >= 0xFFFFF000) break;
        a = end;
    }
    return out;
}

static DWORD WINAPI GuideWorker(void*) {
    Sleep(3000);
    // Hooks on Windows' own functions.
    if (HMODULE kb = GetModuleHandleW(L"KernelBase.dll")) {
        void* w = GetProcAddress(kb, "CreateFileW"); void* a = GetProcAddress(kb, "CreateFileA");
        realCreateFileW = (CreateFileWFn)HotPatch(w, (void*)&CreateFileWHook);
        realCreateFileA = (CreateFileAFn)HotPatch(a, (void*)&CreateFileAHook);
        Log(std::string("File hooks: CreateFileW ") + (realCreateFileW ? "on" : "off (" + FirstBytes(w) + ")") + ", CreateFileA " + (realCreateFileA ? "on" : "off (" + FirstBytes(a) + ")"));
    }
    if (HMODULE xi = GetModuleHandleW(L"xinput1_3.dll")) {
        void* g = GetProcAddress(xi, "XInputGetState");
        realXGet = (XGetFn)HotPatch(g, (void*)&XGetHook);
        Log(std::string("Turn hook: ") + (realXGet ? "on" : "off (" + FirstBytes(g) + ")"));
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Sound snd; Log(snd.Init() ? "Beacon sounds ready" : "Beacon sounds unavailable (DirectSound)");
    bool flip = GetPrivateProfileIntW(L"Beacons", L"FlipLeftRight", 0, iniPath.c_str()) != 0;
    bool pingOn = GetPrivateProfileIntW(L"Beacons", L"Ping", 1, iniPath.c_str()) != 0;
    int turnSign = GetPrivateProfileIntW(L"Beacons", L"TurnSign", 1, iniPath.c_str()) >= 0 ? 1 : -1;
    int turnStick = GetPrivateProfileIntW(L"Beacons", L"TurnStick", 0, iniPath.c_str()); // 0 right stick, 1 left stick

    DWORD sPlayerSlot = 0, sScenarioSlot = 0, sBioMainSlot = 0, lastFind = 0;
    Mesh mesh; int meshStage = -1;
    int goalIndex = -1, goalOverride = -1; std::vector<int> visited; int visitedStage = -1;
    std::vector<V3> route; int nextBeacon = 0; DWORD lastPlan = 0, lastPing = 0, lastLog = 0, lastProgressLog = 0;
    float bestDist = 1e30f; DWORD bestDistTick = 0; bool routePartial = false; bool toldPathEnd = false;
    DWORD snapCheck = 0, turnUntil = 0; float snapWant = 0;
    // 0.11: quiet states, off the path, standing still, blocked, wrong way, aim snap.
    DWORD sEnemySlot = 0; bool wasQuiet = false, sawGameOver = false;
    V3 routeOrigin{}; bool denseReturn = false; DWORD offSince = 0, lastOffSpeech = 0;
    V3 lastMovePos{}; DWORD lastMoveTick = 0, lastIdleHint = 0, lastBlocked = 0, pushSince = 0;
    V3 samplePos{}; DWORD sampleTick = 0, wrongSince = 0, lastWrongWay = 0;
    bool aimWas = false; DWORD aimTarget = 0, lastAimSnap = 0, lastEnemyLog = 0;
    bool aimSnapOn = GetPrivateProfileIntW(L"Beacons", L"AimSnap", 1, iniPath.c_str()) != 0;
    float aimRange = (float)GetPrivateProfileIntW(L"Beacons", L"AimRange", 25, iniPath.c_str()) * 100;
    bool l3Was = false; DWORD l3Down = 0; bool keyWas[4]{}; DWORD turnStart = 0; float turnStartRel = 0; bool turnChecked = false;
    std::unordered_map<std::string, DWORD> progressSeen;
    // 0.13: steps (src\stage_steps.inc) done in this stage, goals found locked ("We need a key") until a key
    // turns up, and when the current step was arrived at (its instruction is repeated every 30 s there).
    std::vector<int> lockedGoals; DWORD stepArrived = 0, lastStepSay = 0;
    // 0.15: the stage's runtime steps: its written steps (src\stage_steps.inc), every key lying in it
    // (src\stage_keys.inc) and the locked doors met on the way. A target >= kStepBase is one of these.
    struct RtStep {
        std::string name, say, done; V3 p{}; float radius = 200, bx = 0, bz = 0, br = 0;
        int keyId = -1; bool curated = false, isDoor = false, finished = false, waiting = false, urgent = false;
        int reach = -1; // keys: 1 the player can walk there, 0 not (up a wall, the partner's side), -1 not checked
        // 0.16: keys: the live object lying in the world (0: none found), and whether it's there. Written steps:
        // fetchKey, the key this step gets (s102's boost gets the Old Building Key); it's needed only while that
        // key still lies in the world. Doors: the stage goal (marker 1, where a key is used) they came from.
        DWORD obj = 0; bool lying = false; int fetchKey = 0; int goal = -1;
        // 0.17: keys: in Chris's or Sheva's inventory now; or taken by a text since the last loading screen.
        bool held = false, textTaken = false;
        DWORD partnerTold = 0; // doors: when the partner-has-the-key advice was given here
        int needKey = 0;       // doors: the key this door takes (500h + the UseItem object's item), 0 if not known
    };
    std::vector<int> heldItemsNow; DWORD lastHeldLog = 0; bool sawLoading = false;
    std::vector<RtStep> rt; int rtStage = -1; bool partnerHasKey = false; int keysTakenHere = 0; DWORD lastNeedKey = 0;
    bool keyScanDone = false; DWORD nextKeyScan = 0, lastKeyScan = 0, lastKeyCheck = 0;
    // 0.14: the route's cells in order, and each beacon's place along them, so a beacon on the far side of a
    // closed gate (2 m away through it) isn't counted as reached from this side.
    std::vector<int> routeCells, beaconAlong;
    std::string lastPrompt; DWORD lastPromptTick = 0; // the last action prompt shown (Push, Open, Assist jump...)
    // 0.18: prompts seen lately and where (a door that clangs shows Push again and again), places found shut,
    // and where "Blocked" was said.
    struct SeenPrompt { std::string text; V3 p; DWORD first, last; int count; int along; };
    std::vector<SeenPrompt> seenPrompts;
    struct Shut { V3 p; DWORD until; std::vector<int> cells; };
    std::vector<Shut> shuts; bool shutJustMarked = false; DWORD lastShutCheck = 0;
    std::vector<std::pair<V3, DWORD>> blockedEvents;
    std::vector<V3> climbs; std::vector<std::pair<V3, DWORD>> climbsTold; // the route's wall crossings (y = rise in cm), and where one was said
    const int kStepBase = 100000;
    for (;;) {
        Sleep(33);
        DWORD now = GetTickCount();
        // Find the singletons (again if they move).
        if ((!sPlayerSlot || !ClassIs(ReadPtr(sPlayerSlot), "sPlayer")) && now - lastFind > 5000) {
            lastFind = now;
            sPlayerSlot = FindSingletonSlot("sPlayer");
            sScenarioSlot = FindSingletonSlot("sScenario");
            sBioMainSlot = FindSingletonSlot("sBioMain");
            sEnemySlot = FindSingletonSlot("sEnemy");
            char b[200]; wsprintfA(b, "GUIDE singletons: sPlayer slot %08X, sScenario slot %08X, sBioMain slot %08X, sEnemy slot %08X", sPlayerSlot, sScenarioSlot, sBioMainSlot, sEnemySlot); Log(b);
        }
        DWORD sp = sPlayerSlot ? ReadPtr(sPlayerSlot) : 0;
        // The player: the first uPl0* object inside sPlayer.
        DWORD player = 0; static DWORD playerOff = 0;
        if (sp) {
            if (playerOff && ClassIs(ReadPtr(sp + playerOff), "uPl0")) player = ReadPtr(sp + playerOff);
            else for (DWORD off = 0; off < 0x2000; off += 4) {
                DWORD o = ReadPtr(sp + off); if (o < 0x01D30000) continue;
                if (ClassIs(o, "uPl0")) { player = o; if (playerOff != off) { playerOff = off; Log("GUIDE player at sPlayer+" + Hex(off) + ": " + RuntimeClass(ReadPtr(o), nullptr)); } break; }
            }
        }
        int stage = stageFromFile;
        if (!player || stage < 0) continue;
        V3 pos{}; float q[4]{};
        if (!SafeRead((void*)(player + 0x30), &pos, 12) || !SafeRead((void*)(player + 0x40), q, 16)) continue;
        float fx = 2 * (q[0] * q[2] + q[3] * q[1]), fz = 1 - 2 * (q[0] * q[0] + q[1] * q[1]);
        float yaw = atan2f(fx, fz);

        // Quiet (0.11): no pings, speech or turning while a menu, a loading screen or the game over screen is
        // up. Back from a game over, the checkpoint has undone what was done since, so targets start over.
        if (gGameOver) sawGameOver = true;
        if (gMenusOpen > 0 || gLoading > 0) {
            if (!wasQuiet) { injectRX = 0; injectLX = 0; turnUntil = 0; aimTarget = 0; Log("GUIDE quiet: menu, loading or game over"); }
            wasQuiet = true; continue;
        }
        if (wasQuiet) {
            wasQuiet = false; route.clear(); lastPlan = 0; offSince = 0; lastMoveTick = now; lastMovePos = pos; lastIdleHint = now;
            if (keyScanDone) nextKeyScan = now + 3000; // a restart from a checkpoint puts picked-up keys back
            stepArrived = 0;                              // and may have moved you: say where things are again
            if (sawGameOver) { sawGameOver = false; visited.clear(); goalIndex = -1; goalOverride = -1; Log("GUIDE back from game over: targets start over"); }
            else Log("GUIDE back");
        }

        // Movement: when the player last moved 40 cm, and where they were a second ago.
        if (FlatDist(pos, lastMovePos) > 40) { lastMovePos = pos; lastMoveTick = now; }
        bool pushing = abs((int)gPadLX) > 20000 || abs((int)gPadLY) > 20000;
        { DWORD fgp = 0; GetWindowThreadProcessId(GetForegroundWindow(), &fgp);
          static const int moveKeys[] = { 'W', 'A', 'S', 'D', VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT };
          if (fgp == GetCurrentProcessId()) for (int k : moveKeys) if (GetAsyncKeyState(k) & 0x8000) pushing = true; }
        V3 moved{ pos.x - samplePos.x, 0, pos.z - samplePos.z };
        if (now - sampleTick > 1000) { samplePos = pos; sampleTick = now; }

        // Aim snap (0.11): when you aim (LT, or the right mouse button), you turn to the nearest enemy, the ones
        // in front counting as nearer, and stay on it while aiming. AimSnap=0 turns it off, AimRange in metres.
        {
            DWORD fga = 0; GetWindowThreadProcessId(GetForegroundWindow(), &fga);
            bool aiming = aimSnapOn && (gPadLT > 60 || (fga == GetCurrentProcessId() && (GetAsyncKeyState(VK_RBUTTON) & 0x8000)));
            if (aiming && (!aimWas || now - lastAimSnap > 120)) {
                std::vector<Enemy> es = FindEnemies(sEnemySlot ? ReadPtr(sEnemySlot) : 0);
                if (now - lastEnemyLog > 10000 && !es.empty()) {
                    lastEnemyLog = now; std::string l = "AIM enemies:";
                    for (auto& e : es) { char b[80]; sprintf_s(b, " %s %.0fm", e.name, FlatDist(pos, e.pos) / 100); l += b; }
                    Log(l);
                }
                const Enemy* pick = nullptr; float best = 1e30f;
                for (auto& e : es) {
                    float d = FlatDist(pos, e.pos); if (d > aimRange || d < 30 || fabsf(e.pos.y - pos.y) > 400) continue;
                    if (aimWas && e.obj == aimTarget) { pick = &e; break; } // keep the target while aiming
                    float a = fabsf(Wrap(atan2f(e.pos.x - pos.x, e.pos.z - pos.z) - yaw));
                    float cost = d * (1 + a); // behind counts as up to four times as far
                    if (cost < best) { best = cost; pick = &e; }
                }
                if (pick) {
                    float want = atan2f(pick->pos.x - pos.x, pick->pos.z - pos.z);
                    float nq[4] = { 0, sinf(want / 2), 0, cosf(want / 2) };
                    SafeCopy((void*)(player + 0x40), nq, 16);
                    if (pick->obj != aimTarget) {
                        aimTarget = pick->obj; snd.Play(snd.chime, 0, 0.6f, 1.5f);
                        char b[120]; sprintf_s(b, "AIM on %s, %.1f m", pick->name, FlatDist(pos, pick->pos) / 100); Log(b);
                    }
                } else if (!aimWas) Log("AIM no enemy in range");
                lastAimSnap = now;
            }
            if (!aiming) aimTarget = 0;
            aimWas = aiming;
        }

        // The stage's nav mesh.
        if (stage != meshStage) {
            meshStage = stage; mesh = Mesh(); route.clear(); goalIndex = -1; goalOverride = -1;
            shuts.clear(); seenPrompts.clear(); blockedEvents.clear(); routeCells.clear();
            // The community's area global (re5dx9.exe+DA2078), logged to check it against the file hook on this build.
            DWORD areaGlobal = ReadPtr(0x011A2078);
            Log("GUIDE stage s" + std::to_string(stage) + (AreaName(stage) ? std::string(" ") + AreaName(stage) : "") + ", area global [011A2078] = " + std::to_string(areaGlobal));
            if (const char* a = AreaName(stage)) Speak(a, false);
            wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr, path, MAX_PATH);
            std::wstring dir = path; dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
            wchar_t file[64]; wsprintfW(file, L"nativePC_MT\\Image\\Archive\\s%03d.arc", stage);
            std::vector<BYTE> data; std::string name;
            if (ReadArcEntry(dir + file, 0x4EF19843, data, name) && ParseNav(data, mesh)) {
                mesh.stage = stage;
                int nb = BuildBridges(mesh, stage);
                Log("GUIDE nav mesh " + name + ": " + std::to_string(mesh.verts.size()) + " vertices, " + std::to_string(mesh.cells.size()) + " cells, " + std::to_string(nb) + " ladder and dive bridges");
            } else Log("GUIDE no nav mesh for s" + std::to_string(stage) + ", straight lines only");
        }
        if (visitedStage != stage) { visited.clear(); lockedGoals.clear(); rt.clear(); rtStage = -1; partnerHasKey = false; keysTakenHere = 0; visitedStage = stage; keyScanDone = false; }
        if (rtStage != stage && !mesh.cells.empty()) {
            rtStage = stage;
            KeyVtables();
            nextKeyScan = now + 4000; // the stage's objects are set up a few seconds after it loads
            for (auto& s : kStageSteps) if (s.stage == stage) {
                RtStep r; r.name = s.name; r.say = s.say; r.done = s.done ? s.done : ""; r.p = { s.x, s.y, s.z }; r.radius = s.radius;
                r.bx = s.bx; r.bz = s.bz; r.br = s.br; r.curated = true; r.fetchKey = s.fetchKey; rt.push_back(r);
            }
            // 0.18: key doors from the stage's own UseItem objects (src\stage_objects.inc), each naming its key
            // (item 500h + mItemId): s102's blue door needs 509h, s105's gate 51Ah, s113's 506h. Prompt 148 ("Unlock
            // door", opened from inside) needs no key and is left out.
            for (auto& o : kStageObjects) {
                if (o.stage != stage || o.kind != 4 || o.btn == 148 || o.item < 0) continue;
                bool dup = false; for (auto& r : rt) if (r.isDoor && FlatDist(r.p, V3{ o.x, o.y, o.z }) < 300) dup = true;
                if (dup) continue;
                RtStep r; r.name = "Locked door"; r.isDoor = true; r.p = { o.x, o.y, o.z }; r.radius = 250; r.needKey = 0x500 + o.item;
                for (auto& k : kStageKeys) if (k.id == r.needKey) { r.name = std::string("Locked door, for the ") + k.name; break; }
                r.done = "used the|inserted the|it's unlocked|it opened";
                r.say = "The locked door. If you have the key, walk into the door and press the action button, A or F, to use it.";
                rt.push_back(r);
            }
            // Doors: the stage's marker 1 goals are where a key is used (the s102 blue door, the s103 furnace door,
            // the s200 slate gate, the s302 emblem door, the keycard doors...), where no key door object is.
            for (int g = 0; g < (int)(sizeof kStageGoals / sizeof *kStageGoals); g++) {
                const StageGoal& G = kStageGoals[g]; if (G.stage != stage || G.mark != 1) continue;
                { bool dup = false; for (auto& r : rt) if (r.isDoor && FlatDist(r.p, V3{ G.x, G.y, G.z }) < 500) { dup = true; r.goal = g; } if (dup) continue; }
                RtStep r; r.name = "Locked door"; r.isDoor = true; r.goal = g; r.p = { G.x, G.y, G.z }; r.radius = 250;
                r.done = "used the|inserted the|it's unlocked|it opened";
                r.say = "The locked door. If you have the key, walk into the door and press the action button, A or F, to use it.";
                rt.push_back(r);
            }
            int nKeys = 0;
            for (auto& k : kStageKeys) {
                if (k.stage != stage || k.slot) continue;
                V3 kp{ k.x, k.y, k.z }; bool dup = false;
                for (auto& r : rt) if (r.keyId == k.id && FlatDist(r.p, kp) < 100 && fabsf(r.p.y - kp.y) < 100) dup = true;
                if (dup) continue;
                int c = FindCell(mesh, kp);
                RtStep r; r.name = k.name; r.keyId = k.id; r.p = kp; r.radius = 150;
                // Off the walkable mesh (a shelf, another deck): known, said at a locked door, never led to.
                if (c < 0 || fabsf(mesh.cells[c].c.y - kp.y) > 500) { r.reach = 0; Log(std::string("KEY ") + k.name + " at " + P(kp) + " is off the mesh: not led to"); }
                std::string low = k.name; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
                r.done = low;
                r.say = std::string(k.name) + " is here. Pick it up: look for the Pick up prompt.";
                rt.push_back(r); nKeys++;
            }
            int nDoors = 0; for (auto& r : rt) if (r.isDoor) nDoors++;
            Log("GUIDE s" + std::to_string(stage) + ": " + std::to_string(rt.size() - nKeys - nDoors) + " written steps, " + std::to_string(nDoors) + " key doors, " + std::to_string(nKeys) + " key spots");
        }

        // Story progress candidates (logged for now): dwords in sScenario and sBioMain within the stage's goal ranges.
        if (now - lastProgressLog > 10000) {
            lastProgressLog = now;
            unsigned lo = 0xFFFFFFFF, hi = 0;
            for (auto& g : kStageGoals) if (g.stage == stage) { if (g.from > 0 && g.from < lo) lo = g.from; if (g.to < 99999 && g.to > hi) hi = g.to; if (g.from > hi && g.from < 99999) hi = g.from; }
            if (hi > 0 && lo != 0xFFFFFFFF) {
                for (int which = 0; which < 2; which++) {
                    DWORD slot = which ? sBioMainSlot : sScenarioSlot; DWORD obj = slot ? ReadPtr(slot) : 0; if (!obj) continue;
                    DWORD size = 0; RuntimeClass(ReadPtr(obj), &size); if (size < 0x40 || size > 0x20000) size = 0x4000;
                    std::vector<DWORD> m(size / 4); if (!SafeCopy(m.data(), (void*)obj, m.size() * 4)) continue;
                    for (size_t k = 0; k < m.size(); k++) {
                        if (m[k] + 400 < lo || m[k] > hi + 400) continue;
                        char key[64]; wsprintfA(key, "%s+%X=%u", which ? "sBioMain" : "sScenario", (DWORD)k * 4, m[k]);
                        if (!progressSeen.count(key)) { progressSeen[key] = now; Log(std::string("PROGRESS candidate s") + std::to_string(stage) + " " + key + " (goal ranges " + std::to_string(lo) + "-" + std::to_string(hi) + ")"); }
                    }
                }
            }
        }

        // Which target (0.10): the things to do in the area come before its exit.
        // - Items: the stage's other markers. Marker 1 and 4 are key items (story-flag gated: Old Building Key,
        //   the Marshlands slates...), marker 2 the item cases (the weapons case in Back Alley, the MP5 case in
        //   the Storage Facility, the Dragunov locker...). Nearest first, within 60 m, until stood at.
        // - Then the destination: marker 0, in progress order, the first not stood at yet.
        // F6 steps through all of them.
        std::vector<int> goals, items;
        for (int i = 0; i < (int)(sizeof kStageGoals / sizeof *kStageGoals); i++) {
            if (kStageGoals[i].stage != stage) continue;
            // 0.16: marker 1 (where a key is used) is a door step now, and marker 4 (where a key lies) is covered by
            // the key spots; only the item cases (marker 2) stay items.
            if (kStageGoals[i].mark == 0) goals.push_back(i); else if (kStageGoals[i].mark == 2) items.push_back(i);
        }
        std::sort(goals.begin(), goals.end(), [](int a, int b) { return kStageGoals[a].from < kStageGoals[b].from; });
        auto isVisited = [&](int g) { return std::find(visited.begin(), visited.end(), g) != visited.end(); };
        const int goalCount = (int)(sizeof kStageGoals / sizeof *kStageGoals);
        auto isItem = [&](int g) { return g >= 0 && g < goalCount && kStageGoals[g].mark != 0; };
        auto isLocked = [&](int g) { return std::find(lockedGoals.begin(), lockedGoals.end(), g) != lockedGoals.end(); };

        // 0.13: what the game says. Steps finish on their texts; "We need a key" puts the goals at this door
        // aside until a key is picked up; "Used the ..." finishes the goals here.
        // 0.16: which keys still lie in the world, read from the game. A full scan when the stage is new, at a
        // locked door, back from a restart or a pause, and every minute while a door waits; in between, each
        // key object found is checked once a second (picked up, it's gone).
        // 0.17: a key still has to be fetched only if all of these hold:
        //  - its object was found in the world (the scan; this also picks the DLC's spawned puzzle layout);
        //  - it's in neither character's inventory (HeldItems, checked every second);
        //  - no text has said it was taken since the last loading screen ("I found a key", "Picked up Furnace
        //    key", "Used the Old building key"; a restart from a checkpoint clears these, the inventory decides).
        // The object alone proved nothing: a picked-up key's object stays in memory (0.16 kept the boost step
        // after "I found a key").
        auto keyAvail = [&](const RtStep& r) { return r.keyId >= 0 && r.lying && !r.held && !r.textTaken; };
        auto keyLying = [&](int id) { for (auto& r : rt) if (r.keyId == id && keyAvail(r)) return true; return false; };
        bool keyTakenNow = false; std::string keyTakenName;
        auto markTaken = [&](int keyId, const std::string& why) {
            bool was = keyLying(keyId);
            for (auto& r : rt) if (r.keyId == keyId) { r.textTaken = true; r.urgent = false; }
            if (was) { keyTakenNow = true; for (auto& r : rt) if (r.keyId == keyId) keyTakenName = r.name; }
            Log("KEY taken: " + std::to_string(keyId) + " (" + why + ")");
        };
        auto setLying = [&](RtStep& r, bool l, DWORD obj) {
            if (!r.lying && l && keyScanDone) Log("KEY " + r.name + " object at " + P(r.p) + " found again");
            r.lying = l; r.obj = obj;
        };
        auto rescanKeys = [&]() {
            bool any = false; for (auto& r : rt) if (r.keyId >= 0) any = true;
            if (!any) { keyScanDone = true; lastKeyScan = now; return; }
            DWORD t0 = GetTickCount();
            std::vector<KeyObj> objs = ScanKeyObjects();
            for (auto& r : rt) {
                if (r.keyId < 0) continue;
                DWORD found = 0;
                for (auto& o : objs) if (o.id == r.keyId && FlatDist(o.pos, r.p) < 300 && fabsf(o.pos.y - r.p.y) < 300) found = o.obj;
                setLying(r, found != 0, found);
            }
            std::string l = "KEY scan: " + std::to_string(objs.size()) + " key objects in " + std::to_string(GetTickCount() - t0) + " ms;";
            for (auto& r : rt) if (r.keyId >= 0) l += " " + r.name + (!r.lying ? " not in the world" : r.held ? " in hand" : r.textTaken ? " taken" : " to fetch");
            Log(l);
            keyScanDone = true; lastKeyScan = GetTickCount();
            bool waiting = false; for (auto& r : rt) if (r.isDoor && r.waiting) waiting = true;
            nextKeyScan = lastKeyScan + (waiting ? 60000 : 300000);
        };
        if (nextKeyScan && now >= nextKeyScan) { nextKeyScan = 0; rescanKeys(); }
        // The inventories, every second: a key arriving in either one is taken.
        if (now - lastKeyCheck > 1000) {
            lastKeyCheck = now;
            std::vector<int> held = HeldItems(sp);
            heldItemsNow = held;
            for (auto& r : rt) {
                if (r.keyId < 0) continue;
                bool h = std::find(held.begin(), held.end(), r.keyId) != held.end();
                if (h && !r.held) {
                    bool was = keyLying(r.keyId);
                    r.held = true; r.urgent = false;
                    Log("KEY " + r.name + " is in an inventory now");
                    if (was) { keyTakenNow = true; keyTakenName = r.name; }
                } else if (!h && r.held) { r.held = false; Log("KEY " + r.name + " left the inventories (used, or a restart)"); }
            }
            if (now - lastHeldLog > 30000) { lastHeldLog = now; std::string l = "HELD"; for (int id : held) { char b[12]; sprintf_s(b, " %X", id); l += b; } Log(l); }
        }
        // A step is done when: a fetch step, once its key no longer has to be fetched; a key, likewise; anything
        // else once finished. Until the first scan, keys and fetch steps go by texts.
        // 0.17: done stays done. Evidence of finishing: the step's own text (s102's "I found a key" is shown by the
        // stage's KEY_GET_TEXT script right after its KeyItem action gives key 9), a pickup text naming the key,
        // the key in an inventory, or getting past the step. Nothing reopens a step except the game itself saying
        // so: "We need a key" at a locked door (doorCheck). The key's world object proved nothing either way.
        auto effDone = [&](const RtStep& r) {
            if (r.fetchKey) { if (r.finished) return true; for (auto& k : rt) if (k.keyId == r.fetchKey && (k.held || k.textTaken)) return true; return false; }
            if (r.keyId >= 0) return r.held || r.textTaken || r.finished || (keyScanDone && !r.lying);
            return r.finished;
        };
        // At a locked door: if keys still lie in this area, lead to the nearest (or to the step that gets it, like
        // s102's boost), and come back to the door after; if none does, the key is in hand (or the partner's).
        auto doorCheck = [&](int door, bool fromText) {
            if (!keyScanDone) rescanKeys();
            // 0.17: "We need a key" is the game's own word that no usable key is in hand. The first time at a door
            // when we believe a key was taken (text or inventory), it's likely with the partner: say how to have
            // her use it or hand it over. The second time (20 s or more later), the belief was wrong (a restart
            // from a checkpoint, say): every key of this area counts as still to fetch, and the beacons go for it.
            bool believedTaken = false; for (auto& r : rt) if (r.keyId >= 0 && (r.textTaken || r.held)) believedTaken = true;
            if (fromText && believedTaken) {
                if (rt[door].partnerTold && now - rt[door].partnerTold > 20000) {
                    Log("GUIDE door refused again: keys count as still to fetch");
                    for (auto& r : rt) if (r.keyId >= 0 && !r.held) { r.textTaken = false; r.finished = false; }
                    for (auto& r : rt) if (r.fetchKey) r.finished = false;
                    partnerHasKey = false;
                } else if (!rt[door].partnerTold) {
                    rt[door].partnerTold = now;
                    std::string say = "Locked, and your partner is carrying the key. Stand at the door with her beside you and press the partner action button, B or V, so she uses it. "
                                      "Or open the item menu, Y or E, switch to her items with R B or X, choose the key and request it with A or Enter, then use it here with A or F. "
                                      "If the door still says We need a key, the guide leads you back to get the key.";
                    Log("GUIDE door " + P(rt[door].p) + ": " + say); Speak(say, true);
                    return;
                }
            }
            std::vector<int> lying;
            for (size_t i = 0; i < rt.size(); i++) if (rt[i].keyId >= 0 && rt[i].lying && !rt[i].held && !rt[i].textTaken && FlatDist(rt[i].p, rt[door].p) > 300) lying.push_back((int)i);
            // 0.18: a door that names its key wants that one (when it lies in this area).
            if (rt[door].needKey) {
                std::vector<int> own; for (int i : lying) if (rt[i].keyId == rt[door].needKey) own.push_back(i);
                if (!own.empty()) lying = own;
            }
            std::string say;
            if (!lying.empty()) {
                int key = lying[0]; float kd = 1e30f;
                for (int i : lying) { float d = FlatDist(pos, rt[i].p) + fabsf(pos.y - rt[i].p.y); if (d < kd) { kd = d; key = i; } }
                // The step that gets it, if the key itself can't be walked to.
                int via = key;
                for (size_t i = 0; i < rt.size(); i++) if (rt[i].fetchKey == rt[key].keyId) via = (int)i;
                if (via == key && rt[key].reach == 0) {
                    say = "Locked. It needs the " + rt[key].name + ", which lies " + Meters(FlatDist(pos, rt[key].p)) + " " + Direction(Wrap(atan2f(rt[key].p.x - pos.x, rt[key].p.z - pos.z) - yaw), flip) +
                          ", somewhere you can't walk to: up high or on your partner's side. Look for an Assist jump or boost spot near it.";
                    rt[key].urgent = true;
                } else {
                    rt[via].urgent = true;
                    V3 vp = rt[via].p;
                    say = "Locked. It needs the " + rt[key].name + (lying.size() > 1 ? " and " + std::to_string(lying.size() - 1) + " more" : "") + ". " +
                          (via != key ? "To get it: " + rt[via].name + ", " : "It lies ") + Meters(FlatDist(pos, vp)) + " " + Direction(Wrap(atan2f(vp.x - pos.x, vp.z - pos.z) - yaw), flip) +
                          ". Follow the beacons; they come back here after.";
                }
                rt[door].waiting = true;
            } else {
                bool known = false; for (auto& r : rt) if (r.keyId >= 0) known = true;
                if (known || partnerHasKey || keysTakenHere)
                    say = std::string(fromText ? "The key isn't lying anywhere here any more, so your partner has it. " : "") +
                          "Walk into the door and press the action button, A or F. If the game says We need a key, open the item menu, Y or E, switch to your partner's items with R B or X, choose the key and request it with A or Enter, then use it here.";
                else
                    say = "Locked, and no key lies in this area. An enemy probably carries it: defeat the enemies nearby and pick up what they drop. The guide comes back here once you have a key.";
                if (!known && !partnerHasKey && !keysTakenHere) rt[door].waiting = true;
            }
            Log("GUIDE door " + P(rt[door].p) + ": " + say);
            Speak(say, true);
            // 0.18: a new target only when there is one (its key, or the door now waits). Resetting it every time
            // picked the same door again, arrived, checked again: the 0.17 log has this 30 times a second.
            bool led = rt[door].waiting; for (auto& r : rt) if (r.urgent) led = true;
            if (led) goalIndex = -1;
        };
        // Can the player walk to a key? A route with no wall cells that reaches it. Checked once per key spot.
        auto checkReach = [&](RtStep& r) {
            if (r.reach >= 0 || mesh.cells.empty()) return;
            int a = FindCell(mesh, pos), b = FindCell(mesh, r.p); bool partial = false;
            std::vector<int> cells = (a >= 0 && b >= 0) ? AStar(mesh, a, b, &partial) : std::vector<int>();
            int walls = 0; for (int c : cells) if (mesh.steep[c]) walls++;
            r.reach = (!cells.empty() && !partial && walls == 0) ? 1 : 0;
            Log("KEY " + r.name + " at " + P(r.p) + (r.reach ? ": can walk there" : ": can't walk there (" + std::string(partial ? "no path" : cells.empty() ? "no cell" : std::to_string(walls) + " wall cells") + ")"));
        };
        for (auto& r : rt) if (r.keyId >= 0 && !r.finished) checkReach(r);
        for (const std::string& raw : TakeGameTexts()) {
            std::string t = raw; for (auto& ch : t) ch = (char)tolower((unsigned char)ch);
            // An action prompt on its own (the list at mes_system_e 0-200): remembered for the Blocked hint.
            static const char* kActions[] = { "push", "open", "climb", "climb up", "climb over", "climb out", "jump", "jump over", "jump down", "jump out",
                "assist jump", "use key", "use keycard", "pick up", "investigate", "examine", "break", "kick", "knock down", "knock over", "raise up", "turn",
                "pull", "pull up", "pull lever", "ram", "unlock door", "press button", "operate platform", "help", "use", "insert emblem", "insert slate",
                "get on", "ride", "call elevator", "use zip line", "send partner", "partner operates", "partner turns", "partner pulls", "partner uses", "barricade" };
            for (const char* a : kActions) if (t == a) {
                lastPrompt = raw; lastPromptTick = now;
                bool found = false;
                for (auto& s : seenPrompts) if (s.text == raw && FlatDist(s.p, pos) < 300 && now - s.last < 45000) { s.last = now; s.count++; found = true; }
                if (!found) seenPrompts.push_back({ raw, pos, now, now, 1, -1 });
                break;
            }
            // A key in hand opens the doors waiting for one.
            bool gotKey = false;
            auto finishKey = [&](int keyId, const std::string& why) {
                for (auto& r : rt) if (r.keyId == keyId && !r.finished) r.finished = true;
                markTaken(keyId, why);
                keysTakenHere++; gotKey = true;
            };
            // Runtime steps finish on their texts: a key on its name ("Picked up Furnace key"), a written step
            // on its own words, a door on "Used the".
            for (size_t i = 0; i < rt.size(); i++) {
                RtStep& r = rt[i];
                if (r.done.empty() || !HasAny(t, r.done.c_str())) continue;
                if (r.keyId >= 0) { if (!r.textTaken) finishKey(r.keyId, raw); continue; }
                if (r.finished) continue;
                r.finished = true; snd.Play(snd.goal, 0, 1, 1);
                Log("STEP done: " + r.name + " (\"" + raw + "\")");
                if (!r.isDoor) Speak(r.name + " done.", false);
                if (r.fetchKey) for (auto& k : rt) if (k.keyId == r.fetchKey && !k.textTaken) finishKey(k.keyId, "its step: " + raw);
            }
            // The partner found one ("I found a key", s102): the nearest key still to fetch is the one.
            if (HasAny(t, "found a key")) {
                partnerHasKey = true; int best = -1; float bd = 1e30f;
                for (size_t i = 0; i < rt.size(); i++) if (rt[i].keyId >= 0 && !rt[i].textTaken && FlatDist(pos, rt[i].p) < bd) { bd = FlatDist(pos, rt[i].p); best = (int)i; }
                if (best >= 0) finishKey(rt[best].keyId, "partner: " + raw); else { keysTakenHere++; gotKey = true; }
            }
            if (HasAny(t, "picked up|received|obtained") && HasAny(t, "key|card|emblem|slate|crest|crank|shard|paper|password")) { keysTakenHere++; gotKey = true; }
            if (gotKey && keyScanDone) { /* keyTakenNow (set by markTaken) leads on below */ }
            else if (gotKey) {
                bool woke = false;
                for (auto& r : rt) if (r.isDoor && !r.finished && r.waiting) { r.waiting = false; woke = true; }
                if (!lockedGoals.empty()) { lockedGoals.clear(); woke = true; }
                if (woke) { goalIndex = -1; Log("GUIDE key found: back to the locked door"); Speak("Key found. Leading back to the locked door.", false); }
            }
            // A locked door ("We need a key"): the door here (one of the stage's, or a new one), then its key.
            if (HasAny(t, "need a key|need a keycard|have to find a key|key is missing|need a key card") && now - lastNeedKey > 5000) {
                lastNeedKey = now;
                for (int g : items) { V3 gp{ kStageGoals[g].x, kStageGoals[g].y, kStageGoals[g].z }; if (FlatDist(pos, gp) < 600 && !isLocked(g)) lockedGoals.push_back(g); }
                int door = -1; float dd = 800;
                for (size_t i = 0; i < rt.size(); i++) if (rt[i].isDoor && FlatDist(rt[i].p, pos) < dd) { dd = FlatDist(rt[i].p, pos); door = (int)i; }
                if (door < 0) {
                    RtStep r; r.name = "Locked door"; r.isDoor = true; r.p = pos; r.radius = 250; r.done = "used the|inserted the|it's unlocked|it opened";
                    r.say = "The locked door. If you have the key, walk into the door and press the action button, A or F, to use it.";
                    rt.push_back(r); door = (int)rt.size() - 1;
                }
                rt[door].finished = false;
                doorCheck(door, true);
            }
            if (HasAny(t, "used the")) {
                for (int g : items) { V3 gp{ kStageGoals[g].x, kStageGoals[g].y, kStageGoals[g].z }; if (FlatDist(pos, gp) < 600 && !isVisited(g)) { visited.push_back(g); Log("GUIDE used at goal " + std::to_string(g)); } }
                for (auto& r : rt) if (r.isDoor && !r.finished && FlatDist(r.p, pos) < 1000) r.finished = true;
                lockedGoals.clear();
            }
        }
        // Progress after a reload: standing at a written step that lies past a gate-type step (one with a
        // "beyond" point) means everything written before it was done already (s102: at the blue door, the
        // boost and the gate are behind you).
        for (size_t j = 0; j < rt.size(); j++) {
            if (!rt[j].curated || FlatDist(pos, rt[j].p) > rt[j].radius * 1.5f || fabsf(pos.y - rt[j].p.y) > 400) continue;
            bool gateBefore = false; for (size_t i = 0; i < j; i++) if (rt[i].curated && rt[i].br > 0) gateBefore = true;
            if (!gateBefore) continue;
            for (size_t i = 0; i < j; i++) if (rt[i].curated && !rt[i].finished) { rt[i].finished = true; Log("STEP done: " + rt[i].name + " (already past it)"); }
        }
        // A key was picked up (its object is gone): the next key the waiting door needs, or back to the door.
        if (keyTakenNow) {
            bool waitingDoor = false; for (auto& r : rt) if (r.isDoor && !r.finished && r.waiting) waitingDoor = true;
            int next = -1; float nd = 1e30f;
            for (size_t i = 0; i < rt.size(); i++) if (rt[i].keyId >= 0 && rt[i].lying && rt[i].urgent) { float d = FlatDist(pos, rt[i].p); if (d < nd) { nd = d; next = (int)i; } }
            if (waitingDoor && next < 0) for (size_t i = 0; i < rt.size(); i++) if (rt[i].keyId >= 0 && rt[i].lying) {
                bool atDoor = false; for (auto& d : rt) if (d.isDoor && d.waiting && FlatDist(d.p, rt[i].p) < 300) atDoor = true;
                float d = FlatDist(pos, rt[i].p); if (!atDoor && d < nd) { nd = d; next = (int)i; }
            }
            snd.Play(snd.goal, 0, 1, 1); keysTakenHere++;
            if (waitingDoor && next >= 0) {
                rt[next].urgent = true; int via = next; for (size_t i = 0; i < rt.size(); i++) if (rt[i].fetchKey == rt[next].keyId) via = (int)i;
                Speak("Got the " + keyTakenName + ". Next, the " + rt[next].name + ", " + Meters(FlatDist(pos, rt[via].p)) + " " + Direction(Wrap(atan2f(rt[via].p.x - pos.x, rt[via].p.z - pos.z) - yaw), flip) + ".", true);
            } else if (waitingDoor) {
                for (auto& r : rt) if (r.isDoor && !r.finished && r.waiting) r.waiting = false;
                lockedGoals.clear();
                Speak("Got the " + keyTakenName + ". Leading back to the locked door.", true);
            } else Speak("Got the " + keyTakenName + ".", false);
            goalIndex = -1;
        }
        // The stage's runtime steps come before its goals, in this order (0.16):
        //  1. what a locked door sent you for: its key, or the step that gets the key (s102's boost);
        //  2. the written steps, in order (a fetch step only while its key still lies in the world);
        //  3. the stage's locked doors (marker 1), nearest first: the door first, then what it needs.
        int stepWant = -1;
        for (size_t i = 0; i < rt.size() && stepWant < 0; i++) {
            const RtStep& r = rt[i]; if (!r.urgent || r.waiting || effDone(r)) continue;
            // An urgent key with a step that gets it: that step instead.
            if (r.keyId >= 0) { int via = -1; for (size_t j = 0; j < rt.size(); j++) if (rt[j].fetchKey == r.keyId && !effDone(rt[j])) via = (int)j; if (via >= 0) { stepWant = via; break; } }
            stepWant = (int)i;
        }
        for (size_t i = 0; i < rt.size() && stepWant < 0; i++) if (rt[i].curated && !rt[i].waiting && !effDone(rt[i])) stepWant = (int)i;
        if (stepWant < 0) {
            float bd = 1e30f;
            for (size_t i = 0; i < rt.size(); i++) {
                const RtStep& r = rt[i]; if (!r.isDoor || r.finished || r.waiting) continue;
                float d = FlatDist(pos, r.p) + fabsf(pos.y - r.p.y); if (d < bd) { bd = d; stepWant = (int)i; }
            }
        }

        int want = -1;
        if (goalOverride >= 0) want = goalOverride;
        else if (stepWant >= 0) want = kStepBase + stepWant;
        else if (isItem(goalIndex) && !isVisited(goalIndex) && !isLocked(goalIndex)) want = goalIndex; // keep going to the chosen item
        else {
            float best = 6000;
            for (int g : items) {
                if (isVisited(g) || isLocked(g)) continue;
                V3 gp{ kStageGoals[g].x, kStageGoals[g].y, kStageGoals[g].z };
                float d = FlatDist(pos, gp) + fabsf(pos.y - gp.y);
                if (d < best) { best = d; want = g; }
            }
            if (want < 0) for (int g : goals) if (!isVisited(g) && !isLocked(g)) { want = g; break; }
            if (want < 0 && !goals.empty()) want = goals.back();
        }
        // A target is a goal (index into kStageGoals) or a step (kStepBase + index into kStageSteps).
        auto kind = [&](int g) {
            if (g >= kStepBase) return rt[g - kStepBase].name;
            int m = kStageGoals[g].mark; return std::string(m == 0 ? "Objective" : m == 2 ? "Item" : "Key item");
        };
        auto targetPos = [&](int g) {
            if (g >= kStepBase) return rt[g - kStepBase].p;
            const StageGoal& s = kStageGoals[g]; return V3{ s.x, s.y, s.z };
        };
        if (want != goalIndex) {
            goalIndex = want; route.clear(); nextBeacon = 0; lastPlan = 0; toldPathEnd = false; stepArrived = 0;
            if (want >= 0) {
                V3 gp = targetPos(want); char b[200];
                if (want >= kStepBase) sprintf_s(b, "TARGET s%d step %d (%s) at %s, %.0f m away", stage, want - kStepBase, rt[want - kStepBase].name.c_str(), P(gp).c_str(), FlatDist(pos, gp) / 100);
                else { const StageGoal& g = kStageGoals[want]; sprintf_s(b, "TARGET s%d goal %d (marker %d) at %s, progress %u-%u, %.0f m away", stage, want, g.mark, P(gp).c_str(), g.from, g.to, FlatDist(pos, gp) / 100); }
                Log(b);
                Speak(kind(want) + ", " + Meters(FlatDist(pos, gp)) + " " + Direction(Wrap(atan2f(gp.x - pos.x, gp.z - pos.z) - yaw), flip), false);
            }
        }
        if (goalIndex < 0) continue;
        V3 goalPos = targetPos(goalIndex);

        // A step: once there, its instruction (again every 30 s) until its text finishes it. Steps with no
        // text finish on arrival.
        if (goalIndex >= kStepBase) {
            RtStep& s = rt[goalIndex - kStepBase];
            bool hasText = !s.done.empty();
            // Past it: standing beyond (behind the gate), or, for a written step with no text, at a later one.
            bool past = s.br > 0 && FlatDist(pos, V3{ s.bx, pos.y, s.bz }) < s.br;
            if (s.curated && !hasText && !past)
                for (int i = goalIndex - kStepBase + 1; i < (int)rt.size(); i++)
                    if (rt[i].curated && FlatDist(pos, rt[i].p) < rt[i].radius) past = true;
            if (past) {
                s.finished = true; snd.Play(snd.goal, 0, 1, 1);
                Log("STEP done: " + s.name + " (got past it at " + P(pos) + ")");
                Speak(s.name + " done.", true);
                goalIndex = -1; continue;
            }
            if (FlatDist(pos, goalPos) < s.radius && fabsf(pos.y - goalPos.y) < 400) {
                if (!stepArrived) {
                    stepArrived = now; lastStepSay = now; snd.Play(snd.goal, 0, 1, 1);
                    Log("STEP at " + s.name + " " + P(pos));
                    if (s.isDoor) { doorCheck(goalIndex - kStepBase, false); continue; } // leads on to its key, if one still lies about
                    Speak(s.say, true);
                    if (s.curated && !hasText && s.br <= 0 && !s.fetchKey) { s.finished = true; goalIndex = -1; }
                } else if (now - lastStepSay > 30000) { lastStepSay = now; Speak(s.say, false); }
                if (now - lastLog > 5000) { lastLog = now; Log("POS s" + std::to_string(stage) + " " + P(pos) + " at step " + s.name); }
                // Here: L3 or F8 says it again; holding L3 for 2 s, or F6, skips the step (already done, or the
                // game went another way).
                DWORD fgs = 0; GetWindowThreadProcessId(GetForegroundWindow(), &fgs); bool fo = fgs == GetCurrentProcessId();
                bool f6 = fo && (GetAsyncKeyState(VK_F6) & 0x8000), f8 = fo && (GetAsyncKeyState(VK_F8) & 0x8000);
                bool l3h = (gPadButtons & 0x0040) != 0;
                if (l3h && !l3Was) l3Down = now;
                bool skip = (f6 && !keyWas[1]) || (l3h && l3Down && now - l3Down > 2000);
                if (skip) {
                    l3Down = 0; s.finished = true; goalIndex = -1;
                    Log("STEP skipped: " + s.name); Speak("Skipped " + s.name + ".", true);
                } else if ((f8 && !keyWas[3]) || (!l3h && l3Was && l3Down && now - l3Down < 2000)) { lastStepSay = now; Speak(s.say, true); }
                if (!l3h) l3Down = 0;
                keyWas[1] = f6; keyWas[3] = f8; l3Was = l3h;
                continue;
            }
            if (stepArrived && FlatDist(pos, goalPos) > s.radius + 500) {
                // Walked off. A key spot that's one of several (the DLC's puzzle layouts put a key in one of two or
                // three places): it wasn't here, so the next place. Otherwise guide back and say it again there.
                int others = 0; for (auto& r : rt) if (&r != &s && r.keyId == s.keyId && s.keyId >= 0 && !effDone(r)) others++;
                if (others) { s.finished = true; goalIndex = -1; Log("KEY " + s.name + " not at " + P(s.p) + ", trying its other places"); }
                stepArrived = 0;
            }
        } else {
            // Arrived at a goal: items within 1.5 m (you need to be at them to pick them up), the destination within 3 m.
            const StageGoal& G = kStageGoals[goalIndex];
            bool item = G.mark != 0;
            if (FlatDist(pos, goalPos) < (item ? 150 : 300) && fabsf(pos.y - goalPos.y) < 400) {
                if (!isVisited(goalIndex)) {
                    visited.push_back(goalIndex); snd.Play(snd.goal, 0, 1, 1);
                    Speak(item ? kind(goalIndex) + " here" : "Objective reached", true);
                    Log("GUIDE " + kind(goalIndex) + " reached at " + P(pos)); goalOverride = -1;
                }
                continue;
            }
        }

        // Route: planned again every 8 s, when off it, or when not getting closer for 6 s.
        float dNext = nextBeacon < (int)route.size() ? FlatDist(pos, route[nextBeacon]) : 1e30f;
        if (dNext < bestDist - 50) { bestDist = dNext; bestDistTick = now; }
        bool stuck = now - bestDistTick > 6000;
        if (route.empty() || now - lastPlan > 8000 || dNext > 1500 || stuck) {
            lastPlan = now; bestDist = 1e30f; bestDistTick = now;
            std::vector<V3> pts; bool partial = false;
            routeCells.clear();
            if (!mesh.cells.empty()) {
                int a = FindCell(mesh, pos), b = FindCell(mesh, goalPos);
                if (a >= 0 && b >= 0) {
                    auto cells = AStar(mesh, a, b, &partial);
                    // 0.13: where the route has to go up or down a wall (no way round), so it can be said there.
                    climbs.clear();
                    for (size_t k = 0; k < cells.size(); k++)
                        if (mesh.steep[cells[k]] && (k == 0 || !mesh.steep[cells[k - 1]])) {
                            V3 at = k > 0 ? mesh.cells[cells[k - 1]].c : mesh.cells[cells[k]].c;
                            float rise = 0; size_t e = k; while (e < cells.size() && mesh.steep[cells[e]]) e++;
                            if (e < cells.size()) rise = mesh.cells[cells[e]].c.y - at.y;
                            climbs.push_back({ at.x, rise, at.z }); // y holds the rise
                        }
                    // 0.18: the ladders and dives on the route (bridges between cells with no mesh link). Their
                    // rise goes in y as for walls; dives are marked with a rise of exactly -0.5 cm.
                    for (size_t k = 0; k + 1 < cells.size(); k++) {
                        bool linked = false; const Cell& cc = mesh.cells[cells[k]];
                        for (int j = 0; j < cc.nl; j++) if (mesh.links[cc.l0 + j].to == cells[k + 1]) linked = true;
                        if (linked || cells[k] >= (int)mesh.bridgesFrom.size()) continue;
                        for (int bi : mesh.bridgesFrom[cells[k]]) if (mesh.bridges[bi].to == cells[k + 1]) {
                            const Bridge& br = mesh.bridges[bi];
                            climbs.push_back({ br.a.x, br.kind == 1 ? -0.5f : br.b.y - br.a.y, br.a.z });
                        }
                    }
                    if (!climbs.empty()) Log("ROUTE has " + std::to_string(climbs.size()) + " climb, ladder, dive or drop point(s), first at " + P(climbs[0]));
                    routeCells = cells;
                    if (shutJustMarked) {
                        shutJustMarked = false;
                        // Other prompts seen right here lately (a "Jump in" beside the clanging door).
                        std::string others;
                        for (auto& s : seenPrompts) {
                            std::string low = s.text; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
                            if (FlatDist(s.p, pos) < 600 && now - s.last < 60000 && low != "push" && others.find(s.text) == std::string::npos) others += (others.empty() ? "" : ", ") + s.text;
                        }
                        if (cells.empty() || partial) {
                            Shut s = shuts.back(); shuts.pop_back();
                            for (int c : s.cells) mesh.blocked[c] = 0;
                            routeCells.clear(); cells.clear(); partial = false;
                            std::string say = "This way won't open, and there's no other way round on the map." + (others.empty() ? std::string(" Try the action button here, or look for a ledge or window.") : " Prompts seen here: " + others + ". Try those.");
                            Log("GUIDE shut: no way round, freed again. " + say); Speak(say, true);
                            cells = AStar(mesh, a, b, &partial); routeCells = cells; // the old way back again
                        } else {
                            std::string say = "This way won't open. New beacons lead round it." + (others.empty() ? std::string() : " " + others + " was also offered here.");
                            Log("GUIDE shut: going round, " + std::to_string(cells.size()) + " cells. " + say); Speak(say, true);
                        }
                    }
                    if (!cells.empty()) {
                        // A partial path ends at the nearest point of the player's part of the mesh; the last leg
                        // to the objective is a straight line (through a door, up a ladder...).
                        V3 end = partial ? mesh.cells[cells.back()].c : goalPos;
                        pts = Funnel(mesh, cells, pos, end);
                        if (partial) pts.push_back(goalPos);
                    }
                }
            }
            bool straight = pts.empty();
            if (straight) pts = { pos, goalPos };
            if (partial && !routePartial) {
                float rest = FlatDist(pts[pts.size() - 2], goalPos);
                Log("ROUTE partial: the mesh doesn't join here; last " + std::to_string((int)(rest / 100)) + " m in a straight line");
            }
            routePartial = partial;
            // Beacons: every corner, and every 5 m along the way; none within 1.5 m of the player. Back from being
            // off the path (0.11), the first 15 m get one every 2 m, to lead you back closely.
            route.clear(); routeOrigin = pos;
            float along = 0;
            for (size_t i = 1; i < pts.size(); i++) {
                V3 a = pts[i - 1], b = pts[i]; float d = FlatDist(a, b);
                bool lastLeg = partial && i + 1 == pts.size(); // the straight last leg of a partial route: no beacons inside walls
                for (float t = 0; !lastLeg && d > 1;) {
                    float step = denseReturn && along + t < 1500 ? 200.f : 500.f;
                    t += step; if (t >= d - 100) break;
                    route.push_back({ a.x + (b.x - a.x) * t / d, a.y + (b.y - a.y) * t / d, a.z + (b.z - a.z) * t / d });
                }
                if (route.empty() || FlatDist(route.back(), b) > 150) route.push_back(b);
                along += d;
            }
            denseReturn = false;
            // Each beacon's place along the route: the path cell it lies in (or the nearest path cell centre).
            beaconAlong.assign(route.size(), -1);
            if (!routeCells.empty())
                for (size_t k = 0; k < route.size(); k++) {
                    int best = -1; float bd = 1e30f;
                    for (size_t c = 0; c < routeCells.size(); c++) {
                        const Cell& cc = mesh.cells[routeCells[c]];
                        if (Inside(mesh, cc, route[k]) && fabsf(cc.c.y - route[k].y) < 300) { best = (int)c; break; }
                        float d = FlatDist(cc.c, route[k]); if (d < bd) { bd = d; best = (int)c; }
                    }
                    beaconAlong[k] = best;
                }
            nextBeacon = 0;
            while (nextBeacon + 1 < (int)route.size() && FlatDist(pos, route[nextBeacon]) < 150) nextBeacon++;
            float total = 0; for (size_t i = 1; i < pts.size(); i++) total += FlatDist(pts[i - 1], pts[i]);
            char b[160]; sprintf_s(b, "ROUTE %s, %d beacons, %.0f m, from %s", straight ? "straight line (no mesh path)" : "on nav mesh", (int)route.size(), total / 100, P(pos).c_str()); Log(b);
        }
        // Reaching beacons (and skipping one that's behind when the one after is closer). 0.14: only once the
        // player is that far along the route's cells, so nothing counts through a closed gate or a wall.
        int playerAlong = -1;
        if (!routeCells.empty()) {
            int pc = FindCell(mesh, pos);
            for (size_t c = 0; c < routeCells.size(); c++) if (routeCells[c] == pc) playerAlong = (int)c;
        }
        auto farEnough = [&](int k) { return playerAlong < 0 || k >= (int)beaconAlong.size() || beaconAlong[k] < 0 || playerAlong >= beaconAlong[k] - 1; };
        while (nextBeacon < (int)route.size()) {
            const V3& bp = route[nextBeacon];
            bool reached = FlatDist(pos, bp) < 200 && fabsf(pos.y - bp.y) < 300 && farEnough(nextBeacon);
            bool passed = nextBeacon + 1 < (int)route.size() && FlatDist(pos, route[nextBeacon + 1]) < FlatDist(bp, route[nextBeacon + 1]) && FlatDist(pos, bp) < 400 && farEnough(nextBeacon);
            if (!reached && !passed) break;
            nextBeacon++; bestDist = 1e30f; bestDistTick = now;
            if (nextBeacon < (int)route.size()) snd.Play(snd.chime, 0, 0.7f, 1);
            if (routePartial && nextBeacon == (int)route.size() - 1 && !toldPathEnd) {
                toldPathEnd = true;
                float rest = FlatDist(pos, goalPos), dy = goalPos.y - pos.y;
                std::string hint = dy > 250 ? " It's above you: look for stairs, a ladder or something to climb." : dy < -250 ? " It's below you: look for stairs, a ladder or a ledge to drop from." : " Look for a door or a way through.";
                Speak("The path ends here. Objective " + Meters(rest) + " " + Direction(Wrap(atan2f(goalPos.x - pos.x, goalPos.z - pos.z) - yaw), flip) + "." + hint, true);
            }
        }
        for (size_t k = 0; k < climbs.size(); k++) {
            if (FlatDist(pos, climbs[k]) >= 300) continue;
            bool told = false; for (auto& c : climbsTold) if (FlatDist(c.first, climbs[k]) < 300 && now - c.second < 60000) told = true;
            if (!told) {
                climbsTold.push_back({ climbs[k], now }); if (climbsTold.size() > 50) climbsTold.erase(climbsTold.begin());
                float rise = climbs[k].y;
                bool ladder = false;
                for (auto& o : kStageObjects) if (o.stage == stage && o.kind == 0 && FlatDist(V3{ o.x, o.y, o.z }, climbs[k]) < 150) ladder = true;
                if (rise == -0.5f) Speak("Jump in here: face ahead and press the action button, A or F.", true);
                else if (ladder) Speak(std::string("Ladder here, ") + Meters(fabsf(rise)) + (rise > 0 ? " up" : " down") + ". Face it and press the action button, A or F, to climb.", true);
                else Speak(rise > 0 ? "Climb here, " + Meters(rise) + " up. Look for a Climb or Jump prompt, or boost your partner."
                               : "Drop here, " + Meters(-rise) + " down. Look for a Jump down prompt.", true);
                Log("GUIDE climb point " + P(pos) + ", rise " + std::to_string((int)rise));
            }
        }
        if (nextBeacon >= (int)route.size()) continue;
        const V3& B = route[nextBeacon];
        float rel = Wrap(atan2f(B.x - pos.x, B.z - pos.z) - yaw); // > 0: beacon toward +X (the player's left, see Direction)
        float dist = FlatDist(pos, B);

        // Off the path (0.11): more than 4 m from the line between the last beacon and the next two, for 1.5 s.
        {
            auto segDist = [](const V3& p, const V3& a, const V3& b) {
                float dx = b.x - a.x, dz = b.z - a.z, l2 = dx * dx + dz * dz;
                float t = l2 > 0 ? ((p.x - a.x) * dx + (p.z - a.z) * dz) / l2 : 0; t = t < 0 ? 0 : t > 1 ? 1 : t;
                float x = a.x + dx * t - p.x, z = a.z + dz * t - p.z; return sqrtf(x * x + z * z);
            };
            V3 prevPt = nextBeacon > 0 ? route[nextBeacon - 1] : routeOrigin;
            float off = segDist(pos, prevPt, B);
            if (nextBeacon + 1 < (int)route.size()) off = fminf(off, segDist(pos, B, route[nextBeacon + 1]));
            if (off > 400) {
                if (!offSince) offSince = now;
                if (now - offSince > 1500) {
                    offSince = 0; denseReturn = true; lastPlan = 0; // planned again next tick, with close beacons
                    if (now - lastOffSpeech > 8000) { lastOffSpeech = now; snd.Play(snd.edge, 0, 0.8f, 1); Speak("Off the path. New beacons lead back.", true); }
                    Log("GUIDE off the path by " + std::to_string((int)(off / 100)) + " m");
                    continue;
                }
            } else offSince = 0;
        }
        // Blocked (0.11): pushing the stick or movement keys for 2.5 s without getting anywhere.
        if (pushing) { if (!pushSince) pushSince = now; } else pushSince = 0;
        // 0.18: a way that won't open. Two "Blocked" at the same spot within 90 s, or the same Push prompt four
        // times there without getting further along the route (a door that clangs), marks the route's cells
        // just ahead as shut for 10 minutes and plans round them. Doors that offer Open always open, so they
        // never count. If there's no way round, the cells are freed again and the prompts seen there are said.
        auto shutAhead = [&](const char* why) {
            if (mesh.cells.empty() || routeCells.empty()) return;
            int from = playerAlong >= 0 ? playerAlong + 1 : 0;
            std::vector<int> cells;
            for (int c = from; c < (int)routeCells.size(); c++) {
                const Cell& cc = mesh.cells[routeCells[c]];
                if (FlatDist(cc.c, pos) > 400) { if (!cells.empty()) break; else continue; }
                cells.push_back(routeCells[c]);
            }
            if (cells.empty()) return;
            for (auto& s : shuts) if (FlatDist(s.p, pos) < 300) return; // already shut here
            if (mesh.blocked.size() != mesh.cells.size()) mesh.blocked.assign(mesh.cells.size(), 0);
            for (int c : cells) mesh.blocked[c] = 1;
            shuts.push_back({ pos, now + 600000, cells });
            shutJustMarked = true; lastPlan = 0; route.clear();
            Log("GUIDE shut at " + P(pos) + " (" + why + "): " + std::to_string(cells.size()) + " cells, planning round");
        };
        // Shut places expire.
        for (size_t i = 0; i < shuts.size();) {
            if (now > shuts[i].until) { for (int c : shuts[i].cells) if (c < (int)mesh.blocked.size()) mesh.blocked[c] = 0; shuts.erase(shuts.begin() + i); continue; }
            i++;
        }
        // The same door prompt again and again here, with no progress along the route.
        if (now - lastShutCheck > 1000) {
            lastShutCheck = now;
            for (auto& s : seenPrompts) {
                if (s.along < 0) s.along = playerAlong;
                std::string low = s.text; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
                bool doorish = low == "push" || low == "ram" || low == "kick";
                if (doorish && s.count >= 4 && now - s.last < 15000 && FlatDist(pos, s.p) < 400 && playerAlong <= s.along + 1) {
                    shutAhead(("the " + s.text + " prompt " + std::to_string(s.count) + " times").c_str());
                    s.count = 0;
                }
            }
            seenPrompts.erase(std::remove_if(seenPrompts.begin(), seenPrompts.end(), [&](const SeenPrompt& s) { return now - s.last > 60000; }), seenPrompts.end());
        }
        if (pushSince && now - pushSince > 2500 && now - lastMoveTick > 2500 && now - lastBlocked > 6000) {
            lastBlocked = now; lastPlan = 0;
            int nearCount = 0; for (auto& b : blockedEvents) if (FlatDist(b.first, pos) < 400 && now - b.second < 90000) nearCount++;
            blockedEvents.push_back({ pos, now }); if (blockedEvents.size() > 20) blockedEvents.erase(blockedEvents.begin());
            bool openHere = false; for (auto& s : seenPrompts) if (FlatDist(s.p, pos) < 400 && now - s.last < 20000 && (s.text == "Open" || s.text == "open")) openHere = true;
            if (nearCount >= 1 && !openHere) shutAhead("blocked twice here");
            if (now - lastPromptTick < 10000) {
                // 0.14: a prompt is up here, so the way on is probably through it (a gate to push, a door).
                std::string low = lastPrompt; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
                Speak("Blocked. " + lastPrompt + " is here: tap the action button, again and again if it doesn't work at once." +
                      (low == "push" ? " Your partner has to push with you." : ""), true);
            } else
            Speak("Blocked. Beacon " + Direction(rel, flip) + ", " + Meters(dist) + ". Press L3 to face it.", true);
            Log("GUIDE blocked at " + P(pos));
        }
        // Wrong way (0.11): walking away from the beacon (more than 110 degrees off) for 3 s.
        {
            float mv = sqrtf(moved.x * moved.x + moved.z * moved.z);
            float heading = atan2f(moved.x, moved.z), toB = atan2f(B.x - pos.x, B.z - pos.z);
            bool wrong = mv > 100 && fabsf(Wrap(heading - toB)) > 1.92f && dist > 300;
            if (wrong) { if (!wrongSince) wrongSince = now; } else wrongSince = 0;
            if (wrongSince && now - wrongSince > 3000 && now - lastWrongWay > 10000) {
                lastWrongWay = now; wrongSince = 0;
                Speak("Wrong way. Beacon " + Direction(rel, flip) + ".", true);
                Log("GUIDE wrong way");
            }
        }
        // Standing still (0.11): after 20 s without moving, where the beacon is, every 20 s.
        if (now - lastMoveTick > 20000 && now - lastIdleHint > 20000 && !pushing) {
            lastIdleHint = now;
            Speak("Beacon " + std::to_string(nextBeacon + 1) + " of " + std::to_string(route.size()) + ", " + Meters(dist) + " " + Direction(rel, flip), false);
        }

        // The ping: from the beacon's side, higher ahead, lower behind, quieter far away.
        DWORD interval = dist < 300 ? 450 : dist < 800 ? 700 : 1000;
        if (pingOn && now - lastPing > interval) {
            lastPing = now;
            float pan = -sinf(rel); if (flip) pan = -pan;
            float pitch = fabsf(rel) < 0.35f ? 1.25f : fabsf(rel) > 2.0f ? 0.7f : 1.0f;
            float vol = dist < 300 ? 1.0f : fmaxf(0.25f, 1.0f - (dist - 300) / 4000);
            snd.Play(snd.ping, pan, vol, pitch);
        }

        // Controls (0.10): L3 (or F5) snaps you to face the next beacon at once and says where it is. The snap
        // writes the player's rotation (uCoord mQuat, +40h: a turn about the up axis); if the game puts it back,
        // the stick turns you instead until you face it. F6 next target, F7 ping on/off, F8 objective.
        WORD btn = gPadButtons; bool l3 = (btn & 0x0040) != 0;
        DWORD fg = 0; GetWindowThreadProcessId(GetForegroundWindow(), &fg); bool focus = fg == GetCurrentProcessId();
        bool keys[4]; static const int vk[4] = { VK_F5, VK_F6, VK_F7, VK_F8 };
        for (int k = 0; k < 4; k++) keys[k] = focus && (GetAsyncKeyState(vk[k]) & 0x8000);
        bool press = (l3 && !l3Was) || (keys[0] && !keyWas[0]);
        if (press) {
            float want = atan2f(B.x - pos.x, B.z - pos.z);
            float nq[4] = { 0, sinf(want / 2), 0, cosf(want / 2) };
            bool wrote = SafeCopy((void*)(player + 0x40), nq, 16); // the player object is ordinary game data
            snapCheck = wrote ? now : 0; snapWant = want;
            char b[160]; sprintf_s(b, "Beacon %d of %d, %s", nextBeacon + 1, (int)route.size(), Meters(dist).c_str());
            Speak(b, true);
            Log(std::string("SNAP to ") + P(B) + (wrote ? "" : " failed to write"));
        }
        // 200 ms after a snap: did it stay? If not, turn with the stick (up to 3 seconds).
        if (snapCheck && now - snapCheck > 200) {
            float err = fabsf(Wrap(yaw - snapWant));
            if (err < 0.17f) Log("SNAP held");
            else { Log("SNAP undone by the game (" + std::to_string((int)(err * 57.3f)) + " degrees off): turning with the stick"); turnUntil = now + 3000; turnStart = now; turnStartRel = fabsf(rel); turnChecked = false; }
            snapCheck = 0;
        }
        bool hold = turnUntil > now && fabsf(rel) > 0.1f;
        if (!hold && turnUntil) { injectRX = 0; injectLX = 0; turnUntil = 0; }
        if (hold && realXGet) {
            // Turn: push the stick toward the beacon until within 6 degrees.
            float a = rel; bool toLeft = a > 0; if (flip) toLeft = !toLeft;
            int push = fabsf(a) < 0.1f ? 0 : (int)(32767 * fminf(1.f, fmaxf(0.35f, fabsf(a) / 1.2f)));
            int v = (toLeft ? -push : push) * turnSign;
            injectRX = turnStick == 0 ? v : 0; injectLX = turnStick == 1 ? v : 0;
            // Check the direction once: after 600 ms the angle should have shrunk.
            if (!turnChecked && now - turnStart > 600 && turnStartRel > 0.5f) {
                turnChecked = true;
                if (fabsf(rel) > turnStartRel + 0.15f) { turnSign = -turnSign; Log("TURN going the wrong way: TurnSign now " + std::to_string(turnSign)); WritePrivateProfileStringW(L"Beacons", L"TurnSign", turnSign > 0 ? L"1" : L"-1", iniPath.c_str()); }
                else if (fabsf(fabsf(rel) - turnStartRel) < 0.05f) { turnStick = 1 - turnStick; Log("TURN no effect: trying the " + std::string(turnStick ? "left" : "right") + " stick"); WritePrivateProfileStringW(L"Beacons", L"TurnStick", turnStick ? L"1" : L"0", iniPath.c_str()); }
                else Log("TURN works: " + std::string(turnStick ? "left" : "right") + " stick, sign " + std::to_string(turnSign));
                turnStart = now; turnStartRel = fabsf(rel);
            }
        }
        if (keys[1] && !keyWas[1] && goalIndex >= kStepBase) {
            // F6 on a step: skip it.
            rt[goalIndex - kStepBase].finished = true;
            Log("STEP skipped: " + rt[goalIndex - kStepBase].name); Speak("Skipped " + rt[goalIndex - kStepBase].name + ".", true);
            goalIndex = -1;
        } else if (keys[1] && !keyWas[1]) {
            // F6: the next target of this area: its items, then its destinations.
            std::vector<int> all = items; all.insert(all.end(), goals.begin(), goals.end());
            if (!all.empty()) {
                auto it = std::find(all.begin(), all.end(), goalIndex);
                goalOverride = (it == all.end() || it + 1 == all.end()) ? all.front() : *(it + 1);
                const StageGoal& g = kStageGoals[goalOverride]; V3 gp{ g.x, g.y, g.z };
                int n = (int)(std::find(all.begin(), all.end(), goalOverride) - all.begin()) + 1;
                Speak(kind(goalOverride) + ", " + std::to_string(n) + " of " + std::to_string(all.size()) + ", " + Meters(FlatDist(pos, gp)), true);
            }
        }
        if (keys[2] && !keyWas[2]) { pingOn = !pingOn; Speak(pingOn ? "Beacon sound on" : "Beacon sound off", true); WritePrivateProfileStringW(L"Beacons", L"Ping", pingOn ? L"1" : L"0", iniPath.c_str()); }
        if (keys[3] && !keyWas[3]) {
            float gd = FlatDist(pos, goalPos);
            Speak(kind(goalIndex) + ", " + Meters(gd) + " " + Direction(Wrap(atan2f(goalPos.x - pos.x, goalPos.z - pos.z) - yaw), flip) + ", beacon " + std::to_string(nextBeacon + 1) + " of " + std::to_string(route.size()), true);
        }
        l3Was = l3; for (int k = 0; k < 4; k++) keyWas[k] = keys[k];

        if (now - lastLog > 5000) {
            lastLog = now;
            char b[300]; sprintf_s(b, "POS s%d %s yaw %.0f, goal %d at %s (%.0f m), beacon %d/%d at %s (%.1f m, %.0f deg)", stage, P(pos).c_str(), yaw * 57.3f,
                goalIndex, P(goalPos).c_str(), FlatDist(pos, goalPos) / 100, nextBeacon + 1, (int)route.size(), P(B).c_str(), dist / 100, rel * 57.3f);
            Log(b);
        }
    }
}
static void Start() { CloseHandle(CreateThread(nullptr, 0, GuideWorker, nullptr, 0, nullptr)); }

} // namespace beacon
