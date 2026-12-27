#include "stream_mp4.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *p;
    size_t len;
    size_t cap;
    int failed;
} buf_t;

static int buf_reserve(buf_t *b, size_t add) {
    if (!b || b->failed) return -1;
    if (add > (size_t)-1 - b->len) { b->failed = 1; return -1; }
    size_t need = b->len + add;
    if (need <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < need) {
        if (cap > ((size_t)-1) / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t *np = (uint8_t *)realloc(b->p, cap);
    if (!np) { b->failed = 1; return -1; }
    b->p = np;
    b->cap = cap;
    return 0;
}

static int buf_put(buf_t *b, const void *data, size_t n) {
    if (!b || b->failed) return -1;
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->p + b->len, data, n);
    b->len += n;
    return 0;
}

static int buf_zero(buf_t *b, size_t n) {
    if (!b || b->failed) return -1;
    if (buf_reserve(b, n) != 0) return -1;
    memset(b->p + b->len, 0, n);
    b->len += n;
    return 0;
}

static int buf_u8(buf_t *b, uint8_t v) { return buf_put(b, &v, 1); }

static int buf_u16(buf_t *b, uint16_t v) {
    uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    return buf_put(b, x, 2);
}

static int buf_u32(buf_t *b, uint32_t v) {
    uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return buf_put(b, x, 4);
}

static int buf_u64(buf_t *b, uint64_t v) {
    uint8_t x[8];
    for (int i = 0; i < 8; i++) x[i] = (uint8_t)(v >> (56 - i * 8));
    return buf_put(b, x, 8);
}

static void buf_patch_u32(buf_t *b, size_t off, uint32_t v) {
    if (!b || b->failed || off > b->len || b->len - off < 4) return;
    b->p[off + 0] = (uint8_t)(v >> 24);
    b->p[off + 1] = (uint8_t)(v >> 16);
    b->p[off + 2] = (uint8_t)(v >> 8);
    b->p[off + 3] = (uint8_t)v;
}

static size_t box_begin(buf_t *b, const char type[4]) {
    size_t off = b->len;
    buf_u32(b, 0);
    buf_put(b, type, 4);
    return off;
}

static void box_end(buf_t *b, size_t off) {
    if (!b || b->failed) return;
    buf_patch_u32(b, off, (uint32_t)(b->len - off));
}

static void write_matrix(buf_t *b) {
    static const uint32_t m[9] = {
        0x00010000u, 0, 0,
        0, 0x00010000u, 0,
        0, 0, 0x40000000u
    };
    for (int i = 0; i < 9; i++) buf_u32(b, m[i]);
}

static int write_ftyp(buf_t *b) {
    size_t off = box_begin(b, "ftyp");
    buf_put(b, "iso6", 4);
    buf_u32(b, 0);
    buf_put(b, "iso6", 4);
    buf_put(b, "isom", 4);
    buf_put(b, "dash", 4);
    buf_put(b, "mp41", 4);
    box_end(b, off);
    return 0;
}

static int write_mvhd(buf_t *b, uint32_t next_track) {
    size_t off = box_begin(b, "mvhd");
    buf_u32(b, 0);           /* version 0, flags 0 */
    buf_u32(b, 0);           /* creation */
    buf_u32(b, 0);           /* modification */
    buf_u32(b, 1000);        /* timescale */
    buf_u32(b, 0);           /* duration: fragments carry it */
    buf_u32(b, 0x00010000u); /* rate 1.0 */
    buf_u16(b, 0x0100);      /* volume 1.0 */
    buf_u16(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    write_matrix(b);
    for (int i = 0; i < 6; i++) buf_u32(b, 0);
    buf_u32(b, next_track);
    box_end(b, off);
    return 0;
}

static int write_tkhd(buf_t *b, uint32_t track, uint32_t width, uint32_t height, int audio) {
    size_t off = box_begin(b, "tkhd");
    buf_u32(b, 0x00000003u); /* version 0, enabled | in movie */
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, track);
    buf_u32(b, 0);
    buf_u32(b, 0);           /* duration */
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u16(b, 0);           /* layer */
    buf_u16(b, 0);           /* alternate group */
    buf_u16(b, audio ? 0x0100 : 0);
    buf_u16(b, 0);
    write_matrix(b);
    buf_u32(b, audio ? 0 : width << 16);
    buf_u32(b, audio ? 0 : height << 16);
    box_end(b, off);
    return 0;
}

static int write_mdhd(buf_t *b, uint32_t timescale) {
    size_t off = box_begin(b, "mdhd");
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, timescale);
    buf_u32(b, 0);
    buf_u16(b, 0x55c4); /* "und" */
    buf_u16(b, 0);
    box_end(b, off);
    return 0;
}

static int write_hdlr(buf_t *b, const char type[4], const char *name) {
    size_t off = box_begin(b, "hdlr");
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_put(b, type, 4);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_put(b, name, strlen(name) + 1);
    box_end(b, off);
    return 0;
}

static int write_dinf(buf_t *b) {
    size_t off = box_begin(b, "dinf");
    size_t dref = box_begin(b, "dref");
    buf_u32(b, 0);
    buf_u32(b, 1);
    size_t url = box_begin(b, "url ");
    buf_u32(b, 1); /* self-contained */
    box_end(b, url);
    box_end(b, dref);
    box_end(b, off);
    return 0;
}

static int write_empty_stbl(buf_t *b) {
    size_t stts = box_begin(b, "stts");
    buf_u32(b, 0);
    buf_u32(b, 0);
    box_end(b, stts);

    size_t stsc = box_begin(b, "stsc");
    buf_u32(b, 0);
    buf_u32(b, 0);
    box_end(b, stsc);

    size_t stsz = box_begin(b, "stsz");
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    box_end(b, stsz);

    size_t stco = box_begin(b, "stco");
    buf_u32(b, 0);
    buf_u32(b, 0);
    box_end(b, stco);
    return 0;
}

static int write_avcc(buf_t *b, const uint8_t *sps, size_t sps_len,
                      const uint8_t *pps, size_t pps_len) {
    if (sps_len < 4 || sps_len > 0xffffu || pps_len < 1 || pps_len > 0xffffu) return -1;
    size_t off = box_begin(b, "avcC");
    buf_u8(b, 1);
    buf_u8(b, sps[1]);
    buf_u8(b, sps[2]);
    buf_u8(b, sps[3]);
    buf_u8(b, 0xff);
    buf_u8(b, 0xe1);
    buf_u16(b, (uint16_t)sps_len);
    buf_put(b, sps, sps_len);
    buf_u8(b, 1);
    buf_u16(b, (uint16_t)pps_len);
    buf_put(b, pps, pps_len);
    /* ISO/IEC 14496-15 requires the High-profile extension for these
     * profile_idc values.  Chromium tolerates it missing, but stricter
     * demuxers may reject the whole init segment.  This muxer only accepts
     * 4:2:0 8-bit H.264 from Discord streams, so emit those values. */
    uint8_t profile = sps[1];
    if (profile == 100 || profile == 110 || profile == 122 || profile == 144) {
        buf_u8(b, 0xfdu); /* chroma_format_idc = 1 (4:2:0) */
        buf_u8(b, 0xf8u); /* bit_depth_luma_minus8 = 0 */
        buf_u8(b, 0xf8u); /* bit_depth_chroma_minus8 = 0 */
        buf_u8(b, 0x00u); /* numOfSequenceParameterSetExt = 0 */
    }
    box_end(b, off);
    return 0;
}

static int write_video_trak(buf_t *b, const uint8_t *sps, size_t sps_len,
                            const uint8_t *pps, size_t pps_len,
                            uint32_t width, uint32_t height) {
    size_t trak = box_begin(b, "trak");
    write_tkhd(b, 1, width, height, 0);
    size_t mdia = box_begin(b, "mdia");
    write_mdhd(b, 90000);
    write_hdlr(b, "vide", "VideoHandler");
    size_t minf = box_begin(b, "minf");
    size_t vmhd = box_begin(b, "vmhd");
    buf_u32(b, 1);
    buf_u16(b, 0);
    buf_u16(b, 0);
    buf_u16(b, 0);
    buf_u16(b, 0);
    box_end(b, vmhd);
    write_dinf(b);
    size_t stbl = box_begin(b, "stbl");
    size_t stsd = box_begin(b, "stsd");
    buf_u32(b, 0);
    buf_u32(b, 1);
    size_t avc1 = box_begin(b, "avc1");
    buf_zero(b, 6);
    buf_u16(b, 1);           /* data_reference_index */
    buf_u16(b, 0);
    buf_u16(b, 0);
    for (int i = 0; i < 3; i++) buf_u32(b, 0);
    buf_u16(b, (uint16_t)(width ? width : 1920));
    buf_u16(b, (uint16_t)(height ? height : 1080));
    buf_u32(b, 0x00480000u);
    buf_u32(b, 0x00480000u);
    buf_u32(b, 0);
    buf_u16(b, 1);
    buf_zero(b, 32);
    buf_u16(b, 0x0018);
    buf_u16(b, 0xffff);
    write_avcc(b, sps, sps_len, pps, pps_len);
    box_end(b, avc1);
    box_end(b, stsd);
    write_empty_stbl(b);
    box_end(b, stbl);
    box_end(b, minf);
    box_end(b, mdia);
    box_end(b, trak);
    return 0;
}

static int write_audio_trak(buf_t *b, uint32_t sample_rate, uint32_t channels) {
    size_t trak = box_begin(b, "trak");
    write_tkhd(b, 1, 0, 0, 1);
    size_t mdia = box_begin(b, "mdia");
    write_mdhd(b, sample_rate);
    write_hdlr(b, "soun", "SoundHandler");
    size_t minf = box_begin(b, "minf");
    size_t smhd = box_begin(b, "smhd");
    buf_u32(b, 0);
    buf_u16(b, 0);
    buf_u16(b, 0);
    box_end(b, smhd);
    write_dinf(b);
    size_t stbl = box_begin(b, "stbl");
    size_t stsd = box_begin(b, "stsd");
    buf_u32(b, 0);
    buf_u32(b, 1);
    size_t opus = box_begin(b, "Opus");
    buf_zero(b, 6);
    buf_u16(b, 1);
    buf_u16(b, 0);           /* version */
    buf_u16(b, 0);           /* revision */
    buf_u32(b, 0);           /* vendor */
    buf_u16(b, (uint16_t)(channels ? channels : 2));
    buf_u16(b, 16);
    buf_u16(b, 0);
    buf_u16(b, 0);
    buf_u32(b, sample_rate << 16);
    size_t dops = box_begin(b, "dOps");
    buf_u8(b, 0);
    buf_u8(b, (uint8_t)(channels ? channels : 2));
    buf_u16(b, 0);           /* pre-skip */
    buf_u32(b, sample_rate);
    buf_u16(b, 0);           /* output gain */
    buf_u8(b, 0);            /* channel mapping family */
    box_end(b, dops);
    box_end(b, opus);
    box_end(b, stsd);
    write_empty_stbl(b);
    box_end(b, stbl);
    box_end(b, minf);
    box_end(b, mdia);
    box_end(b, trak);
    return 0;
}

static int write_mvex(buf_t *b, uint32_t track) {
    size_t off = box_begin(b, "mvex");
    size_t trex = box_begin(b, "trex");
    buf_u32(b, 0);
    buf_u32(b, track);
    buf_u32(b, 1);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    box_end(b, trex);
    box_end(b, off);
    return 0;
}

static int finish_init(buf_t *b, int video, const void *a, size_t alen,
                       const void *c, size_t clen, uint32_t width, uint32_t height,
                       uint32_t sample_rate, uint32_t channels,
                       uint8_t **out, size_t *out_len) {
    (void)a; (void)alen; (void)c; (void)clen;
    (void)sample_rate; (void)channels;
    write_ftyp(b);
    size_t moov = box_begin(b, "moov");
    write_mvhd(b, 2);
    if (video)
        write_video_trak(b, (const uint8_t *)a, alen, (const uint8_t *)c, clen, width, height);
    else
        write_audio_trak(b, sample_rate, channels);
    write_mvex(b, 1);
    box_end(b, moov);
    if (b->failed || b->len == 0) return -1;
    *out = b->p;
    *out_len = b->len;
    b->p = NULL;
    b->len = b->cap = 0;
    return 0;
}

int stream_mp4_video_init(const uint8_t *sps, size_t sps_len,
                          const uint8_t *pps, size_t pps_len,
                          uint32_t width, uint32_t height,
                          uint8_t **out, size_t *out_len) {
    if (!out || !out_len || !sps || !pps || sps_len < 4 || pps_len < 1) return -1;
    *out = NULL;
    *out_len = 0;
    buf_t b = {0};
    int rc = finish_init(&b, 1, sps, sps_len, pps, pps_len, width, height, 0, 0, out, out_len);
    if (rc != 0) free(b.p);
    return rc;
}

int stream_mp4_audio_init(uint32_t sample_rate, uint32_t channels,
                          uint8_t **out, size_t *out_len) {
    if (!out || !out_len || !sample_rate) return -1;
    *out = NULL;
    *out_len = 0;
    buf_t b = {0};
    int rc = finish_init(&b, 0, NULL, 0, NULL, 0, 0, 0, sample_rate, channels ? channels : 2, out, out_len);
    if (rc != 0) free(b.p);
    return rc;
}

static int write_moof(buf_t *b, uint64_t dts, uint32_t duration, uint32_t size,
                      uint32_t flags, uint32_t seq, uint32_t data_offset,
                      size_t *data_off_pos) {
    size_t moof = box_begin(b, "moof");
    size_t mfhd = box_begin(b, "mfhd");
    buf_u32(b, 0);
    buf_u32(b, seq);
    box_end(b, mfhd);

    size_t traf = box_begin(b, "traf");
    size_t tfhd = box_begin(b, "tfhd");
    buf_u32(b, 0x00020000u); /* default-base-is-moof */
    buf_u32(b, 1);
    box_end(b, tfhd);

    size_t tfdt = box_begin(b, "tfdt");
    buf_u32(b, 0x01000000u); /* version 1 */
    buf_u64(b, dts);
    box_end(b, tfdt);

    size_t trun = box_begin(b, "trun");
    buf_u32(b, 0x00000305u); /* data-offset | first-sample-flags | duration | size */
    buf_u32(b, 1);
    size_t off_pos = b->len;
    buf_u32(b, data_offset);
    buf_u32(b, flags);
    buf_u32(b, duration);
    buf_u32(b, size);
    box_end(b, trun);
    box_end(b, traf);
    box_end(b, moof);
    if (data_off_pos) *data_off_pos = off_pos;
    return b->failed ? -1 : 0;
}

static int finish_fragment(const uint8_t *payload, size_t len,
                           uint64_t dts, uint32_t duration, uint32_t flags,
                           uint32_t seq, uint8_t **out, size_t *out_len) {
    if (!out || !out_len || !payload) return -1;
    *out = NULL;
    *out_len = 0;
    buf_t b = {0};
    size_t pos = 0;
    if (write_moof(&b, dts, duration, (uint32_t)len, flags, seq, 0, &pos) != 0) {
        free(b.p);
        return -1;
    }
    uint32_t offset = (uint32_t)(b.len + 8); /* mdat box header */
    buf_patch_u32(&b, pos, offset);
    size_t mdat = box_begin(&b, "mdat");
    if (buf_put(&b, payload, len) != 0 || b.failed) { free(b.p); return -1; }
    box_end(&b, mdat);
    if (b.failed) {
        free(b.p);
        return -1;
    }
    *out = b.p;
    *out_len = b.len;
    return 0;
}

/* Convert Annex-B NAL units into the 4-byte-length-prefixed form avcC uses. */
static int annexb_to_avcc(buf_t *out, const uint8_t *p, size_t len) {
    size_t i = 0;
    while (i + 3 <= len) {
        if (p[i] == 0 && p[i + 1] == 0) {
            if (p[i + 2] == 1) { i += 3; break; }
            if (i + 4 <= len && p[i + 2] == 0 && p[i + 3] == 1) { i += 4; break; }
        }
        if (p[i] != 0) return -1; /* not leading zeroes before the first start code */
        i++;
    }
    if (i > len) return -1;
    while (i < len) {
        size_t start = i;
        size_t j = i;
        while (j + 3 <= len) {
            if (p[j] == 0 && p[j + 1] == 0) {
                if (p[j + 2] == 1) break;
                if (j + 4 <= len && p[j + 2] == 0 && p[j + 3] == 1) break;
            }
            j++;
        }
        size_t end = (j + 3 <= len) ? j : len;
        size_t n = end - start;
        if (n > 0) {
            if (n > 0xffffffffu) return -1;
            if (buf_u32(out, (uint32_t)n) != 0) return -1;
            if (buf_put(out, p + start, n) != 0) return -1;
        }
        if (j + 3 > len) break;
        i = j + ((p[j + 2] == 1) ? 3 : 4);
    }
    return 0;
}

int stream_mp4_video_fragment(const uint8_t *annexb, size_t len,
                              uint64_t dts, uint32_t duration, int key,
                              uint32_t seq, uint8_t **out, size_t *out_len) {
    if (!annexb || len == 0) return -1;
    buf_t avcc = {0};
    if (annexb_to_avcc(&avcc, annexb, len) != 0) { free(avcc.p); return -1; }
    uint32_t flags = key ? 0x02000000u : 0x01010000u;
    int rc = finish_fragment(avcc.p, avcc.len, dts, duration, flags, seq, out, out_len);
    free(avcc.p);
    return rc;
}

int stream_mp4_audio_fragment(const uint8_t *opus, size_t len,
                              uint64_t dts, uint32_t duration,
                              uint32_t seq, uint8_t **out, size_t *out_len) {
    if (!opus || len == 0) return -1;
    return finish_fragment(opus, len, dts, duration, 0x02000000u, seq, out, out_len);
}

/* ---- SPS parsing (profile/level + cropped dimensions) ---- */

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t bit;
} bitr_t;

static int br_u(bitr_t *r, int n, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        size_t byte = r->bit >> 3;
        if (byte >= r->len) return -1;
        v = (v << 1) | ((r->p[byte] >> (7 - (r->bit & 7))) & 1);
        r->bit++;
    }
    *out = v;
    return 0;
}

static int br_ue(bitr_t *r, uint32_t *out) {
    int zeros = 0;
    uint32_t b = 0;
    while (zeros < 32) {
        if (br_u(r, 1, &b) != 0) return -1;
        if (b) break;
        zeros++;
    }
    if (zeros >= 32) return -1;
    uint32_t rest = 0;
    if (zeros && br_u(r, zeros, &rest) != 0) return -1;
    *out = ((1u << zeros) - 1u) + rest;
    return 0;
}

static int br_se(bitr_t *r, int32_t *out) {
    uint32_t u = 0;
    if (br_ue(r, &u) != 0) return -1;
    *out = (u & 1) ? (int32_t)((u + 1) / 2) : -(int32_t)(u / 2);
    return 0;
}

int stream_mp4_parse_sps(const uint8_t *sps, size_t len,
                         uint8_t *profile, uint8_t *compat, uint8_t *level,
                         uint32_t *width, uint32_t *height) {
    if (!sps || len < 5) return -1;
    if (profile) *profile = sps[1];
    if (compat) *compat = sps[2];
    if (level) *level = sps[3];
    if (!width && !height) return 0;

    /* Strip emulation-prevention bytes from the RBSP. */
    uint8_t *rbsp = (uint8_t *)malloc(len);
    if (!rbsp) return -1;
    size_t n = 0;
    int zeros = 0;
    for (size_t i = 4; i < len; i++) {
        uint8_t c = sps[i];
        if (zeros >= 2 && c == 0x03) { zeros = 0; continue; }
        rbsp[n++] = c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    bitr_t r = { rbsp, n, 0 };
    uint32_t v = 0, chroma = 1;
    int32_t se = 0;
    uint8_t prof = sps[1];
    uint32_t w_mbs = 0, h_mbs = 0, crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    int frame_mbs_only = 1;
    if (br_ue(&r, &v) != 0) goto fail; /* sps_id */
    if (prof == 100 || prof == 110 || prof == 122 || prof == 244 ||
        prof == 44 || prof == 83 || prof == 86 || prof == 118 ||
        prof == 128 || prof == 138 || prof == 139 || prof == 134 || prof == 135) {
        if (br_ue(&r, &chroma) != 0) goto fail;
        if (chroma == 3 && br_u(&r, 1, &v) != 0) goto fail;
        if (br_ue(&r, &v) != 0) goto fail;
        if (br_ue(&r, &v) != 0) goto fail;
        if (br_u(&r, 1, &v) != 0) goto fail;
        if (br_u(&r, 1, &v) != 0) goto fail;
        if (v) goto fail; /* scaling matrices: let the caller fall back */
    }
    if (br_ue(&r, &v) != 0) goto fail; /* log2_max_frame_num_minus4 */
    if (br_ue(&r, &v) != 0) goto fail; /* pic_order_cnt_type */
    if (v == 0) {
        if (br_ue(&r, &v) != 0) goto fail;
    } else if (v == 1) {
        if (br_u(&r, 1, &v) != 0) goto fail;
        if (br_se(&r, &se) != 0) goto fail;
        if (br_se(&r, &se) != 0) goto fail;
        if (br_ue(&r, &v) != 0) goto fail;
        uint32_t cnt = v;
        if (cnt > 256) goto fail;
        for (uint32_t i = 0; i < cnt; i++) if (br_se(&r, &se) != 0) goto fail;
    }
    if (br_ue(&r, &v) != 0) goto fail; /* max_num_ref_frames */
    if (br_u(&r, 1, &v) != 0) goto fail; /* gaps_in_frame_num_value_allowed */
    if (br_ue(&r, &w_mbs) != 0) goto fail;
    if (br_ue(&r, &h_mbs) != 0) goto fail;
    if (br_u(&r, 1, &v) != 0) goto fail;
    frame_mbs_only = (int)v;
    if (!frame_mbs_only && br_u(&r, 1, &v) != 0) goto fail;
    if (br_u(&r, 1, &v) != 0) goto fail;
    if (br_u(&r, 1, &v) != 0) goto fail;
    if (v) {
        if (br_ue(&r, &crop_l) != 0) goto fail;
        if (br_ue(&r, &crop_r) != 0) goto fail;
        if (br_ue(&r, &crop_t) != 0) goto fail;
        if (br_ue(&r, &crop_b) != 0) goto fail;
    }
    {
        uint32_t crop_x = (chroma == 0) ? 1u : 2u;
        uint32_t crop_y = crop_x * (uint32_t)(2 - frame_mbs_only);
        uint32_t w = (w_mbs + 1) * 16;
        uint32_t h = (h_mbs + 1) * 16 * (uint32_t)(2 - frame_mbs_only);
        if (w > crop_l * crop_x + crop_r * crop_x) w -= (crop_l + crop_r) * crop_x;
        if (h > crop_t * crop_y + crop_b * crop_y) h -= (crop_t + crop_b) * crop_y;
        if (width) *width = w;
        if (height) *height = h;
    }
    free(rbsp);
    return 0;
fail:
    free(rbsp);
    return -1;
}

void stream_mp4_free(void *p) {
    free(p);
}
