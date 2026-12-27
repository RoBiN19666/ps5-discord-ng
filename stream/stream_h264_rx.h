#ifndef STREAM_H264_RX_H
#define STREAM_H264_RX_H

/* H.264 RTP depacketizer / access-unit assembler.
 *
 * This header is intentionally self-contained so the same parser can be
 * compiled into the host fuzz/self-test without the PS5 RTC stack. */

#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

#include <time.h>

static inline uint16_t h264rx_get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint64_t h264rx_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

struct VideoRx {
    static constexpr size_t kMaxNal = 4u * 1024u * 1024u;
    static constexpr size_t kMaxAccessUnit = 16u * 1024u * 1024u;
    static constexpr unsigned kMaxNalsPerFrame = 512;
    static constexpr uint64_t kFrameTimeoutMs = 1500;

    int have_seq;
    uint16_t next_seq;
    int broken;
    int need_keyframe;
    uint64_t last_pkt_ms;
    uint64_t last_frame_ms;
    uint64_t last_pli_ms;
    std::vector<uint8_t> frame;
    std::vector<uint8_t> nalu;
    int fu_active;
    int frame_has_idr;
    unsigned frame_nals;
    uint64_t frame_start_ms;
    uint32_t frame_ts;
    int frame_has_ts;
    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;
    int have_base;
    uint32_t base_ts;
    int have_last_ts;
    uint32_t last_ts;
    uint32_t last_dur;
    int video_ssrc_known;
    int frame_ready;
    uint32_t stat_pkts, stat_frames, stat_seq_gap, stat_reorder, stat_ts_gap, stat_idr_frames;

    VideoRx() : have_seq(0), next_seq(0), broken(1), need_keyframe(1),
                last_pkt_ms(0), last_frame_ms(0), last_pli_ms(0), fu_active(0), frame_has_idr(0),
                frame_nals(0), frame_start_ms(0),
                frame_ts(0), frame_has_ts(0), have_base(0), base_ts(0),
                have_last_ts(0), last_ts(0), last_dur(3000),
                video_ssrc_known(0), frame_ready(0), stat_pkts(0), stat_frames(0),
                stat_seq_gap(0), stat_reorder(0), stat_ts_gap(0), stat_idr_frames(0) {}

    void reset_frame() {
        frame.clear();
        nalu.clear();
        fu_active = 0;
        frame_has_idr = 0;
        frame_has_ts = 0;
        frame_ready = 0;
        frame_nals = 0;
        frame_start_ms = 0;
    }

    bool add_nal(const uint8_t *nal, size_t len) {
        if (!nal || len == 0) return true;
        if (++frame_nals > kMaxNalsPerFrame) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        if (len > kMaxNal || frame.size() + 4u + len > kMaxAccessUnit) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        uint8_t type = nal[0] & 0x1f;
        static const uint8_t sc[4] = {0, 0, 0, 1};
        try {
            frame.insert(frame.end(), sc, sc + 4);
            frame.insert(frame.end(), nal, nal + len);
        } catch (const std::bad_alloc &) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        if (type == 5) frame_has_idr = 1;
        if (type == 7) {
            try { sps.assign(nal, nal + len); }
            catch (const std::bad_alloc &) { sps.clear(); }
        }
        if (type == 8) {
            try { pps.assign(nal, nal + len); }
            catch (const std::bad_alloc &) { pps.clear(); }
        }
        return true;
    }

    /* Feed one RTP payload. Returns true when an access unit is complete. */
    int feed(const uint8_t *p, size_t len, uint16_t seq, uint32_t ts, int marker,
             const uint8_t *&out_frame, size_t &out_len, uint32_t &out_ts,
             int &out_idr) {
        out_frame = NULL;
        out_len = 0;
        out_ts = 0;
        out_idr = 0;
        if (!p || len == 0) return 0;
        stat_pkts++;
        if (frame_ready) reset_frame();

        if (have_seq) {
            int16_t delta = (int16_t)(seq - next_seq);
            if (delta < 0) { stat_reorder++; return 0; } /* duplicate or reordered past our window */
            if (delta > 0) {
                stat_seq_gap++;
                broken = 1;
                need_keyframe = 1;
                reset_frame();
                next_seq = seq;
            }
        } else {
            have_seq = 1;
            next_seq = seq;
        }
        next_seq = (uint16_t)(seq + 1);

        if (frame_has_ts && ts != frame_ts) {
            /* A previous access unit never got its marker packet. */
            stat_ts_gap++;
            broken = 1;
            need_keyframe = 1;
            reset_frame();
        }
        last_pkt_ms = h264rx_now_ms();
        if (!frame_has_ts) {
            frame_ts = ts;
            frame_has_ts = 1;
            frame_start_ms = last_pkt_ms;
        }
        if (frame_start_ms && last_pkt_ms - frame_start_ms > kFrameTimeoutMs) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return 0;
        }

        uint8_t type = p[0] & 0x1f;
        if (type >= 1 && type <= 23) {
            if (!add_nal(p, len)) return 0;
        } else if (type == 24) { /* STAP-A */
            size_t off = 1;
            while (off + 2 <= len) {
                size_t n = h264rx_get_be16(p + off);
                off += 2;
                if (n == 0 || off + n > len) break;
                if (!add_nal(p + off, n)) return 0;
                off += n;
            }
        } else if (type == 28) { /* FU-A */
            if (len < 2) return 0;
            uint8_t fu = p[1];
            int start = (fu & 0x80) != 0;
            int end = (fu & 0x40) != 0;
            if (start) {
                nalu.clear();
                try {
                    nalu.push_back((uint8_t)((p[0] & 0xe0) | (fu & 0x1f)));
                } catch (const std::bad_alloc &) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
                fu_active = 1;
            }
            if (!fu_active) return 0;
            if (len > 2) {
                if (nalu.size() + (len - 2) > kMaxNal) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
                try {
                    nalu.insert(nalu.end(), p + 2, p + len);
                } catch (const std::bad_alloc &) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
            }
            if (end) {
                bool ok = add_nal(nalu.data(), nalu.size());
                if (!ok) return 0;
                nalu.clear();
                fu_active = 0;
            }
        } else {
            /* Unsupported NAL types are ignored; the frame will fail to be a
             * keyframe and we ask for a new one. */
        }

        if (marker) {
            if (frame.empty()) return 0;
            out_frame = frame.data();
            out_len = frame.size();
            out_ts = frame_ts;
            out_idr = frame_has_idr;
            frame_ready = 1;
            last_frame_ms = h264rx_now_ms();
            stat_frames++;
            if (frame_has_idr) stat_idr_frames++;
            return 1;
        }
        return 0;
    }
};

#endif
