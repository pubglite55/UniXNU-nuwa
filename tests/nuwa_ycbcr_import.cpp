// Run via nuwa_ycbcr_import.py. Platform stubs below supply storage, not CSC logic.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#undef __ARM_NEON
#define __unsafe_unretained
using BOOL = bool;
constexpr bool YES = true, NO = false;
using IOReturn = int;
using OSType = uint32_t;
using MTLPixelFormat = uint64_t;
constexpr int kIOReturnSuccess = 0, NM_V2_OK = 0, kIOSurfaceLockReadOnly = 1;
constexpr int NM_LAYOUT_LINEAR = 0, QOS_CLASS_USER_INTERACTIVE = 0;
constexpr uint16_t NM_FMT_NONE = 0, NM_FMT_YCBCR_420V = 1, NM_FMT_YCBCR_420F = 2, NM_FMT_YCBCR_P010 = 3;
constexpr uint16_t NM_FMT_RGBA16_FLOAT = 4, NM_FMT_RGBA8_UNORM = 5, NM_FMT_RGBA8_UNORM_SRGB = 6;
constexpr MTLPixelFormat MTLPixelFormatInvalid = 0, MTLPixelFormatRGBA16Float = 115,
    MTLPixelFormatRGBA8Unorm = 70, MTLPixelFormatRGBA8Unorm_sRGB = 71;
struct Descriptor { size_t width, height; MTLPixelFormat pixelFormat; };
struct Route { uint16_t fmt; uint8_t mode; bool full, combined, apple, srgb; };
struct View { MTLPixelFormat storage, visible; uint16_t gpu; };
struct Surface {
    uint8_t *base, *p[2]; size_t bytes, pitch[2], w[2], h[2];
    const char *matrix = nullptr;
    uint32_t seed = 42;
    int lockError = 0, unlockError = 0, locked = 0;
};
using IOSurfaceRef = Surface *;
size_t IOSurfaceGetPlaneCount(Surface *) { return 2; }
size_t IOSurfaceGetWidthOfPlane(Surface *s, int i) { return s->w[i]; }
size_t IOSurfaceGetHeightOfPlane(Surface *s, int i) { return s->h[i]; }
size_t IOSurfaceGetBytesPerRowOfPlane(Surface *s, int i) { return s->pitch[i]; }
void *IOSurfaceGetBaseAddressOfPlane(Surface *s, int i) { return s->p[i]; }
void *IOSurfaceGetBaseAddress(Surface *s) { return s->base; }
size_t IOSurfaceGetAllocSize(Surface *s) { return s->bytes; }
uint32_t IOSurfaceGetSeed(Surface *s) { return s->seed; }
int IOSurfaceLock(Surface *s, int, void *) { s->locked += !s->lockError; return s->lockError; }
int IOSurfaceUnlock(Surface *s, int, void *) { assert(s->locked == 1); --s->locked; return s->unlockError; }
using CFTypeRef = const char *;
using CFStringRef = const char *;
#define CFSTR(s) s
CFTypeRef IOSurfaceCopyValue(Surface *s, const char *) { return s->matrix; }
int CFGetTypeID(CFTypeRef) { return 1; }
int CFStringGetTypeID() { return 1; }
bool CFEqual(CFStringRef a, CFStringRef b) { return !strcmp(a, b); }
int CFStringCompare(CFStringRef a, CFStringRef b, int) { return strcmp(a, b); }
constexpr int kCFCompareEqualTo = 0;
void CFRelease(CFTypeRef) {}
void os_unfair_lock_lock(int *v) { assert(*v == 0); ++*v; }
void os_unfair_lock_unlock(int *v) { assert(*v == 1); --*v; }
int dispatch_get_global_queue(int, int) { return 0; }
template<class F> void dispatch_apply(size_t n, int, F f) { for (size_t i=0; i<n; ++i) f(i); }
struct NMV2PhysRange { uint64_t cpuBaseAddr, byteExtent; };
struct NMV2IoSurfaceRoot { uint64_t _pageAlignedBase, _totalPinBytes; };
struct NMV2IoSurfaceShadowRoot { size_t _origBpr; };
struct Resource { uint8_t *cpu_ptr; size_t size_bytes; int token_id, token_generation, token_kind, token_flags; };
struct NmV2Device { int dirty = 0, fail = 0; };
NmV2Device *nm_v2_dev_ptr(NmV2Device *d, int) { return d; }
int nm_v2_resource_mark_cpu_written(NmV2Device *d, int, int, int, int) { ++d->dirty; return d->fail; }
struct NMV2Texture {
    Descriptor *_desc;
    Surface *_iosurface, *_ycbcrCpuIosurface;
    NMV2Texture *_ycbcrSourceTex;
    NMV2IoSurfaceRoot *_iosurfaceRoot;
    NMV2IoSurfaceShadowRoot *_ycbcrCscP0ShadowRoot, *_ycbcrCscP1ShadowRoot, *_iosurfaceShadowRoot, *_plane1ShadowRoot;
    NMV2PhysRange _physRange, _plane1PhysRange;
    uint16_t _ycbcrCscFmt, _nmPixelFormat;
    size_t _ycbcrCscPlane0Stride, _ycbcrCscPlane1Stride, _bytesPerRow, _plane1BytesPerRow, _bufferOffset;
    size_t _ycbcrCpuScratchBytes;
    uint8_t *_ycbcrCpuScratch, _ycbcrCpuMode, _ycbcrCpuMatrix;
    bool _ycbcrCpuFullRange, _ycbcrCpuValid;
    uint32_t _ycbcrCpuLastSeed;
    uint64_t _ycbcrCpuLastHash;
    int _ycbcrCpuLock, _backendBox;
    NmV2Device *_device;
    Resource res;
    void refresh(BOOL);
};
struct NMV2LinearCpuAccessGuard {
    bool snapPurged = false;
    int snapLayout = NM_LAYOUT_LINEAR;
    Resource snapRes;
    NMV2LinearCpuAccessGuard(NMV2Texture *t, BOOL) : snapRes(t->res) {}
};
#include "actual.inc"

constexpr OSType F444 = 0x34343466, V444 = 0x34343476, F422 = 0x34323266, V422 = 0x34323276;
constexpr OSType F420 = 0x34323066, V420 = 0x34323076, P010 = 0x78343230, P010F = 0x78663230;

static void formats() {
    for (auto fmt : {10u, 30u, 20u, 60u}) { // R8/RG8/R16/RG16 unorm
        for (auto fcc : {F444, V444, F422, V422, F420, V420, P010, P010F}) {
            Route r = route(2, 0, fcc, fmt);
            assert(!r.mode && !r.combined && !route(2, 1, fcc, fmt).combined);
        }
    }
    for (auto fmt : {0u, 500u, 503u, 505u, 520u, 523u, 525u, 540u, 548u}) {
        assert(route(2, 0, F444, fmt).mode == 3 && route(2, 0, F444, fmt).full);
        assert(route(2, 0, V422, fmt).mode == 2 && !route(2, 0, V422, fmt).full);
        assert(!route(2, 1, F420, fmt).combined && !route(1, 0, F420, fmt).combined);
        Route r = route(2, 0, V420, fmt);
        assert(r.combined && r.fmt == NM_FMT_YCBCR_420V && !r.mode);
        assert(r.apple == (fmt >= 500 && fmt <= 525));
        if (!r.apple) continue;
        View v = view(r.fmt, {4, 4, fmt});
        assert(v.storage == MTLPixelFormatRGBA8Unorm && r.srgb == (fmt >= 520));
        assert(v.visible == (r.srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm));
        assert(v.gpu == (r.srgb ? NM_FMT_RGBA8_UNORM_SRGB : NM_FMT_RGBA8_UNORM));
        v = view(route(2, 0, P010F, fmt).fmt, {4, 4, fmt});
        assert(v.storage == MTLPixelFormatRGBA16Float && v.visible == v.storage && v.gpu == NM_FMT_RGBA16_FLOAT);
    }
}

static void vectors() {
    const uint8_t luma[] = {0, 255, 76, 150, 29};
    const uint8_t chroma[] = {128,128, 128,128, 85,255, 44,21, 255,107};
    const int expected[][3] = {{0,0,0}, {255,255,255}, {0,0,255}, {0,255,0}, {255,0,0}};
    uint8_t out[20]{};
    nm_v2_convert_ycbcr_2p_rows(luma,5,chroma,10,out,5,0,1,3,0,true);
    for (int i=0; i<5; ++i) {
        assert(out[i*4+3] == 255);
        for (int j=0; j<3; ++j) assert(std::abs(out[4*i+j]-expected[i][j]) <= 2);
    }
    Surface s{};
    assert(nm_v2_query_ycbcr_cpu_matrix(&s,1920,1080,F444) == 0);
    assert(nm_v2_query_ycbcr_cpu_matrix(&s,1920,1080,V422) == 1);
    for (const char *matrix : {"ITU_R_601_4", "ITU_R_709_2", "ITU_R_2020"}) {
        s.matrix = matrix;
        const auto id = nm_v2_query_ycbcr_cpu_matrix(&s,5,1,F444);
        for (bool full : {true,false}) {
            // Compare scalar BGRA output with the real v546 parameter builder, not a guessed sampler order.
            NMV2YcbcrCscParams p{};
            nm_v2_ycbcr_csc_params_for_iosurface(&s,full ? F420 : V420,5,1,&p);
            for (uint8_t y : {full ? 0 : 16, 112, full ? 255 : 235}) {
                for (int i=0; i<5; ++i) {
                    const auto *uv = chroma+2*i;
                    nm_v2_convert_ycbcr_2p_rows(&y,1,uv,2,out,1,0,1,2,id,full);
                    int j=0;
                    for (const float *row : {p.rowB,p.rowG,p.rowR}) {
                        float ref = row[0]*y+row[1]*uv[0]+row[2]*uv[1]+255*row[3];
                        assert(std::abs(out[j++]-std::clamp(ref,0.f,255.f)) < 2.f);
                    }
                }
            }
        }
    }
}

static void cpu() {
    // 3x2, odd 4:2:2 width, padded pitches, no final padding, two independent pairs.
    uint8_t mem[] = {29,29,76,99, 29,29,76, 255,107,85,255,99, 255,107,85,255};
    Surface s{mem, {mem,mem+7}, sizeof(mem), {4,5}, {3,2}, {2,2}};
    Descriptor desc{3,2,0};
    uint8_t dst[28]; memset(dst,0xa5,sizeof(dst));
    NmV2Device d{};
    NMV2Texture t{};
    t._desc=&desc; t._device=&d; t._ycbcrCpuIosurface=&s; t._bytesPerRow=16;
    t._ycbcrCpuMode=2; t._ycbcrCpuFullRange=true; t.res={dst,sizeof(dst)-1,1,0,0,0};
    auto fail = [&] { t.refresh(true); assert(!t._ycbcrCpuValid && !t._ycbcrCpuLock && !s.locked); };
    fail(); assert(!d.dirty && dst[0]==0xa5); // short destination
    t.res.size_bytes++;
    s.lockError=1; fail(); s.lockError=0;
    s.unlockError=1; fail(); s.unlockError=0;
    s.bytes--; fail(); s.bytes++;
    s.p[1]=mem+6; fail(); s.p[1]=mem; fail(); s.p[1]=mem+7;
    s.w[0]--; fail(); s.w[0]++;
    s.pitch[1]=3; fail(); s.pitch[1]=SIZE_MAX; fail(); s.pitch[1]=5;
    assert(!d.dirty);
    d.fail=1; fail(); d.fail=0;
    t.refresh(true);
    assert(t._ycbcrCpuValid && d.dirty==2 && dst[0]>=253 && dst[4]==dst[0] && dst[10]>=253);
    assert(dst[12]==0xa5 && !memcmp(dst,dst+16,12));
    mem[3]++; mem[11]++; t.refresh(false); assert(d.dirty==2); // padding only
    mem[7]=128; mem[8]=128; t.refresh(false);
    assert(d.dirty==3 && dst[0]==29 && dst[1]==29 && dst[2]==29 && dst[16]>=253);
    s.seed=0; t.refresh(false); mem[sizeof(mem)-1]=128; t.refresh(false); assert(d.dirty==5);
    free(t._ycbcrCpuScratch);
}

static void gpu_hash() {
    // Exercise both raw wrapper and fallback hash against original, not shadow pitch.
    for (bool hi : {false,true}) {
        const size_t e = hi ? 2 : 1, w = 17, h = 5, py = 20*e, pu = 22*e;
        std::vector<uint8_t> m(py*h+pu*2+18*e,128);
        Surface s{m.data(),{m.data(),m.data()+py*h},m.size(),{py,pu},{w,9},{h,3}};
        Descriptor desc{w,h,520};
        NMV2IoSurfaceRoot root{(uintptr_t)m.data(),m.size()};
        NMV2IoSurfaceShadowRoot shadow{pu};
        NMV2Texture t{}, wrap{};
        t._iosurface=&s; t._iosurfaceRoot=&root; t._desc=&desc;
        t._physRange={(uintptr_t)s.p[0],py*h}; t._plane1PhysRange={(uintptr_t)s.p[1],m.size()-py*h};
        t._bytesPerRow=py; t._plane1BytesPerRow=pu; wrap._ycbcrSourceTex=&t;
        t._nmPixelFormat=hi ? NM_FMT_YCBCR_P010 : NM_FMT_YCBCR_420F;
        const auto first=nm_v2_ycbcr_sample_hash(&wrap);
        assert(first); m[w*e]++; assert(first==nm_v2_ycbcr_sample_hash(&wrap));
        t._plane1ShadowRoot=&shadow; t._plane1BytesPerRow=64;
        assert(first==nm_v2_ycbcr_sample_hash(&wrap));
        m.back()++; const auto second=nm_v2_ycbcr_sample_hash(&wrap); assert(second && first!=second);
        t._plane1PhysRange.byteExtent--; assert(!nm_v2_ycbcr_sample_hash(&wrap)); t._plane1PhysRange.byteExtent++;
        t._ycbcrCscFmt=t._nmPixelFormat; t._ycbcrCscPlane0Stride=py;
        t._ycbcrCscPlane1Stride=64; t._ycbcrCscP1ShadowRoot=&shadow;
        assert(nm_v2_ycbcr_csc_sample_hash(&t)==second);
        t._iosurfaceRoot=nullptr;
        assert(nm_v2_ycbcr_csc_sample_hash(&t)==second && !s.locked);
        s.bytes--; assert(!nm_v2_ycbcr_csc_sample_hash(&t) && !s.locked);
    }
}

int main() {
    formats(); vectors(); cpu(); gpu_hash();
    puts("YCbCr routes, RGB formats, scalar vectors, plane bounds, uploads and UV-only changes OK");
}
