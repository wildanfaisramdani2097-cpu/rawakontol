#include "common.h"
#include <MinHook.h>
#include <mmsystem.h>
#include <fstream>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <algorithm>

// Alamat GTA SA 1.0 US (diverifikasi versinya di main.cpp). Semua hanya DIBACA.
template<class T> static T& At(uintptr_t a) { return *reinterpret_cast<T*>(a); }
struct Pool { uint8_t* objects; uint8_t* flags; int size; };
constexpr int PED_SIZE = 0x7C4, MAX_FX = 8;

static V3 operator-(V3 a, V3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }

static V3 PedPos(uint8_t* p) {
    uint8_t* m = At<uint8_t*>((uintptr_t)p + 0x14);
    return m ? At<V3>((uintptr_t)m + 0x30) : At<V3>((uintptr_t)p + 0x4);
}
static bool IsDead(uint8_t* p) {
    int state = At<int>((uintptr_t)p + 0x530);
    return At<float>((uintptr_t)p + 0x540) <= 0.f || state == 54 || state == 55;
}
// Pool generation is retained so a recycled SA-MP ped is never animated.
struct Fx { V3 pos; float age; int type; bool live; uint8_t* victim; uint8_t generation; bool pose; int bones; alignas(16) uint8_t matrices[64*64]; };
static bool ValidVictim(const Fx& f) {
    if (!f.victim) return false;
    Pool* pool=At<Pool*>(0xB74490);
    if (!pool || !pool->objects || !pool->flags || pool->size<=0 || pool->size>512) return false;
    uintptr_t delta=(uintptr_t)f.victim-(uintptr_t)pool->objects;
    if (delta >= (uintptr_t)pool->size*PED_SIZE || delta%PED_SIZE) return false;
    uint8_t flag=pool->flags[delta/PED_SIZE];
    return !(flag&0x80) && flag==f.generation;
}
static Fx fxs[MAX_FX];
struct Step { V3 pos; float age; };
static Step steps[64]; static int stepNext;
static V3 PedBone(uint8_t*, unsigned);
static struct { uint8_t flag; bool alive; float hit; V3 pos; } seen[512];
static float shotAge = 99;
static int deaths, mineCount;                 // penghitung diagnosa
static uint8_t* lastPlayer;
static std::vector<char> wav;
static float bannerTime, density = 1.f, clockT;

static void Play(int type) {
    if (!cfg.sound) return;
    PlaySoundA(nullptr, nullptr, 0);   // hentikan dulu sebelum buffer diubah
    std::ifstream f(assetDir + "fx" + std::to_string(type < 4 ? type + 1 : 4) + ".wav", std::ios::binary);
    wav.assign(std::istreambuf_iterator<char>(f), {});
    if (wav.size() <= 44) return;
    for (size_t i = 44; i + 1 < wav.size(); i += 2) {
        int16_t s; memcpy(&s, &wav[i], 2); s = (int16_t)(s * cfg.volume); memcpy(&wav[i], &s, 2);
    }
    PlaySoundA(wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

static void Spawn(V3 p, int type, uint8_t* victim = nullptr) {
    int slot = 0;
    for (int i = 0; i < MAX_FX; ++i) {
        if (!fxs[i].live) { slot = i; break; }
        if (fxs[i].age > fxs[slot].age) slot = i;
    }
    Fx& f=fxs[slot]; f.pos=p; f.age=0; f.type=type; f.live=true; f.victim=victim; f.pose=false; f.bones=0; f.generation=0;
    Pool* pool=At<Pool*>(0xB74490);
    if (victim && pool && pool->objects && pool->flags) {
        uintptr_t d=(uintptr_t)victim-(uintptr_t)pool->objects;
        if (d<(uintptr_t)std::min(pool->size,512)*PED_SIZE && d%PED_SIZE==0) f.generation=pool->flags[d/PED_SIZE];
        else f.victim=nullptr;
    }
    Play(type);
}

void PreviewEffect(int type) {
    uint8_t* me = At<uint8_t*>(0xB6F5F0);
    if (!me) return;
    uint8_t* m = At<uint8_t*>((uintptr_t)me + 0x14);
    V3 p = PedPos(me);
    if (m) { V3 f = At<V3>((uintptr_t)m + 0x10); p = p + V3{f.x * 5, f.y * 5, 0}; }
    Spawn(p, type);
}

static int PickFx() {
    if (!cfg.randomFav || !cfg.favorites) return cfg.fx;
    int list[FX_COUNT], n = 0;
    for (int i = 0; i < FX_COUNT; ++i) if (cfg.favorites & (1 << i)) list[n++] = i;
    return n ? list[rand() % n] : cfg.fx;
}

void UpdateEffects(float dt) {
    clockT += dt;
    density = (cfg.quality==0 ? .35f : cfg.quality==1 ? .65f : 1.f) * (dt > 1.f / 45 ? .65f : 1.f);   // otomatis kurangi partikel jika FPS turun
    uint8_t* me = At<uint8_t*>(0xB6F5F0);
    Pool* pool = At<Pool*>(0xB74490);
    if (me != lastPlayer || !me || !pool) {  // respawn / reconnect / muat ulang
        lastPlayer = me; memset(seen, 0, sizeof seen);
        for (auto& f : fxs) f.live = false;
        for (auto& s : steps) s.age = 99;
        if (!me || !pool) return;
    }
    // SA-MP sering tidak mengisi "penyerang terakhir", jadi dicatat juga siapa yang kita tembak
    bool firing = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !ImGui::GetIO().MouseDrawCursor;
    shotAge = firing ? 0 : shotAge + dt;
    V3 mine_pos = PedPos(me);
    uint8_t* mat = At<uint8_t*>((uintptr_t)me + 0x14);
    V3 fwd = mat ? At<V3>((uintptr_t)mat + 0x10) : V3{0, 1, 0};
    auto aimed = [&](V3 q) {                      // musuh di depan pemain, maks. 60 m
        float x = q.x - mine_pos.x, y = q.y - mine_pos.y, l = sqrtf(x*x + y*y);
        return l < 60 && (l < 2 || (x*fwd.x + y*fwd.y) / l > .9f);
    };
    auto kill = [&](V3 at, bool mine, uint8_t* victim = nullptr) {
        ++deaths; if (mine) ++mineCount;
        if (cfg.enabled && (mine || !cfg.onlyMine)) { Spawn(at, PickFx(), victim); bannerTime = 1.8f; }
    };
    for (int i = 0; i < pool->size && i < 512; ++i) {
        auto& e = seen[i];
        uint8_t flag = pool->flags[i];
        uint8_t* p = pool->objects + i * PED_SIZE;
        bool gone = (flag & 0x80) || p == me || (e.alive && e.flag != flag);
        if (gone) {                               // server FFA kadang langsung menghapus korban
            if (e.alive && e.hit < .8f) kill(e.pos, true);
            e.alive = false;
            if ((flag & 0x80) || p == me) continue;
        }
        V3 now = PedPos(p);
        bool dead = IsDead(p);
        if (!e.alive) e.hit = 99;
        float x = now.x - e.pos.x, y = now.y - e.pos.y;
        if (e.alive && e.hit < .8f && !dead && x*x + y*y > 225) {   // langsung respawn di tempat lain
            kill(e.pos, true); e.hit = 99;
        }
        e.hit = (shotAge < .25f && aimed(now)) ? 0 : e.hit + dt;
        if (e.alive && dead) kill(now, At<uint8_t*>((uintptr_t)p + 0x764) == me || e.hit < 2.f, p);
        e.flag = flag; e.alive = !dead; e.pos = now;
    }
    // Alternating feet use animated ankle positions, not distance from a fixed origin.
    static V3 lastFeet[2]{}; static float since[2]={99,99};
    const unsigned footIds[2]={43,53};
    for(int j=0;j<2;j++) {
        since[j]+=dt; V3 foot=PedBone(me,footIds[j]);
        V3 delta=foot-lastFeet[j]; float d2=delta.x*delta.x+delta.y*delta.y;
        if(cfg.steps && d2>.16f && d2<16.f && since[j]>.15f) {
            steps[stepNext++%64]={{foot.x,foot.y,foot.z-.08f},0}; since[j]=0;
        }
        lastFeet[j]=foot;
    }
}

// ===== Render 3D asli: RenderWare Immediate Mode (ada kedalaman, tertutup tembok) =====
struct Vtx { V3 p, n; uint32_t c; float u, v; };       // RxObjSpace3DVertex (36 byte)
static_assert(sizeof(Vtx) == 36, "vertex");
struct Batch { std::vector<Vtx> v; std::vector<uint16_t> i; };
static Batch solid, fade, glow;

static V3 operator*(V3 a, float s) { return {a.x*s, a.y*s, a.z*s}; }
static V3 Cross(V3 a, V3 b) { return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x}; }
static V3 Norm(V3 a) { float l = sqrtf(a.x*a.x+a.y*a.y+a.z*a.z); return l > 1e-5f ? a * (1/l) : V3{0,0,1}; }

static uint32_t Rgb(float r, float g, float b, float a) {
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    return ((uint32_t)(a*255) << 24) | ((uint32_t)(r*255) << 16) | ((uint32_t)(g*255) << 8) | (uint32_t)(b*255);
}
static uint32_t Col(float a, float hue = 0) {
    a=std::clamp(a*cfg.intensity,0.f,1.f);
    float r = cfg.color[0], g = cfg.color[1], b = cfg.color[2];
    if (cfg.rainbow) ImGui::ColorConvertHSVtoRGB(fmodf(clockT*.25f + hue, 1.f), .8f, 1.f, r, g, b);
    return Rgb(r, g, b, a);
}
static void Rs(int state, int value) {
    using Fn = int(__cdecl*)(int, void*);
    uintptr_t engine = At<uintptr_t>(0xC97B24);
    At<Fn>(engine + 0x20)(state, (void*)(intptr_t)value);
}
static void Flush(Batch& b) {
    using Transform = void*(__cdecl*)(Vtx*, unsigned, void*, unsigned);
    using Render = int(__cdecl*)(int, uint16_t*, int);
    using End = int(__cdecl*)();
    if (b.v.empty()) return;
    bool opaque = &b == &solid;
    Rs(1, 0); Rs(6, 1); Rs(8, opaque ? 1 : 0); Rs(12, 1); Rs(7, 2); Rs(10, 5); Rs(11, &b == &glow ? 2 : 6); Rs(20, 1);
    if (((Transform)0x7EF450)(b.v.data(), (unsigned)b.v.size(), nullptr, 0)) {
        ((Render)0x7EF550)(3, b.i.data(), (int)b.i.size());
        ((End)0x7EF520)();
    }
    Rs(8, 1); Rs(11, 6); Rs(20, 2);
    b.v.clear(); b.i.clear();
}
static V3 lampPos{0, 0, -1000};              // sumber cahaya efek yang sedang digambar
static float Dot(V3 a, V3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
// pencahayaan per vertex: cahaya utama, pantulan, kilap, dan cahaya api dari lampPos
static uint32_t Lit(uint32_t col, V3 p, V3 n) {
    static const V3 sun = Norm({.45f, .3f, .84f});
    V3 to = lampPos - p; float dist = sqrtf(Dot(to, to));
    float diff = Dot(n, sun) * .5f + .5f, spec = powf(fmaxf(0, Dot(n, sun)), 16) * 70;
    float fire = fmaxf(0, Dot(n, Norm(to))) * fmaxf(0, 1 - dist / 4) * (.85f + .15f * sinf(clockT*17));
    auto ch = [&](int shift, float warm) {
        float v = ((col >> shift) & 255) * (.3f + .7f * diff * diff) + spec + fire * warm;
        return (uint32_t)(v > 255 ? 255 : v) << shift;
    };
    return (col & 0xFF000000) | ch(16, 190) | ch(8, 75) | ch(0, 15);
}
static void Put(Batch& o, V3 p, V3 n, uint32_t c) {
    o.i.push_back((uint16_t)o.v.size());
    o.v.push_back({p, n, &o == &solid ? Lit(c, p, n) : c, 0, 0});
}
static void TriN(Batch& o, V3 a, V3 na, uint32_t ca, V3 b, V3 nb, uint32_t cb, V3 c, V3 nc, uint32_t cc) {
    if (o.v.size() > 1500) Flush(o);
    Put(o, a, na, ca); Put(o, b, nb, cb); Put(o, c, nc, cc);
}
static void Tri(Batch& o, V3 a, V3 b, V3 c, uint32_t col) {
    V3 n = Norm(Cross(b - a, c - a));
    TriN(o, a, n, col, b, n, col, c, n, col);
}
static void Quad(Batch& o, V3 a, V3 b, V3 c, V3 d, uint32_t col) { Tri(o, a, b, c, col); Tri(o, a, c, d, col); }
// permukaan halus: P(i,j) mengisi titik dan normalnya
template<class F> static void Surface(Batch& o, int nu, int nv, uint32_t col, F P) {
    for (int i = 0; i < nu; ++i) for (int j = 0; j < nv; ++j) {
        V3 a, b, c, d, na, nb, nc, nd;
        P(i, j, a, na); P(i+1, j, b, nb); P(i+1, j+1, c, nc); P(i, j+1, d, nd);
        TriN(o, a, na, col, b, nb, col, c, nc, col);
        TriN(o, a, na, col, c, nc, col, d, nd, col);
    }
}
static void Cone(Batch& o, V3 a, V3 b, float r0, float r1, uint32_t col, int sides = 10) {
    V3 dir = Norm(b - a), u = Norm(Cross(dir, fabsf(dir.z) < .9f ? V3{0,0,1} : V3{1,0,0})), w = Cross(dir, u);
    Surface(o, sides, 1, col, [&](int i, int j, V3& p, V3& n) {
        float an = i * 6.2832f / sides;
        n = u * cosf(an) + w * sinf(an);
        p = (j ? b : a) + n * (j ? r1 : r0);
    });
}
static void Tube(Batch& o, V3 a, V3 b, float r, uint32_t col, int sides = 10) { Cone(o, a, b, r, r, col, sides); }
static void Torus(Batch& o, V3 c, V3 ax, V3 ay, float thick, uint32_t col, int seg = 24, int sides = 8) {
    V3 up = Norm(Cross(ax, ay));
    Surface(o, seg, sides, col, [&](int i, int j, V3& p, V3& n) {
        float a = i * 6.2832f / seg, b = j * 6.2832f / sides;
        V3 ring = ax * cosf(a) + ay * sinf(a);
        n = Norm(ring) * cosf(b) + up * sinf(b);
        p = c + ring + n * thick;
    });
}
static void Ring(V3 c, float r, uint32_t col, float thick = .03f, float rot = 0, Batch& o = glow) {
    Torus(o, c, {cosf(rot)*r, sinf(rot)*r, 0}, {-sinf(rot)*r, cosf(rot)*r, 0}, thick, col, 24, 4);
}
static void Sphere(Batch& o, V3 c, float r, uint32_t col, int seg = 16, int rows = 12) {
    Surface(o, seg, rows, col, [&](int i, int j, V3& p, V3& n) {
        float a = i * 6.2832f / seg, b = -1.5708f + j * 3.1416f / rows;
        n = {cosf(a)*cosf(b), sinf(a)*cosf(b), sinf(b)};
        p = c + n * r;
    });
}
// cahaya/asap lembut yang selalu menghadap kamera, tepinya memudar
static void Soft(Batch& o,V3 c,float r,uint32_t col) {
    uint8_t* m=At<uint8_t*>(0xB6F028+0x14); if(!m)return;
    V3 right=At<V3>((uintptr_t)m),up=At<V3>((uintptr_t)m+0x20),n{0,0,1};
    int seg=cfg.quality==2?48:cfg.quality==1?32:16;
    int rings=cfg.quality==2?10:cfg.quality==1?6:3;
    auto point=[&](float a,float t){return c+(right*cosf(a)+up*sinf(a))*(r*t);};
    auto color=[&](float t){float a=(col>>24)/255.f; float k=1-t*t;return (col&0xFFFFFF)|((uint32_t)(a*k*k*255)<<24);};
    for(int j=0;j<rings;j++)for(int i=0;i<seg;i++){
        float t0=(float)j/rings,t1=(float)(j+1)/rings,a0=i*6.283185f/seg,a1=(i+1)*6.283185f/seg;
        TriN(o,point(a0,t0),n,color(t0),point(a1,t0),n,color(t0),point(a1,t1),n,color(t1));
        TriN(o,point(a0,t0),n,color(t0),point(a1,t1),n,color(t1),point(a0,t1),n,color(t1));
    }
}
static void Spark(V3 c, float r, uint32_t col) { Soft(glow, c, r * 2.5f, col); }
static void Flame(V3 base, float w, float h, float phase, uint32_t col) {
    uint8_t* m = At<uint8_t*>(0xB6F028 + 0x14);
    if (!m) return;
    V3 right = At<V3>((uintptr_t)m), n{0,0,1};
    V3 mid = base + V3{0,0,h*.45f} + right * (sinf(clockT*7 + phase) * w * .5f);
    V3 tip = base + V3{0,0,h} + right * (sinf(clockT*5 + phase*2) * w);
    uint32_t zero = col & 0x00FFFFFF;
    TriN(glow, base - right*w, n, zero, base, n, col, mid, n, col);
    TriN(glow, base, n, col, base + right*w, n, zero, mid, n, col);
    TriN(glow, base - right*w, n, zero, mid, n, col, tip, n, zero);
    TriN(glow, base + right*w, n, zero, mid, n, col, tip, n, zero);
}
static float Ease(float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x*x*(3 - 2*x); }
static void Skull(V3 c, float r, uint32_t col, V3 face) {
    V3 f = Norm({face.x, face.y, 0}), right = Cross(f, {0,0,1});
    Sphere(solid, c, r, col);
    Sphere(solid, c + f * (r*.25f) + V3{0,0,-r*.75f}, r*.58f, col);
    uint32_t dark = Rgb(.05f, 0, .1f, (col >> 24) / 255.f);
    for (float side : {-1.f, 1.f})
        Sphere(solid, c + f * (r*.82f) + right * (r*.38f*side) + V3{0,0,-r*.08f}, r*.26f, dark, 8, 5);
}
static void Chain(V3 from, V3 to, uint32_t col) {
    V3 d = to - from; float len = sqrtf(d.x*d.x + d.y*d.y + d.z*d.z);
    int n = (int)(len / .24f); if (n > 34) n = 34; if (n < 1) return;
    V3 dir = Norm(d), u = Norm(Cross(dir, {0,0,1})), w = Cross(dir, u);
    for (int i = 0; i < n; ++i)
        Torus(solid, from + d * ((i + .5f) / n), dir * .16f, ((i & 1) ? w : u) * .085f, .028f, col, 16, 7);
}

// ===== Tangan Neraka =====
static float Sink(float t) { return Ease((t - .45f) / .55f) * 1.7f; }
// seberapa jauh skin korban digeser vertikal (+ naik, - tenggelam)
static float Offset(const Fx& f) {
    float t = f.age / cfg.duration;
    if (f.type == 0) return Ease((t - .25f) / .75f) * 3.f;
    if (f.type == 2) return Ease(t / .6f) * .6f;
    if (f.type == 4) return -Sink(t) * cfg.scale;
    if (f.type == 5) return Ease((t - .2f) / .75f) * 4.5f;
    return 0;
}

// Original textured ped is rendered with a frozen pose while its pool slot is valid.
// No detached clone is created: a recycled/deleted ped is never dereferenced.
static void (__fastcall* oPedRender)(uint8_t*, void*);
static void __fastcall HookPedRender(uint8_t* ped, void* edx) {
    Fx* fx=nullptr;
    for(auto& f:fxs) if(f.live && f.victim==ped && ValidVictim(f) && IsDead(ped)) {fx=&f;break;}
    if(!fx) {oPedRender(ped,edx);return;}
    uint8_t* clump=At<uint8_t*>((uintptr_t)ped+0x18);
    uint8_t* hier=clump?((uint8_t*(__cdecl*)(void*))0x734A40)(clump):nullptr;
    int n=hier?At<int>((uintptr_t)hier+4):0;
    uintptr_t mats=hier?At<uintptr_t>((uintptr_t)hier+8):0;
    if(!mats||n<1||n>64){oPedRender(ped,edx);return;}
    alignas(16) uint8_t old[64*64]; memcpy(old,(void*)mats,n*64);
    if(!fx->pose){memcpy(fx->matrices,old,n*64);fx->bones=n;fx->pose=true;}
    if(fx->bones!=n){oPedRender(ped,edx);return;}
    memcpy((void*)mats,fx->matrices,n*64);
    // Rotate around root, translate to captured death position, and ease animation.
    V3 root=At<V3>((uintptr_t)fx->matrices+0x30);
    float angle=(fx->type==0||fx->type==5)?Ease(fx->age/cfg.duration)*6.283185f:0;
    float cs=cosf(angle), sn=sinf(angle), off=Offset(*fx);
    for(int i=0;i<n;i++){
        uintptr_t m=mats+i*64;
        for(int j=0;j<3;j++){float x=At<float>(m+j*4),y=At<float>(m+j*4+4);At<float>(m+j*4)=x*cs-y*sn;At<float>(m+j*4+4)=x*sn+y*cs;}
        V3 q=At<V3>(m+0x30)-root;
        At<V3>(m+0x30)=fx->pos+V3{q.x*cs-q.y*sn,q.x*sn+q.y*cs,q.z+off};
    }
    oPedRender(ped,edx); memcpy((void*)mats,old,n*64);
}

// cahaya dinamis game yang menerangi lingkungan dan karakter
static void (__cdecl* oProcess)();
static void __cdecl HookProcess() {
    oProcess();
    using Add = void(__cdecl*)(uint8_t, V3, V3, float, float, float, float, uint8_t, bool, void*);
    for (auto& f : fxs) if (f.live) {
        float t = f.age / cfg.duration, k = Ease(t / .2f) * Ease((1 - t) * 4) * (.85f + .15f * sinf(clockT*19));
        float r = 1, g = .35f, b = .08f;
        if (f.type == 1 || f.type == 5) { g = .75f; b = .2f; }
        else if (f.type == 2 || f.type == 3) { r = cfg.color[0]; g = cfg.color[1]; b = cfg.color[2]; }
        ((Add)0x7000E0)(0, f.pos + V3{0,0,.3f}, {0,0,0}, 9.f * cfg.scale, r*k, g*k, b*k, 0, false, nullptr);
    }
}
static void HookPedOnce(uint8_t* me) {
    static bool done;
    if (done) return;
    done = true;
    void* render = (*(void***)me)[18];            // CEntity::Render
    if (MH_CreateHook(render, (void*)HookPedRender, (void**)&oPedRender) == MH_OK) MH_EnableHook(render);
    if (MH_CreateHook((void*)0x53BEE0, (void*)HookProcess, (void**)&oProcess) == MH_OK) MH_EnableHook((void*)0x53BEE0);
}

// ruas tulang: meruncing di tengah, membesar di sendi
static void Bone(V3 a, V3 b, float r, uint32_t col) {
    V3 m = (a + b) * .5f;
    Cone(solid, a, m, r, r*.68f, col, 9); Cone(solid, m, b, r*.68f, r*.92f, col, 9);
    Sphere(solid, b, r*1.12f, col, 9, 7);
}
static void BoneHand(V3 root, V3 wrist, V3 toward, float curl, float s, float phase, uint32_t col) {
    V3 f = Norm({toward.x, toward.y, 0}), side = Cross(f, {0,0,1});
    V3 elbow = (root + wrist) * .5f - f * (.14f*s);
    for (float k : {-1.f, 1.f}) {                 // hasta dan pengumpil
        Bone(root + side*(k*.07f*s), elbow + side*(k*.055f*s), .045f*s, col);
        Bone(elbow + side*(k*.055f*s), wrist + side*(k*.035f*s), .036f*s, col);
    }
    for (int i = 0; i < 5; ++i) {
        bool thumb = i == 4;
        float off = thumb ? .17f : (i - 1.5f) * .065f;
        float wig = sinf(clockT*5 + phase + i*1.3f) * .09f * (1 - curl*.6f);
        V3 p = thumb ? wrist + side*(.09f*s) : wrist + side*(off*.45f*s);
        V3 knuckle = thumb ? p + (f*.06f + side*.09f + V3{0,0,.03f}) * s : wrist + (f*.05f + side*off + V3{0,0,.13f}) * s;
        Bone(p, knuckle, .026f*s, col);
        p = knuckle;
        float ang = 1.35f + wig;
        for (int k = 0; k < 3; ++k) {
            ang -= .18f + curl*.55f;
            float len = (.15f - k*.033f) * (i == 0 || i == 3 ? .86f : 1) * s;
            V3 q = p + (f*cosf(ang) + V3{0,0,sinf(ang)} + side*(off*.7f*(1 - curl))) * len;
            if (k < 2) Bone(p, q, (.024f - k*.005f)*s, col);
            else Cone(solid, p, q, .015f*s, .002f*s, col, 8);      // cakar
            p = q;
        }
    }
}
static void HellHands(const Fx& f, float t, float a, float s) {
    V3 c = ValidVictim(f) && IsDead(f.victim) ? PedPos(f.victim) : f.pos;
    V3 ground{c.x, c.y, f.pos.z - .97f};
    float open = Ease(t/.2f), curl = Ease((t-.3f)/.17f), sink = Sink(t);
    lampPos = ground + V3{0,0,.35f};
    float R = 1.3f*s*open;
    for (int i = 0; i < 48; ++i) {                 // lubang gelap bertepi halus
        float g = i*.1309f, h = (i+1)*.1309f;
        V3 n{0,0,1}, m = ground + V3{0,0,.025f}, x = m + V3{cosf(g)*R, sinf(g)*R, 0}, y = m + V3{cosf(h)*R, sinf(h)*R, 0};
        TriN(fade, m, n, Rgb(.02f,0,0,a*.95f), x, n, Rgb(.3f,.02f,0,a*.25f), y, n, Rgb(.3f,.02f,0,a*.25f));
    }
    Ring(ground + V3{0,0,.05f}, R, Rgb(1,.35f,.05f,a*.9f), .025f, clockT);
    Ring(ground + V3{0,0,.04f}, R*1.04f, Rgb(1,.08f,0,a*.35f), .08f, -clockT);
    for (int i = 0; i < 30; ++i) {                 // lidah api berlapis
        float g = i*.2094f + sinf(i*7.3f)*.1f, flick = .6f + .4f*sinf(clockT*9 + i*1.9f);
        V3 base = ground + V3{cosf(g)*R, sinf(g)*R, 0};
        Flame(base, .16f*s, (.35f + .4f*flick)*s*open, i*1.7f, Rgb(1,.22f,.02f,a*.55f));
        Flame(base, .07f*s, (.2f + .25f*flick)*s*open, i*1.7f, Rgb(1,.72f,.2f,a*.7f));
    }
    for (int i = 0; i < (int)(50*density); ++i) {  // bara dan asap
        float ph = fmodf(f.age*(.35f + (i%5)*.08f) + i*.618f, 1.f), g = i*2.399f + ph*2;
        float rad = R * (.25f + .75f*fmodf(i*.377f, 1.f));
        Spark(ground + V3{cosf(g)*rad, sinf(g)*rad, ph*2.6f*s}, .022f*(1-ph) + .006f, Rgb(1, .55f - .4f*ph, .05f, a*(1-ph)));
        if (i % 5 == 0) Soft(fade, ground + V3{cosf(g)*rad, sinf(g)*rad, .2f + ph*1.8f}, (.25f + ph*.5f)*s, Rgb(.08f,.04f,.04f, a*.45f*(1-ph)));
    }
    Soft(glow, ground + V3{0,0,.3f}, 2.f*s*open, Rgb(1,.2f,.02f,a*.3f));
    uint32_t bone = Rgb(.88f, .82f, .66f, a);
    for (int i = 0; i < 5; ++i) {                  // muncul bergantian lalu mencengkeram
        float g = i*1.2566f + .4f, rise = Ease((t - i*.025f) / .27f), reach = (1.f - .55f*curl)*.9f*s;
        V3 root = ground + V3{cosf(g)*.95f*s, sinf(g)*.95f*s, -.45f};
        float height = -.4f + (.75f + (i&1)*.3f)*rise*s - sink*.8f + sinf(clockT*3 + i)*.03f;
        V3 wrist = ground + V3{cosf(g)*reach, sinf(g)*reach, height};
        BoneHand(root, wrist, c - wrist, curl, s, i*2.f, bone);
    }
    lampPos = {0,0,-1000};
}
static void CoffinFx(const Fx& f,float t,float a,float s) {
    V3 g=f.pos+V3{0,0,-.95f};
    float rise=Ease(t/.22f), close=Ease((t-.52f)/.20f);
    V3 c=g+V3{0,0,-1.2f*(1-rise)};
    float w=.48f*s,L=1.05f*s,h=.30f*s;
    uint32_t wood=Rgb(.20f,.035f,.025f,a), trim=Rgb(.85f,.46f,.12f,a);
    V3 p0=c+V3{-w,-L,0},p1=c+V3{w,-L,0},p2=c+V3{w,L,0},p3=c+V3{-w,L,0},u{0,0,h};
    Quad(solid,p0,p1,p2,p3,wood);
    Quad(solid,p0,p1,p1+u,p0+u,wood);
    Quad(solid,p1,p2,p2+u,p1+u,wood);
    Quad(solid,p2,p3,p3+u,p2+u,wood);
    Quad(solid,p3,p0,p0+u,p3+u,wood);
    V3 lid[4]={p0+u,p1+u,p2+u,p3+u};
    // Rotate lid around the rear hinge, then close.
    float ang=(1-close)*1.15f;
    for(auto &v:lid){float y=v.y-(c.y+L);v.y=c.y+L+y*cosf(ang);v.z+=y*sinf(ang);}
    Quad(solid,lid[0],lid[1],lid[2],lid[3],wood);
    for(int i=0;i<4;i++)Tube(solid,lid[i],lid[(i+1)%4],.025f*s,trim,8);
    V3 cross=(lid[0]+lid[1]+lid[2]+lid[3])*.25f;
    Tube(solid,cross+V3{0,0,.015f},cross+V3{0,0,.34f*s},.018f*s,trim,8);
    Tube(solid,cross+V3{-.12f*s,0,.22f*s},cross+V3{.12f*s,0,.22f*s},.018f*s,trim,8);
    for(int i=0;i<24;i++){
        float ang=i*6.2831853f/24;
        V3 q=g+V3{cosf(ang)*1.5f*s,sinf(ang)*1.5f*s,0};
        Flame(q,.10f*s,(.25f+.15f*sinf(clockT*8+i))*s,clockT+i,Rgb(1,.25f,.03f,a*.7f));
    }
    Ring(g+V3{0,0,.05f},1.5f*s,trim,.04f,clockT);
    for(int i=0;i<(int)(70*density);i++){
        float ph=fmodf(f.age*.5f+i*.137f,1.f),ang=i*2.399f;
        V3 q=g+V3{cosf(ang)*(1+ph)*s,sinf(ang)*(1+ph)*s,ph*2.5f*s};
        Spark(q,.035f*s,Rgb(1,.4f,.08f,a*(1-ph)));
    }
    Soft(glow,c,1.3f*s,Rgb(1,.12f,.02f,a*.35f));
}
static void DrawOne(const Fx& f) {
    float t = f.age / cfg.duration, s = cfg.scale;
    float a = t > .8f ? (1-t)*5 : 1, rise = t < .55f ? t/.55f : 1;
    V3 p = f.pos, ground = p + V3{0,0,-.95f};
    uint32_t c = Col(a), soft = Col(a*.35f, .1f);
    Ring(ground, (.3f + rise*1.5f) * s, c, .05f, clockT);
    int n = (int)(30 * density);
    for (int i = 0; i < n; ++i) {
        float ph = fmodf(f.age*.6f + i*.137f, 1.f), ang = i*2.4f + f.age;
        Spark(ground + V3{cosf(ang)*(.4f+ph)*s, sinf(ang)*(.4f+ph)*s, ph*2.8f*s}, .045f, soft);
    }
    switch (f.type) {
    case 0: {
        float down = Ease(t/.25f), lift = Offset(f);
        V3 body = p + V3{0,0,lift};
        uint32_t red = Rgb(.95f, .12f, .15f, a), flame = Rgb(1, .1f, .05f, a*.4f);
        for (int i = 0; i < 4; ++i) {
            float g = i*1.5708f + .78f;
            V3 top = p + V3{cosf(g)*2.4f*s, sinf(g)*2.4f*s, 7.f};
            V3 hit = body + V3{cosf(g)*.2f, sinf(g)*.2f, .25f};
            Chain(top, top + (hit - top) * down, red);
        }
        for (int i = 0; i < 18; ++i) {                   // api merah di tanah
            float g = i*.349f, h = (.35f + .3f * fabsf(sinf(clockT*9 + i*1.7f))) * s;
            V3 base = ground + V3{cosf(g)*1.3f*s, sinf(g)*1.3f*s, 0}, side{-sinf(g)*.2f, cosf(g)*.2f, 0};
            Tri(glow, base - side, base + side, base + V3{0,0,h*1.6f}, flame);
        }
        if (down >= 1) { Ring(body + V3{0,0,.25f}, .34f*s, red, .045f); Soft(glow, body, .9f*s, Rgb(1,.1f,.1f,a*.25f)); }
        break; }
    case 1: {
        uint32_t gold = Rgb(1, .77f, .23f, a), face = Rgb(1, .7f, .15f, a*.22f);
        float r = 1.6f*s; V3 apex = ground + V3{0,0,2.4f*s*rise};
        V3 b[4] = {ground+V3{r,0,0}, ground+V3{0,r,0}, ground+V3{-r,0,0}, ground+V3{0,-r,0}};
        for (int i = 0; i < 4; ++i) {
            Tri(glow, b[i], b[(i+1)%4], apex, face);
            Tube(solid, b[i], b[(i+1)%4], .035f, gold); Tube(solid, b[i], apex, .035f, gold);
        }
        if (rise >= 1) {
            Tube(glow, apex, apex + V3{0,0,6}, .07f, gold); Sphere(glow, apex, .2f*s, gold);
            Ring(apex + V3{0,0,1.5f}, .6f*s, gold); Ring(apex + V3{0,0,2.6f}, .9f*s, gold);
        }
        break; }
    case 2: {
        float r = .8f*s, h = 2.3f*s*rise;
        V3 q[4] = {{-r,-r,0}, {r,-r,0}, {r,r,0}, {-r,r,0}}, up{0,0,h};
        for (int i = 0; i < 4; ++i) {
            V3 lo = ground + q[i], nx = ground + q[(i+1)%4];
            Tube(solid, lo, nx, .035f, c); Tube(solid, lo+up, nx+up, .035f, c); Tube(solid, lo, lo+up, .035f, c);
            Quad(glow, lo, nx, nx+up, lo+up, Col(a*.12f));
        }
        Soft(glow, p, 1.4f*s, Col(a*.22f));
        break; }
    case 4: HellHands(f, t, a, s); break;
    case 6: CoffinFx(f,t,a,s); break;
    case 5: {                                      // tali menarik korban ke langit
        V3 base = ValidVictim(f) && IsDead(f.victim) ? PedPos(f.victim) : p;
        V3 top = p + V3{0,0,9}, neck = base + V3{0,0,Offset(f) + .15f};
        V3 end = top + (neck - top) * Ease(t/.2f);
        uint32_t rope = Rgb(.78f, .6f, .34f, a);
        lampPos = top;
        for (int strand = 0; strand < 3; ++strand) {   // tiga pilinan
            V3 prev = top;
            for (int i = 1; i <= 36; ++i) {
                float k = i/36.f, ang = k*55 + strand*2.094f;
                V3 q = top + (end - top)*k + V3{cosf(ang)*.028f, sinf(ang)*.028f, 0};
                Tube(solid, prev, q, .022f, rope, 6);
                prev = q;
            }
        }
        Torus(solid, end, {.26f*s, 0, 0}, {0, .26f*s, 0}, .035f, rope, 32, 10);
        for (int i = 0; i < 3; ++i) Ring(top + V3{0,0,-i*.25f}, (.5f + i*.3f)*s, Rgb(1,.85f,.4f,a*.8f), .03f, clockT);
        Soft(glow, top, 1.6f*s, Rgb(1,.85f,.45f,a*.6f));
        lampPos = {0,0,-1000};
        break; }
    default: {
        for (int i = 0; i < 4; ++i)
            Ring(p + V3{0,0,2.2f*s}, (.35f + i*.3f)*s*rise, Col(a, i*.1f), .045f, clockT*((i&1) ? 2 : -2));
        uint8_t* me = At<uint8_t*>(0xB6F5F0);
        Skull(p + V3{0,0,rise*2.2f*s}, .42f*s, c, me ? PedPos(me) - p : V3{0,1,0});
        }
    }
}


static V3 PedBone(uint8_t* ped, unsigned id) {
    using Fn = void(__thiscall*)(void*, V3*, unsigned, bool);
    V3 v{}; ((Fn)0x5E4280)(ped, &v, id, false); return v;
}
static void GhostSkeleton(V3 c, float k, float phase, uint32_t col) {
    V3 side{cosf(phase),sinf(phase),0}, up{0,0,1};
    auto pt=[&](float x,float y,float z){return c+side*(x*k)+up*(z*k)+V3{0,0,y*k};};
    auto limb=[&](V3 a,V3 b){Bone(a,b,.022f*k,col); Spark(a,.025f*k,col);};
    V3 head=pt(0,0,.32f), neck=pt(0,0,.16f), hip=pt(0,0,-.13f);
    Skull(head,.105f*k,col,V3{-side.y,side.x,0});
    limb(neck,hip);
    for(int i=0;i<3;i++) limb(pt(-.10f,0,.12f-i*.07f),pt(.10f,0,.12f-i*.07f));
    for(float sign : {-1.f,1.f}) {
        V3 shoulder=pt(sign*.14f,0,.14f), elbow=pt(sign*.22f,0,-.03f), hand=pt(sign*.17f,0,-.19f);
        limb(neck,shoulder); limb(shoulder,elbow); limb(elbow,hand);
        V3 knee=pt(sign*.12f,0,-.32f), foot=pt(sign*.16f,0,-.48f);
        limb(hip,knee); limb(knee,foot);
    }
}
static void FireTrace(V3 p, float age, float phase, float size) {
    float fade=1.f-Ease(age/1.4f);
    if(fade<=0) return;
    Soft(glow,p+V3{0,0,.035f},size*.45f,Col(fade*.32f));
    for(int j=0;j<5;j++) {
        float a=j*2.4f+phase;
        V3 q=p+V3{cosf(a)*size*.32f,sinf(a)*size*.32f,0};
        Flame(q,size*.10f,(.15f+.07f*sinf(phase+j))*size,phase+j,Col(fade*.65f,j*.06f));
    }
}
// Defensive memory reader for optional weapon mesh traversal. Layout is GTA SA 1.0 US RW.
static bool Readable(const void* p,size_t n){
    MEMORY_BASIC_INFORMATION m{}; if(!p||!VirtualQuery(p,&m,sizeof(m))||m.State!=MEM_COMMIT||m.Protect&(PAGE_NOACCESS|PAGE_GUARD))return false;
    uintptr_t a=(uintptr_t)p,b=(uintptr_t)m.BaseAddress; return a>=b&&n<=m.RegionSize-(a-b);
}
template<class T> static bool ReadMem(uintptr_t a,T& v){if(!Readable((void*)a,sizeof(T)))return false;memcpy(&v,(void*)a,sizeof(T));return true;}
static V3 MatrixPoint(uintptr_t m,V3 p){
    V3 r=At<V3>(m),u=At<V3>(m+16),a=At<V3>(m+32),t=At<V3>(m+48);return t+r*p.x+u*p.y+a*p.z;
}
static void WeaponAura(uint8_t* ped){
    uintptr_t obj=0,frame=0,geom=0,mt=0,verts=0; uint8_t type=0; int count=0;
    // CPed::m_pWeaponObject (0x6D4), RpAtomic geometry and frame.
    if(!ReadMem((uintptr_t)ped+0x6D4,obj)||!obj||!ReadMem(obj,type)||type!=1||
       !ReadMem(obj+4,frame)||!ReadMem(obj+24,geom)||!frame||!geom||
       !ReadMem(geom+12,count)||count<3||count>100000||!ReadMem(geom+84,mt)||!mt||
       !ReadMem(mt+20,verts)||!Readable((void*)verts,(size_t)count*sizeof(V3))||!Readable((void*)(frame+80),64))return;
    // Evenly sample real model vertices. No guessed weapon length or orientation.
    int budget=(int)(40*density); if(budget<12)budget=12;
    for(int i=0;i<budget;i++){
        int index=(int)((uint64_t)i*count/budget); V3 local=At<V3>(verts+index*sizeof(V3));
        if(!std::isfinite(local.x)||!std::isfinite(local.y)||!std::isfinite(local.z))continue;
        V3 q=MatrixPoint(frame+80,local); float flicker=.7f+.3f*sinf(clockT*cfg.speed*8+i*2.4f);
        Soft(glow,q,.045f*cfg.scale*flicker,Col(.25f*cfg.intensity));
        if(i%3==0)Spark(q,.025f*cfg.scale,Col(.65f*cfg.intensity));
        if(i%8==0)Skull(q+V3{0,0,.08f},.045f*cfg.scale,Col(.75f*cfg.intensity,i*.1f),V3{0,1,0});
        if(i%5==0)Flame(q,.025f*cfg.scale,.10f*cfg.scale,clockT*cfg.speed+i,Col(.4f*cfg.intensity));
    }
}
static void Cosmetics() {
    uint8_t* me=At<uint8_t*>(0xB6F5F0);
    if(!me || IsDead(me)) return;
    V3 p=PedPos(me);
    if(cfg.aura) {
        // Rangka tulang asli ped: aura mengikuti pose/animasi, bukan cincin statis.
        const unsigned links[][2]={{1,2},{2,3},{3,4},{4,5},{5,6},
            {4,21},{21,22},{22,23},{23,24},{4,31},{31,32},{32,33},{33,34},
            {1,41},{41,42},{42,43},{43,44},{1,51},{51,52},{52,53},{53,54}};
        for(auto& link:links) {
            V3 a=PedBone(me,link[0]), b=PedBone(me,link[1]);
            if(a.z < p.z-2 || a.z > p.z+3 || b.z < p.z-2 || b.z > p.z+3) continue;
            V3 mid=(a+b)*.5f;
            Soft(glow,mid,.14f,Col(.22f));
            Spark(a,.035f,Col(.7f));
        }
        for(int i=0;i<(int)(3+3*density);i++) {
            float ph=clockT*cfg.speed+i*1.0472f;
            V3 q=p+V3{cosf(ph)*(.65f+i*.08f),sinf(ph)*(.65f+i*.08f),.15f+sinf(ph*1.7f)*.35f};
            GhostSkeleton(q,.28f*cfg.scale,ph,Col(.48f,i*.13f));
        }
    }
    if(cfg.wpnAura && At<uint8_t>((uintptr_t)me+0x718)>0) {
        WeaponAura(me);
    }
    if(cfg.pet) {
        V3 q=p+V3{cosf(clockT)*1.1f,sinf(clockT)*1.1f,.7f+sinf(clockT*2.5f)*.12f};
        if(cfg.pet==1) Skull(q,.17f,Col(1),p-q);
        else {Sphere(solid,q,.11f,Col(1));Sphere(glow,q,.22f,Col(.3f));}
    }
    if(cfg.steps) for(auto& st:steps) if(st.age<1.4f) FireTrace(st.pos,st.age,clockT*cfg.speed+st.pos.x,cfg.scale);
}

void RenderWorld() {
    uint8_t* me = At<uint8_t*>(0xB6F5F0);
    if (!me) return;
    HookPedOnce(me);
    Cosmetics();
    for (auto& f : fxs) if (f.live) DrawOne(f);
    Flush(solid); Flush(fade); Flush(glow);
}

// Dipanggil sekali per frame dari Present: waktu efek dan tulisan ELIMINATED
void DrawEffects(ImDrawList* d, float dt) {
    for (auto& s : steps) s.age += dt;
    for (auto& f : fxs) if (f.live && (f.age += dt) >= cfg.duration) f.live = false;
    if (ImGui::GetIO().MouseDrawCursor) {
        std::string info = "Kematian terdeteksi: " + std::to_string(deaths) + " | milik saya: " + std::to_string(mineCount);
        d->AddText({20, ImGui::GetIO().DisplaySize.y * .6f}, IM_COL32(255, 220, 80, 255), info.c_str());
    }
    if (bannerTime > 0 && cfg.banner) {
        bannerTime -= dt;
        const char* text = "ELIMINATED";
        float size = 42, w = ImGui::GetFont()->CalcTextSizeA(size, 9999, 0, text).x;
        ImVec2 at{(ImGui::GetIO().DisplaySize.x - w) / 2, ImGui::GetIO().DisplaySize.y * .18f};
        ImU32 col = ImGui::ColorConvertFloat4ToU32({cfg.color[0], cfg.color[1], cfg.color[2], bannerTime > 1 ? 1.f : bannerTime < 0 ? 0.f : bannerTime});
        d->AddText(nullptr, size, {at.x+3, at.y+3}, IM_COL32_BLACK, text);
        d->AddText(nullptr, size, at, col, text);
    }
}
