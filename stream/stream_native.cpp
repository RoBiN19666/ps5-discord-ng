#include "stream_native.h"

#include "stream_http.h"
#include "stream_jpeg.h"
#include "stream_log.h"
#include "stream_pip.h"

#include "edge264.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <opus/opus.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <new>
#include <utility>
#include <vector>

extern "C" {
int sceSysmoduleLoadModule(uint16_t id);
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len,
                    uint32_t freq, uint32_t param);
int sceAudioOutSetVolume(int32_t handle, uint32_t flag, const int32_t *volumes);
int sceAudioOutGetPortState(int32_t handle, void *state);
int sceAudioOutOutput(int32_t handle, const void *buffer);
int sceAudioOutClose(int32_t handle);
size_t sceKernelGetDirectMemorySize(void);
int sceKernelAllocateDirectMemory(int64_t start, int64_t end, size_t len,
                                  size_t align, int type, int64_t *phys);
int sceKernelMapDirectMemory(void **addr, size_t len, int prot, int flags,
                             int64_t phys, size_t align);
int sceKernelReleaseDirectMemory(int64_t phys, size_t len);
int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
int sceKernelMunmap(void *addr, size_t len);
int sceKernelUsleep(uint32_t us);
}

namespace {

/* ---- libSceVideodec2 ABI ---------------------------------------------------- */
enum : uint32_t { kCodecAvc = 1 };

struct VdecConfig {
    uint64_t this_size;
    uint32_t resource_type;
    uint32_t codec_type;
    uint32_t profile;
    uint32_t max_level;
    int32_t max_frame_width;
    int32_t max_frame_height;
    int32_t max_dpb_frame_count;
    uint32_t decode_pipeline_depth;
    void *compute_queue;
    uint64_t cpu_affinity_mask;
    int32_t cpu_thread_priority;
    bool optimize_progressive_video;
    bool check_memory_type;
    uint8_t reserved0;
    uint8_t reserved1;
    void *extra_config_info;
};
struct VdecMemory {
    uint64_t this_size;
    uint64_t cpu_memory_size;
    void *cpu_memory;
    uint64_t gpu_memory_size;
    void *gpu_memory;
    uint64_t cpu_gpu_memory_size;
    void *cpu_gpu_memory;
    uint64_t max_frame_buffer_size;
    uint32_t frame_buffer_alignment;
    uint32_t reserved0;
};
struct VdecInput {
    uint64_t this_size;
    void *au_data;
    uint64_t au_size;
    uint64_t pts_data;
    uint64_t dts_data;
    uint64_t attached_data;
};
struct VdecOutput {
    uint64_t this_size;
    bool is_valid;
    bool is_error_frame;
    uint8_t picture_count;
    uint32_t codec_type;
    uint32_t frame_width;
    uint32_t frame_pitch;
    uint32_t frame_height;
    void *frame_buffer;
    uint64_t frame_buffer_size;
    uint32_t frame_format;
    uint32_t frame_pitch_in_bytes;
};
struct VdecFrameBuffer {
    uint64_t this_size;
    void *frame_buffer;
    uint64_t frame_buffer_size;
    bool is_accepted;
};
struct VdecComputeMemory {
    uint64_t this_size;
    uint64_t cpu_gpu_memory_size;
    void *cpu_gpu_memory;
};
struct VdecComputeConfig {
    uint64_t this_size;
    uint16_t compute_pipe_id;
    uint16_t compute_queue_id;
    bool check_memory_type;
    uint8_t reserved0;
    uint16_t reserved1;
};

static_assert(sizeof(VdecConfig) == 0x48, "VdecConfig ABI");
static_assert(sizeof(VdecMemory) == 0x48, "VdecMemory ABI");
static_assert(sizeof(VdecInput) == 0x30, "VdecInput ABI");
static_assert(sizeof(VdecOutput) == 0x38, "VdecOutput ABI");
static_assert(sizeof(VdecFrameBuffer) == 0x20, "VdecFrameBuffer ABI");
static_assert(sizeof(VdecComputeMemory) == 0x18, "VdecComputeMemory ABI");
static_assert(sizeof(VdecComputeConfig) == 0x10, "VdecComputeConfig ABI");

typedef int (*fn_query_compute)(VdecComputeMemory *);
typedef int (*fn_alloc_queue)(const VdecComputeConfig *, const VdecComputeMemory *, void **);
typedef int (*fn_release_queue)(void *);
typedef int (*fn_query_decoder)(const VdecConfig *, VdecMemory *);
typedef int (*fn_create_decoder)(const VdecConfig *, const VdecMemory *, void **);
typedef int (*fn_delete_decoder)(void *);
typedef int (*fn_decode)(void *, const VdecInput *, VdecFrameBuffer *, VdecOutput *);
typedef int32_t (*fn_agc_init)(uint32_t version);
typedef const void *(*fn_agc_defaults)(void);

fn_query_compute g_query_compute;
fn_alloc_queue g_alloc_queue;
fn_release_queue g_release_queue;
fn_query_decoder g_query_decoder;
fn_create_decoder g_create_decoder;
fn_delete_decoder g_delete_decoder;
fn_decode g_decode;
fn_agc_init g_agc_init;
fn_agc_defaults g_agc_defaults;
size_t g_compute_mem_size = 0;

const char *kNativeDisablePath = "/data/discord-ng/disable_native_watch";
const char *kNativeGuardPath = "/data/discord-ng/native_watch.pending";
const char *kNativeHwOptInPath = "/data/discord-ng/enable_native_hw";

void write_marker(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        ssize_t wr = write(fd, "1", 1);
        (void)wr;
        fsync(fd);
        close(fd);
    }
}

bool marker_exists(const char *path) {
    return access(path, F_OK) == 0;
}

bool g_video_ok = false;
bool g_init_done = false;

constexpr size_t kAlign = 0x4000;
constexpr int kProtCpuGpuRw = 0x33;
constexpr int kProtGpuRw = 0x32;
/* Keep the same small output/input ring as the reference native decoder.
 * The payload's direct-memory budget is much smaller than a game's; sixteen
 * 1080p output slots alone request ~110 MiB and fail with EAGAIN. */
constexpr unsigned kFrames = 3;
constexpr unsigned kAuSlots = 3;
constexpr unsigned kQueueSlots = 16;
constexpr size_t kAuMax = 4u << 20;

struct Mem {
    void *addr;
    size_t len;
    int64_t phys;
};

size_t round_up(size_t v, size_t a) {
    return (v + a - 1) & ~(a - 1);
}

bool mem_direct(Mem &m, size_t len, size_t align, int type, int prot) {
    memset(&m, 0, sizeof(m));
    m.phys = -1;
    if (!len) return true;
    if (align < kAlign) align = kAlign;
    m.len = round_up(len, kAlign);
    int rc = sceKernelAllocateDirectMemory(0, (int64_t)sceKernelGetDirectMemorySize(),
                                           m.len, align, type, &m.phys);
    if (rc != 0) {
        slog("[native] direct memory %zu KiB type %d: allocate %#x\n", m.len >> 10, type, rc);
        memset(&m, 0, sizeof(m));
        m.phys = -1;
        return false;
    }
    rc = sceKernelMapDirectMemory(&m.addr, m.len, prot, 0, m.phys, align);
    if (rc != 0) {
        slog("[native] direct memory %zu KiB type %d: map %#x\n", m.len >> 10, type, rc);
        sceKernelReleaseDirectMemory(m.phys, m.len);
        memset(&m, 0, sizeof(m));
        m.phys = -1;
        return false;
    }
    return true;
}

void mem_free(Mem &m) {
    if (m.addr && m.phys >= 0) {
        sceKernelMunmap(m.addr, m.len);
        sceKernelReleaseDirectMemory(m.phys, m.len);
    }
    memset(&m, 0, sizeof(m));
    m.phys = -1;
}

void *flex_alloc(size_t len) {
    void *p = nullptr;
    int rc = sceKernelMapFlexibleMemory(&p, round_up(len, kAlign), 0x03, 0);
    if (rc != 0) {
        slog("[native] flexible memory %zu KiB: %#x\n", len >> 10, rc);
        return nullptr;
    }
    return p;
}

void flex_free(void *p, size_t len) {
    if (p) sceKernelMunmap(p, round_up(len, kAlign));
}

struct VideoDecoder {
    void *dec;
    Mem gpu, cpu_gpu, frames, au[kAuSlots];
    size_t frame_size;
    bool held[kFrames];
    unsigned au_next;
};

VideoDecoder g_dec;
Mem g_queue_mem;
VdecComputeMemory g_queue_info;
void *g_queue;
void *g_cpu_block;
size_t g_cpu_block_len;

bool take_queue() {
    if (g_queue) return true;
    VdecComputeMemory info;
    memset(&info, 0, sizeof(info));
    info.this_size = sizeof(info);
    if (!g_compute_mem_size) {
        slog("[native] videodec compute memory size is unavailable\n");
        return false;
    }
    info.cpu_gpu_memory_size = g_compute_mem_size;
    Mem mem;
    if (!mem_direct(mem, info.cpu_gpu_memory_size, kAlign, 12, kProtCpuGpuRw)) return false;
    VdecComputeConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.this_size = sizeof(cfg);
    info.cpu_gpu_memory = mem.addr;
    info.cpu_gpu_memory_size = mem.len;
    slog("[native] allocating videodec compute queue (%llu bytes)\n",
         (unsigned long long)info.cpu_gpu_memory_size);
    write_marker(kNativeGuardPath);
    int rc = g_alloc_queue(&cfg, &info, &g_queue);
    if (rc != 0) {
        unlink(kNativeGuardPath);
        slog("[native] videodec compute queue %#x\n", rc);
        mem_free(mem);
        g_queue = nullptr;
        return false;
    }
    g_queue_mem = mem;
    g_queue_info = info;
    unlink(kNativeGuardPath);
    slog("[native] videodec compute queue ready\n");
    return true;
}

void close_decoder() {
    if (g_dec.dec && g_delete_decoder) g_delete_decoder(g_dec.dec);
    for (auto &m : g_dec.au) mem_free(m);
    mem_free(g_dec.frames);
    mem_free(g_dec.cpu_gpu);
    mem_free(g_dec.gpu);
    memset(&g_dec, 0, sizeof(g_dec));
    g_dec.frame_size = 0;
}

void give_back() {
    close_decoder();
    if (g_queue) {
        if (g_release_queue) g_release_queue(g_queue);
        g_queue = nullptr;
        mem_free(g_queue_mem);
        memset(&g_queue_info, 0, sizeof(g_queue_info));
    }
    if (g_cpu_block) {
        flex_free(g_cpu_block, g_cpu_block_len);
        g_cpu_block = nullptr;
        g_cpu_block_len = 0;
    }
}

bool open_decoder(int max_w, int max_h) {
    close_decoder();
    if (!take_queue()) return false;
    VdecConfig c;
    memset(&c, 0, sizeof(c));
    c.this_size = sizeof(c);
    c.resource_type = 1;
    c.codec_type = kCodecAvc;
    c.profile = 100;              /* High; accepts Main/Baseline too */
    /* Keep the proven per-resolution limits: 5.1 for <=1080p, 5.2 for 1440p/4K. */
    c.max_level = max_w > 1920 ? 52 : 51;
    c.max_frame_width = max_w;
    c.max_frame_height = max_h;
    /* The reference decoder configurations use a bounded DPB on H.264;
     * -1 (auto) and oversized DPBs can be rejected or destabilise older
     * VideoDec2 firmware. */
    c.max_dpb_frame_count = max_w <= 1920 ? 16 : (max_w <= 2560 ? 8 : 6);
    c.decode_pipeline_depth = 1;
    c.compute_queue = g_queue;
    c.cpu_affinity_mask = 0x3f;
    c.cpu_thread_priority = 700;
    /* For AVC the reference implementations leave this off. */
    c.optimize_progressive_video = false;
    VdecMemory m;
    memset(&m, 0, sizeof(m));
    m.this_size = sizeof(m);
    write_marker(kNativeGuardPath);
    slog("[native] opening H.264 decoder (max=%dx%d level=%u dpb=%d)\n",
         max_w, max_h, (unsigned)c.max_level, c.max_dpb_frame_count);
    int rc = g_query_decoder(&c, &m);
    if (rc != 0) {
        unlink(kNativeGuardPath);
        slog("[native] videodec memory query %#x\n", rc);
        return false;
    }
    if (m.cpu_memory_size > g_cpu_block_len) {
        if (g_cpu_block) {
            flex_free(g_cpu_block, g_cpu_block_len);
            g_cpu_block = nullptr;
            g_cpu_block_len = 0;
        }
        size_t need = round_up((size_t)m.cpu_memory_size, kAlign);
        g_cpu_block = flex_alloc(need);
        if (!g_cpu_block) {
            unlink(kNativeGuardPath);
            return false;
        }
        g_cpu_block_len = need;
    }
    slog("[native] decoder memory: cpu=%llu KiB gpu=%llu KiB shared=%llu KiB "
         "frame=%llu KiB align=%u\n",
         (unsigned long long)(m.cpu_memory_size >> 10),
         (unsigned long long)(m.gpu_memory_size >> 10),
         (unsigned long long)(m.cpu_gpu_memory_size >> 10),
         (unsigned long long)(m.max_frame_buffer_size >> 10),
         (unsigned)m.frame_buffer_alignment);
    size_t align = m.frame_buffer_alignment > kAlign ? m.frame_buffer_alignment : kAlign;
    g_dec.frame_size = round_up((size_t)m.max_frame_buffer_size, align);
    if (!g_dec.frame_size) {
        unlink(kNativeGuardPath);
        slog("[native] videodec returned zero frame buffer size\n");
        return false;
    }
    bool ok = true;
    if (m.gpu_memory_size) {
        slog("[native] allocating decoder gpu %llu KiB\n",
             (unsigned long long)(m.gpu_memory_size >> 10));
        ok = mem_direct(g_dec.gpu, (size_t)m.gpu_memory_size, kAlign, 12, kProtGpuRw);
    }
    if (ok && m.cpu_gpu_memory_size) {
        slog("[native] allocating decoder shared %llu KiB\n",
             (unsigned long long)(m.cpu_gpu_memory_size >> 10));
        ok = mem_direct(g_dec.cpu_gpu, (size_t)m.cpu_gpu_memory_size, kAlign, 12, kProtCpuGpuRw);
    }
    if (ok) {
        slog("[native] allocating %u decoder frame buffers (%llu KiB total)\n",
             kFrames, (unsigned long long)((g_dec.frame_size * kFrames) >> 10));
        ok = mem_direct(g_dec.frames, g_dec.frame_size * kFrames, align, 12, kProtGpuRw);
    }
    if (ok) {
        slog("[native] allocating %u decoder input slots (%llu KiB total)\n",
             kAuSlots, (unsigned long long)((kAuMax * kAuSlots) >> 10));
    }
    for (unsigned i = 0; ok && i < kAuSlots; ++i)
        ok = mem_direct(g_dec.au[i], kAuMax, kAlign, 12, kProtGpuRw);
    if (!ok) {
        unlink(kNativeGuardPath);
        close_decoder();
        return false;
    }
    if (g_cpu_block) memset(g_cpu_block, 0, g_cpu_block_len);
    m.cpu_memory = m.cpu_memory_size ? g_cpu_block : nullptr;
    m.gpu_memory = g_dec.gpu.addr;
    m.cpu_gpu_memory = g_dec.cpu_gpu.addr;
    slog("[native] creating H.264 decoder (cpu=%llu gpu=%llu shared=%llu frame=%llu)\n",
         (unsigned long long)m.cpu_memory_size,
         (unsigned long long)m.gpu_memory_size,
         (unsigned long long)m.cpu_gpu_memory_size,
         (unsigned long long)m.max_frame_buffer_size);
    rc = g_create_decoder(&c, &m, &g_dec.dec);
    if (rc != 0) {
        unlink(kNativeGuardPath);
        slog("[native] videodec create %#x\n", rc);
        g_dec.dec = nullptr;
        close_decoder();
        return false;
    }
    unlink(kNativeGuardPath);
    slog("[native] H.264 hardware decoder ready (%dx%d max)\n", max_w, max_h);
    return true;
}

int free_frame(VdecFrameBuffer &fb) {
    for (unsigned i = 0; i < kFrames; ++i) {
        if (!g_dec.held[i]) {
            memset(&fb, 0, sizeof(fb));
            fb.this_size = sizeof(fb);
            fb.frame_buffer = (uint8_t *)g_dec.frames.addr + i * g_dec.frame_size;
            fb.frame_buffer_size = g_dec.frame_size;
            return (int)i;
        }
    }
    return -1;
}

void frame_back(const void *buffer) {
    const uint8_t *base = (const uint8_t *)g_dec.frames.addr;
    const uint8_t *b = (const uint8_t *)buffer;
    if (!b || !base || b < base) return;
    size_t i = (size_t)(b - base) / g_dec.frame_size;
    if (i < kFrames) g_dec.held[i] = false;
}

/* ---- video access-unit queue ------------------------------------------------ */
struct Au {
    std::vector<uint8_t> data;
    uint32_t pts;
    int idr;
    int w, h;
};

/* Edge264 scans with 16-byte vector loads, including before the first byte
 * and after the last.  Keep 16 bytes of padding on both sides of every AU
 * and NAL buffer; the H.264 data itself starts at +kAuPad. */
constexpr size_t kAuPad = 16;
static const uint8_t *au_payload(const Au &a) {
    return a.data.size() >= 2 * kAuPad ? a.data.data() + kAuPad : nullptr;
}
static size_t au_payload_len(const Au &a) {
    return a.data.size() >= 2 * kAuPad ? a.data.size() - 2 * kAuPad : 0;
}

std::deque<Au> g_aus;
pthread_mutex_t g_video_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_video_cv = PTHREAD_COND_INITIALIZER;
pthread_t g_video_thread;
bool g_video_thread_on;
std::atomic<int> g_video_stop{0};
std::atomic<bool> g_wait_key{true};
std::atomic<int> g_need_key{0};
std::atomic<int> g_video_unavailable{0};
bool g_active = false;
Edge264Decoder *g_swdec = nullptr;
bool g_sw_video = false;
int g_sw_au_logged = 0;
int g_sw_luma_debug = 0;
std::vector<uint8_t> g_sps, g_pps;

uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

/* Keep the ShellUI image pipeline light.  The overlay maps the JPEG to the
 * selected PiP box, so encoding at the displayed size avoids decoding and
 * retaining a much larger bitmap for every frame. */
static uint64_t pip_frame_interval_ms() {
    static std::atomic<uint64_t> cached{0};
    uint64_t v = cached.load(std::memory_order_relaxed);
    if (v) return v;
    v = 200;
    FILE *f = fopen("/data/discord-ng/pip_fps", "r");
    if (f) {
        int fps = 0;
        if (fscanf(f, "%d", &fps) == 1 && fps >= 5 && fps <= 30)
            v = (uint64_t)(1000 / fps);
        fclose(f);
    }
    slog("[native] pip frame interval %llu ms\n", (unsigned long long)v);
    cached.store(v, std::memory_order_relaxed);
    return v;
}

static void pip_jpeg_dimensions(int src_w, int src_h, int *w, int *h) {
    int max_w, max_h;
    switch (stream_http_pip_size()) {
    case 0: max_w = 320; max_h = 180; break;
    case 2: max_w = 640; max_h = 360; break;
    case 3: max_w = 1280; max_h = 720; break;
    default: max_w = 480; max_h = 270; break;
    }
    if (src_w <= 0 || src_h <= 0) {
        *w = max_w;
        *h = max_h;
        return;
    }
    /* Fit into the preset box without letterboxing: the JPEG itself must have
     * the stream's aspect ratio, otherwise the bars are baked into the image. */
    if ((long long)max_w * src_h <= (long long)max_h * src_w) {
        *w = max_w;
        *h = (int)(((long long)max_w * src_h + src_w / 2) / src_w);
    } else {
        *h = max_h;
        *w = (int)(((long long)max_h * src_w + src_h / 2) / src_h);
    }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

void need_keyframe() {
    g_wait_key = true;
    g_need_key.store(1);
    pthread_mutex_lock(&g_video_mtx);
    g_aus.clear();
    pthread_mutex_unlock(&g_video_mtx);
}

void present_picture(const VdecOutput &out, int disp_w, int disp_h) {
    if (!out.frame_buffer || !out.frame_pitch_in_bytes || !out.frame_height) return;
    const bool ten_bit = out.frame_pitch && out.frame_pitch_in_bytes == out.frame_pitch * 2u;
    if (ten_bit) {
        static int once;
        if (!once++) slog("[native] 10-bit H.264 picture is not supported by the PiP path\n");
        return;
    }
    int sw = disp_w > 0 ? disp_w : (int)out.frame_width;
    int sh = disp_h > 0 ? disp_h : (int)out.frame_height;
    if ((uint32_t)sw > out.frame_width) sw = (int)out.frame_width;
    if ((uint32_t)sh > out.frame_height) sh = (int)out.frame_height;
    if (sw <= 0 || sh <= 0) return;
    uint8_t *jpg = nullptr;
    size_t jpeg_len = 0;
    int dst_w = 480, dst_h = 270;
    pip_jpeg_dimensions(sw, sh, &dst_w, &dst_h);
    if (stream_nv12_jpeg((const uint8_t *)out.frame_buffer, out.frame_pitch_in_bytes,
                         (int)out.frame_height, sw, sh, dst_w, dst_h, 60, &jpg, &jpeg_len) == 0) {
        stream_pip_upload_native(jpg, jpeg_len);
        free(jpg);
    }
}

/* ---- software H.264 fallback ------------------------------------------------
 * Payload processes have no direct-memory budget on the consoles this project
 * targets, so VideoDec2's ~110 MiB GPU workspace cannot be allocated.  Edge264
 * decodes the same Annex-B access units on the CPU and uses ordinary flexible
 * memory, which the payload does have.  The PiP path still only needs 5 fps. */

void sw_nal_free(int ret, void *arg) {
    (void)ret;
    free(arg);
}

void sw_drain_frames(void) {
    if (!g_swdec) return;
    Edge264Frame fr;
    while (edge264_get_frame(g_swdec, &fr, 0) == 0) {
        if (fr.bit_depth_Y != 8) {
            static int once;
            if (!once++) {
                slog("[native] edge264 output depth %d is not supported by PiP\n",
                     (int)fr.bit_depth_Y);
            }
            continue;
        }
        if (!stream_http_pip_enabled()) continue;
        static uint64_t last_jpeg = 0;
        uint64_t t = now_ms();
        if (last_jpeg && t - last_jpeg < pip_frame_interval_ms()) continue;
        if (!fr.samples[0] || !fr.samples[1] || !fr.samples[2] ||
            fr.width_Y <= 0 || fr.height_Y <= 0 ||
            fr.stride_Y <= 0 || fr.stride_C <= 0) continue;
        if (g_sw_luma_debug < 3) {
            int sum = 0, count = 0;
            for (int yy = 0; yy < fr.height_Y; yy += 16) {
                const uint8_t *row = fr.samples[0] + (size_t)yy * (size_t)fr.stride_Y;
                for (int xx = 0; xx < fr.width_Y; xx += 16) {
                    sum += row[xx];
                    count++;
                }
            }
            slog("[native] edge264 frame %d: %dx%d yavg=%d\n", g_sw_luma_debug + 1,
                 fr.width_Y, fr.height_Y, count ? sum / count : 0);
            g_sw_luma_debug++;
        }
        int dst_w = 480, dst_h = 270;
        pip_jpeg_dimensions(fr.width_Y, fr.height_Y, &dst_w, &dst_h);
        uint8_t *jpg = nullptr;
        size_t jpeg_len = 0;
        if (stream_yuv420_jpeg(fr.samples[0], fr.stride_Y,
                               fr.samples[1], fr.stride_C,
                               fr.samples[2], fr.stride_C,
                               fr.width_Y, fr.height_Y, dst_w, dst_h, 60,
                               &jpg, &jpeg_len) == 0) {
            last_jpeg = t;
            stream_pip_upload_native(jpg, jpeg_len);
            free(jpg);
        }
    }
}

void sw_decode_nal(const uint8_t *nal, size_t len, int type) {
    if (!g_swdec || !nal || !len) return;
    size_t total = kAuPad + len + 4 + kAuPad;
    uint8_t *base = (uint8_t *)malloc(total);
    if (!base) {
        slog("[native] edge264 NAL allocation failed (%zu bytes)\n", len);
        need_keyframe();
        return;
    }
    uint8_t *nb = base + kAuPad;
    memset(base, 0, kAuPad);
    memset(nb + len + 4, 0, kAuPad);
    memcpy(nb, nal, len);
    static const uint8_t sc[4] = {0, 0, 0, 1};
    memcpy(nb + len, sc, 4);

    int res = 0;
    int tries = 0;
    for (;;) {
        res = edge264_decode_NAL(g_swdec, nb, nb + len + 4, 0,
                                 sw_nal_free, base, NULL);
        if (res != ENOBUFS) break;
        sw_drain_frames();
        if (++tries > 64) {
            slog("[native] edge264 stalled on NAL type %d (%zu bytes)\n",
                 type, len);
            free(base);
            need_keyframe();
            return;
        }
    }
    if (res != 0) {
        /* ret=0/ENOTSUP/EBADMSG with a slice NAL hands the buffer to a worker
         * thread; the callback frees it when parsing completes.  Other return
         * paths never call the callback. */
        if (res != ENOTSUP && res != EBADMSG) free(base);
        static int errs;
        if (errs++ < 10) {
            slog("[native] edge264 NAL type %d (%zu bytes) -> %d\n",
                 type, len, res);
        }
        if (!(res == ENOTSUP && type != 1 && type != 5 && type != 20))
            need_keyframe();
    }
    sw_drain_frames();
}

void sw_decode_access_unit(const Au &item) {
    if (!g_swdec) return;
    if (!g_sw_au_logged++) {
        slog("[native] edge264 input %dx%d idr=%d (%zu bytes)\n",
             item.w, item.h, item.idr, au_payload_len(item));
    }
    /* IDR access units already reset the H.264 reference state.  Do not call
     * edge264_flush() here: slice parsing is asynchronous, and flush is only
     * safe once no worker task still references the input NAL. */
    const uint8_t *p = au_payload(item);
    size_t payload_len = au_payload_len(item);
    if (!p || !payload_len) return;
    const uint8_t *end = p + payload_len;
    const uint8_t *sc = edge264_find_start_code(p, end, 0);
    while (sc < end) {
        const uint8_t *nal = sc + 3 + (sc[2] == 0);
        if (nal >= end) break;
        const uint8_t *next = edge264_find_start_code(nal, end, 0);
        if (next <= nal) break;
        sw_decode_nal(nal, (size_t)(next - nal), nal[0] & 0x1f);
        if (g_video_stop.load() || g_wait_key.load()) break;
        sc = next;
    }
    sw_drain_frames();
}

bool open_sw_decoder(void) {
    if (g_swdec) return true;
    g_swdec = edge264_alloc(2, nullptr, nullptr, 0, nullptr, nullptr, nullptr);
    if (!g_swdec) {
        slog("[native] edge264 allocation failed\n");
        return false;
    }
    slog("[native] software H.264 decoder ready (edge264, 2 threads)\n");
    return true;
}

void *video_thread(void *) {
    int errors_in_row = 0;
    uint64_t last_jpeg = 0;
    int no_decoder_logged = 0;
    for (;;) {
        Au item;
        pthread_mutex_lock(&g_video_mtx);
        while (!g_video_stop.load() && g_aus.empty()) pthread_cond_wait(&g_video_cv, &g_video_mtx);
        if (g_video_stop.load()) {
            pthread_mutex_unlock(&g_video_mtx);
            break;
        }
        item = std::move(g_aus.front());
        g_aus.pop_front();
        pthread_mutex_unlock(&g_video_mtx);

        if (g_sw_video) {
            if (!g_swdec) {
                if (!open_sw_decoder()) {
                    g_video_unavailable.store(1);
                    if (!no_decoder_logged++) slog("[native] software H.264 decoder is unavailable\n");
                    need_keyframe();
                    sceKernelUsleep(100000);
                    continue;
                }
                g_video_unavailable.store(0);
            }
            sw_decode_access_unit(item);
            continue;
        }

        if (!g_dec.dec) {
            if (g_video_unavailable.load()) {
                /* Decoder setup already failed in this session.  Drop the AU
                 * instead of retrying a large direct-memory allocation on
                 * every keyframe (27c retried ~2 times per second). */
                continue;
            }
            int max_w = item.w > 1920 ? 3840 : 1920;
            int max_h = item.h > 1088 ? 2176 : 1088;
            if (!open_decoder(max_w, max_h)) {
                if (open_sw_decoder()) {
                    g_sw_video = true;
                    g_video_unavailable.store(0);
                    give_back();
                    errors_in_row = 0;
                    no_decoder_logged = 0;
                    slog("[native] hardware decoder unavailable; using software H.264\n");
                    if (item.idr) sw_decode_access_unit(item);
                    else need_keyframe();
                    continue;
                }
                g_video_unavailable.store(1);
                if (!no_decoder_logged++) slog("[native] H.264 decoder is unavailable\n");
                need_keyframe();
                sceKernelUsleep(100000);
                continue;
            }
            g_video_unavailable.store(0);
            errors_in_row = 0;
            no_decoder_logged = 0;
        }
        unsigned slot = g_dec.au_next++ % kAuSlots;
        const uint8_t *payload = au_payload(item);
        size_t payload_len = au_payload_len(item);
        if (!payload || !payload_len || payload_len > kAuMax) {
            need_keyframe();
            continue;
        }
        memcpy(g_dec.au[slot].addr, payload, payload_len);
        VdecInput in;
        memset(&in, 0, sizeof(in));
        in.this_size = sizeof(in);
        in.au_data = g_dec.au[slot].addr;
        in.au_size = payload_len;
        in.pts_data = item.pts;
        in.dts_data = ~0ull;
        VdecFrameBuffer fb;
        int fidx = free_frame(fb);
        if (fidx < 0) {
            need_keyframe();
            continue;
        }
        VdecOutput out;
        memset(&out, 0, sizeof(out));
        out.this_size = sizeof(out);
        int rc = g_decode(g_dec.dec, &in, &fb, &out);
        if (fb.is_accepted) g_dec.held[fidx] = true;
        if (rc != 0) {
            if (errors_in_row++ < 3) slog("[native] H.264 decode %#x (%zu bytes)\n", rc, payload_len);
            need_keyframe();
            if (errors_in_row >= 5) {
                slog("[native] reopening H.264 decoder after errors\n");
                if (!open_decoder(item.w > 1920 ? 3840 : 1920, item.h > 1088 ? 2176 : 1088)) {
                    if (open_sw_decoder()) {
                        g_sw_video = true;
                        g_video_unavailable.store(0);
                        give_back();
                        slog("[native] hardware decoder unavailable; using software H.264\n");
                    } else {
                        g_video_unavailable.store(1);
                    }
                    need_keyframe();
                }
                errors_in_row = 0;
            }
            continue;
        }
        errors_in_row = 0;
        /* Do not clear the keyframe-wait state here.  The video thread may
         * still be decoding an older in-flight IDR when a queue overflow has
         * already reset the feed state; clearing it here would admit
         * gap-dependent frames after the queued IDRs were discarded.
         * stream_native_video_feed() clears both flags when it admits a new
         * IDR. */
        if (out.is_valid && out.frame_buffer) {
            if (out.is_error_frame) {
                need_keyframe();
            } else if (stream_http_pip_enabled()) {
                uint64_t t = now_ms();
                if (!last_jpeg || t - last_jpeg >= pip_frame_interval_ms()) {
                    last_jpeg = t;
                    present_picture(out, item.w, item.h);
                }
            }
            frame_back(out.frame_buffer);
        }
    }
    return nullptr;
}

/* ---- audio ------------------------------------------------------------------ */
std::deque<int16_t> g_pcm;
pthread_mutex_t g_audio_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_audio_cv = PTHREAD_COND_INITIALIZER;
pthread_t g_audio_thread;
bool g_audio_thread_on;
std::atomic<int> g_audio_stop{0};
bool g_audio_started = false;
std::atomic<bool> g_audio_enabled{false};
int g_audio_port = -1;
OpusDecoder *g_opus = nullptr;
constexpr size_t kPcmCap = 24000; /* 250 ms of stereo 48 kHz S16 */

void *audio_thread(void *) {
    alignas(64) int16_t block[256 * 2];
    pthread_mutex_lock(&g_audio_mtx);
    while (!g_audio_stop.load() && !g_audio_started) pthread_cond_wait(&g_audio_cv, &g_audio_mtx);
    bool started = g_audio_started;
    pthread_mutex_unlock(&g_audio_mtx);
    if (!started) return nullptr;
    for (;;) {
        if (g_audio_stop.load()) break;
        pthread_mutex_lock(&g_audio_mtx);
        size_t have = g_pcm.size();
        size_t take = have < 512 ? have : 512;
        for (size_t i = 0; i < take; ++i) {
            block[i] = g_pcm.front();
            g_pcm.pop_front();
        }
        pthread_mutex_unlock(&g_audio_mtx);
        for (size_t i = take; i < 512; ++i) block[i] = 0;
        int vol = stream_http_stream_volume();
        if (stream_http_stream_muted() || vol <= 0) {
            memset(block, 0, sizeof(block));
        } else if (vol < 100) {
            for (size_t i = 0; i < 512; ++i) block[i] = (int16_t)((int)block[i] * vol / 100);
        }
        int rc = sceAudioOutOutput(g_audio_port, block);
        if (rc < 0) {
            static int errs;
            if (errs++ < 5) slog("[native] audio output %#x\n", rc);
            sceKernelUsleep(5000);
        }
    }
    return nullptr;
}

void audio_close() {
    g_audio_stop.store(1);
    pthread_mutex_lock(&g_audio_mtx);
    pthread_cond_broadcast(&g_audio_cv);
    pthread_mutex_unlock(&g_audio_mtx);
    if (g_audio_thread_on) {
        pthread_join(g_audio_thread, nullptr);
        g_audio_thread_on = false;
    }
    if (g_audio_port >= 0) {
        sceAudioOutClose(g_audio_port);
        g_audio_port = -1;
    }
    if (g_opus) {
        opus_decoder_destroy(g_opus);
        g_opus = nullptr;
    }
    pthread_mutex_lock(&g_audio_mtx);
    g_pcm.clear();
    g_audio_started = false;
    pthread_mutex_unlock(&g_audio_mtx);
    g_audio_enabled = false;
}

void audio_open() {
    g_audio_stop.store(0);
    g_audio_started = false;
    g_audio_enabled = false;
    int err = 0;
    g_opus = opus_decoder_create(48000, 2, &err);
    if (!g_opus || err != OPUS_OK) {
        slog("[native] opus decoder create failed: %d\n", err);
        if (g_opus) { opus_decoder_destroy(g_opus); g_opus = nullptr; }
        return;
    }
    g_audio_port = sceAudioOutOpen(0xff, 0, 0, 256, 48000, 1);
    if (g_audio_port < 0) {
        slog("[native] audio out open failed: %#x\n", g_audio_port);
        opus_decoder_destroy(g_opus);
        g_opus = nullptr;
        return;
    }
    {
        int32_t volumes[8] = {32768, 32768, 32768, 32768,
                              32768, 32768, 32768, 32768};
        int vrc = sceAudioOutSetVolume(g_audio_port, 0x3, volumes);
        if (vrc < 0) slog("[native] audio volume set failed: %#x\n", vrc);
        struct port_state {
            uint16_t output;
            uint8_t channel;
            uint8_t reserved;
            int16_t volume;
            uint16_t reroutes;
            uint64_t flags;
            uint64_t unused[2];
        } ps = {};
        if (sceAudioOutGetPortState(g_audio_port, &ps) == 0)
            slog("[native] audio route output=%#x channel=%u volume=%d reroutes=%u\n",
                 (unsigned)ps.output, (unsigned)ps.channel,
                 (int)ps.volume, (unsigned)ps.reroutes);
    }
    if (pthread_create(&g_audio_thread, nullptr, audio_thread, nullptr) != 0) {
        slog("[native] audio thread failed\n");
        sceAudioOutClose(g_audio_port);
        g_audio_port = -1;
        opus_decoder_destroy(g_opus);
        g_opus = nullptr;
        return;
    }
    g_audio_thread_on = true;
    g_audio_enabled = true;
    slog("[native] PS5 audio output ready (%d)\n", g_audio_port);
}

/* ---- public API -------------------------------------------------------------- */
} // namespace

extern "C" {

void stream_native_init(void) {
    if (g_init_done) return;
    g_init_done = true;
    size_t direct_size = sceKernelGetDirectMemorySize();
    slog("[native] direct memory pool=%llu KiB\n",
         (unsigned long long)(direct_size >> 10));
    /* VideoDec2 needs ~110 MiB of GPU direct memory for a 1080p session.
     * It can also block indefinitely in sceVideodec2AllocateComputeQueue on
     * 13.60 when launched from a background payload (27x live log:
     * "allocating videodec compute queue" with no completion, then every AU
     * overflowing the queue while the video thread stayed stuck).  Keep the
     * default on the proven bundled Edge264 decoder and make VideoDec2 an
     * explicit opt-in for consoles where it is known to complete. */
    bool hw_opt_in = marker_exists(kNativeHwOptInPath);
    if (marker_exists(kNativeDisablePath)) {
        /* Keep the old marker as a hardware opt-out, not a disable of native
         * PiP itself.  The overlay's PiP switch remains the user-facing way
         * to turn the native decoder off. */
        hw_opt_in = false;
        slog("[native] VideoDec2 disabled by %s; software decoder selected\n",
             kNativeDisablePath);
    }
    if (!hw_opt_in || direct_size < (128u << 20)) {
        if (marker_exists(kNativeGuardPath)) {
            unlink(kNativeGuardPath);
            slog("[native] clearing stale VideoDec2 guard; software decoder selected\n");
        }
        g_sw_video = true;
        g_video_ok = true;
        int mrc = sceSysmoduleLoadModule(207);
        int arc = sceAudioOutInit();
        slog("[native] software H.264 decoder (edge264) selected; "
             "hardware_opt_in=%d module207=%#x sceAudioOutInit=%#x\n",
             hw_opt_in ? 1 : 0, mrc, arc);
        return;
    }
    if (marker_exists(kNativeGuardPath)) {
        /* The previous attempt died or hung inside AGC/VideoDec2 setup.
         * Persist the disable flag so subsequent launches stay usable. */
        write_marker(kNativeDisablePath);
        unlink(kNativeGuardPath);
        slog("[native] previous native decoder init did not complete; "
             "decoder disabled for future launches\n");
        return;
    }
    int rc = sceSysmoduleLoadModule(207);
    slog("[native] sceSysmoduleLoadModule(207) = %#x\n", rc);
    void *lib = dlopen("libSceVideodec2.sprx", RTLD_LAZY);
    if (!lib) {
        const char *e = dlerror();
        slog("[native] dlopen libSceVideodec2.sprx: %s\n", e ? e : "failed");
        return;
    }
    g_query_compute = (fn_query_compute)dlsym(lib, "sceVideodec2QueryComputeMemoryInfo");
    g_alloc_queue = (fn_alloc_queue)dlsym(lib, "sceVideodec2AllocateComputeQueue");
    g_release_queue = (fn_release_queue)dlsym(lib, "sceVideodec2ReleaseComputeQueue");
    g_query_decoder = (fn_query_decoder)dlsym(lib, "sceVideodec2QueryDecoderMemoryInfo");
    g_create_decoder = (fn_create_decoder)dlsym(lib, "sceVideodec2CreateDecoder");
    g_delete_decoder = (fn_delete_decoder)dlsym(lib, "sceVideodec2DeleteDecoder");
    g_decode = (fn_decode)dlsym(lib, "sceVideodec2Decode");
    if (!g_query_compute || !g_alloc_queue || !g_release_queue || !g_query_decoder ||
        !g_create_decoder || !g_delete_decoder || !g_decode) {
        slog("[native] libSceVideodec2 symbols missing\n");
        g_query_compute = nullptr;
        g_alloc_queue = nullptr;
        g_release_queue = nullptr;
        g_query_decoder = nullptr;
        g_create_decoder = nullptr;
        g_delete_decoder = nullptr;
        g_decode = nullptr;
        return;
    }

    /* VideoDec2's compute-memory query needs AGC initialized first.  Without
     * a GPU/AGC context the console can wedge inside QueryComputeMemoryInfo
     * (the previous 27b build stopped at exactly that call).  AGC is
     * initialized here on the main thread before any decoder API is queried. */
    void *agc = dlopen("libSceAgc.sprx", RTLD_LAZY);
    if (!agc) {
        const char *e = dlerror();
        slog("[native] dlopen libSceAgc.sprx failed: %s; native watch disabled\n",
             e ? e : "unknown");
        return;
    }
    g_agc_init = (fn_agc_init)dlsym(agc, "sceAgcInit");
    g_agc_defaults = (fn_agc_defaults)dlsym(agc, "sceAgcGetRegisterDefaults");
    if (!g_agc_init || !g_agc_defaults) {
        slog("[native] libSceAgc init symbols missing; native watch disabled\n");
        return;
    }
    write_marker(kNativeGuardPath);
    slog("[native] initializing AGC before VideoDec2\n");
    /* The public sceAgcInit export takes the register-defaults revision.
     * Passing a state pointer here is the legacy sceAgcInit_0090 wrapper,
     * not this NID. */
    int agc_rc = g_agc_init(8);
    const void *agc_defaults = g_agc_defaults();
    slog("[native] AGC init=%#x defaults=%p\n", agc_rc, agc_defaults);
    if (agc_rc != 0 || !agc_defaults) {
        unlink(kNativeGuardPath);
        slog("[native] AGC initialization failed; native watch disabled\n");
        return;
    }

    VdecComputeMemory qinfo;
    memset(&qinfo, 0, sizeof(qinfo));
    qinfo.this_size = sizeof(qinfo);
    slog("[native] querying videodec compute memory (AGC ready)\n");
    int qrc = g_query_compute(&qinfo);
    slog("[native] videodec compute memory query=%#x size=%llu\n",
         qrc, (unsigned long long)qinfo.cpu_gpu_memory_size);
    if (qrc != 0 || qinfo.cpu_gpu_memory_size == 0) {
        unlink(kNativeGuardPath);
        slog("[native] VideoDec2 compute memory query failed; native watch disabled\n");
        return;
    }
    g_compute_mem_size = (size_t)qinfo.cpu_gpu_memory_size;
    unlink(kNativeGuardPath);

    g_video_ok = true;
    int arc = sceAudioOutInit();
    slog("[native] video decode ready; sceAudioOutInit = %#x\n", arc);
}

int stream_native_available(void) {
    return g_video_ok ? 1 : 0;
}

int stream_native_begin(int native_audio) {
    stream_native_end();
    g_active = true;
    g_sw_au_logged = 0;
    g_sw_luma_debug = 0;
    g_video_stop.store(0);
    g_need_key.store(0);
    g_video_unavailable.store(0);
    g_wait_key = true;
    pthread_mutex_lock(&g_video_mtx);
    g_aus.clear();
    pthread_mutex_unlock(&g_video_mtx);
    if (g_video_ok) {
        if (pthread_create(&g_video_thread, nullptr, video_thread, nullptr) == 0)
            g_video_thread_on = true;
        else
            slog("[native] video thread failed\n");
    }
    if (native_audio) audio_open();
    slog("[native] session begin (native_audio=%d, video=%d, audio=%d)\n",
         native_audio, g_video_thread_on ? 1 : 0, g_audio_enabled ? 1 : 0);
    return g_video_thread_on ? 1 : 0;
}

void stream_native_end(void) {
    g_active = false;
    g_video_stop.store(1);
    pthread_mutex_lock(&g_video_mtx);
    pthread_cond_broadcast(&g_video_cv);
    pthread_mutex_unlock(&g_video_mtx);
    if (g_video_thread_on) {
        pthread_join(g_video_thread, nullptr);
        g_video_thread_on = false;
    }
    if (g_swdec) {
        /* Edge264 requires its delayed frames to be flushed before teardown;
         * calling free() directly at the end of a stream crashed the host
         * integration test once the decoder had produced JPEG frames. */
        edge264_flush(g_swdec);
        edge264_free(&g_swdec);
    }
    audio_close();
    give_back();
    pthread_mutex_lock(&g_video_mtx);
    g_aus.clear();
    pthread_mutex_unlock(&g_video_mtx);
    stream_pip_native_end();
}

void stream_native_video_feed(const uint8_t *au, size_t au_len,
                              const uint8_t *sps, size_t sps_len,
                              const uint8_t *pps, size_t pps_len,
                              uint32_t pts, int idr, int disp_w, int disp_h) {
    if (!g_active || !g_video_ok || !au || !au_len) return;
    /* With Stream PiP turned off the browser viewer is the only consumer of
     * H.264. Do not run the in-process decoder (Edge264 fallback) at all in
     * that configuration; the browser decodes in its own sandbox. Require a
     * fresh keyframe if PiP is turned back on during this watch. */
    if (!stream_http_pip_enabled()) {
        pthread_mutex_lock(&g_video_mtx);
        g_wait_key = true;
        g_need_key.store(1);
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    static const uint8_t sc[4] = {0, 0, 0, 1};
    pthread_mutex_lock(&g_video_mtx);
    if (!g_active) {
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    if (g_wait_key && !idr) {
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    size_t extra = idr ? ((sps && sps_len ? sps_len + 4 : 0) +
                          (pps && pps_len ? pps_len + 4 : 0)) : 0;
    if (au_len + extra > kAuMax) {
        g_wait_key = true;
        g_need_key.store(1);
        g_aus.clear();
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    if (g_aus.size() >= kQueueSlots) {
        g_aus.clear();
        g_wait_key = true;
        g_need_key.store(1);
        slog("[native] H.264 queue overflow; waiting for keyframe\n");
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    Au item;
    item.pts = pts;
    item.idr = idr;
    item.w = disp_w;
    item.h = disp_h;
    try {
        item.data.reserve(kAuPad + au_len + extra + kAuPad);
        item.data.insert(item.data.end(), kAuPad, 0);
        if (idr && sps && sps_len) {
            item.data.insert(item.data.end(), sc, sc + 4);
            item.data.insert(item.data.end(), sps, sps + sps_len);
        }
        if (idr && pps && pps_len) {
            item.data.insert(item.data.end(), sc, sc + 4);
            item.data.insert(item.data.end(), pps, pps + pps_len);
        }
        item.data.insert(item.data.end(), au, au + au_len);
        item.data.insert(item.data.end(), kAuPad, 0);
        if (idr) {
            g_wait_key = false;
            g_need_key.store(0);
        }
        g_aus.push_back(std::move(item));
    } catch (const std::bad_alloc &) {
        g_aus.clear();
        g_wait_key = true;
        g_need_key.store(1);
        slog("[native] out of memory queuing a %zu byte H.264 AU; waiting for keyframe\n",
             au_len);
        pthread_mutex_unlock(&g_video_mtx);
        return;
    }
    pthread_cond_signal(&g_video_cv);
    pthread_mutex_unlock(&g_video_mtx);
}

void stream_native_audio_feed(const uint8_t *opus, size_t len) {
    if (!g_audio_enabled || !g_opus || !opus || !len) return;
    int16_t pcm[5760 * 2];
    int n = opus_decode(g_opus, opus, (opus_int32)len, pcm, 5760, 0);
    if (n <= 0) {
        static int errs;
        if (errs++ < 5) slog("[native] opus decode %d (%zu bytes)\n", n, len);
        return;
    }
    pthread_mutex_lock(&g_audio_mtx);
    try {
        for (int i = 0; i < n * 2; ++i) g_pcm.push_back(pcm[i]);
    } catch (const std::bad_alloc &) {
        g_pcm.clear();
        slog("[native] out of memory queuing decoded audio\n");
        pthread_mutex_unlock(&g_audio_mtx);
        return;
    }
    while (g_pcm.size() > kPcmCap) g_pcm.pop_front();
    g_audio_started = true;
    pthread_cond_signal(&g_audio_cv);
    pthread_mutex_unlock(&g_audio_mtx);
}

int stream_native_needs_keyframe(void) {
    return g_need_key.load() && !g_video_unavailable.load() && stream_http_pip_enabled();
}

int stream_native_audio_active(void) {
    return g_audio_enabled ? 1 : 0;
}

} // extern "C"
