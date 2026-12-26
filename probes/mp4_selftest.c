/* Host-side self-test for stream/stream_mp4.c.
 * Run from a directory prepared by probes/mp4_selftest_prepare.py.
 * Produces video.mp4 and audio.mp4 (fragmented MP4) verified with ffprobe. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream_mp4.h"

static unsigned char *readfile(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long s = ftell(f);
    rewind(f);
    unsigned char *b = (unsigned char *)malloc((size_t)s);
    if (b && fread(b, 1, (size_t)s, f) != (size_t)s) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *n = (size_t)s;
    return b;
}

int main(void) {
    size_t sn = 0, pn = 0, olen = 0;
    unsigned char *sps = readfile("sps.bin", &sn);
    unsigned char *pps = readfile("pps.bin", &pn);
    unsigned char *out = NULL;
    if (!sps || !pps) { puts("missing sps/pps"); return 1; }

    if (stream_mp4_video_init(sps, sn, pps, pn, 640, 360, &out, &olen) != 0) {
        puts("video init failed");
        return 1;
    }
    FILE *vo = fopen("video.mp4", "wb");
    fwrite(out, 1, olen, vo);
    stream_mp4_free(out);

    FILE *vf = fopen("video_frames.bin", "rb");
    unsigned int hdr[4];
    unsigned seq = 1;
    while (vf && fread(hdr, 4, 4, vf) == 4) {
        unsigned char *f = (unsigned char *)malloc(hdr[0]);
        if (!f || fread(f, 1, hdr[0], vf) != hdr[0]) { puts("short video frame"); return 1; }
        if (stream_mp4_video_fragment(f, hdr[0], hdr[2], hdr[3], (int)hdr[1], seq++, &out, &olen) != 0) {
            puts("video fragment failed");
            return 1;
        }
        fwrite(out, 1, olen, vo);
        stream_mp4_free(out);
        free(f);
    }
    if (vf) fclose(vf);
    fclose(vo);

    if (stream_mp4_audio_init(48000, 2, &out, &olen) != 0) {
        puts("audio init failed");
        return 1;
    }
    FILE *ao = fopen("audio.mp4", "wb");
    fwrite(out, 1, olen, ao);
    stream_mp4_free(out);

    FILE *af = fopen("audio_frames.bin", "rb");
    unsigned int ah[3];
    seq = 1;
    while (af && fread(ah, 4, 3, af) == 3) {
        unsigned char *f = (unsigned char *)malloc(ah[0]);
        if (!f || fread(f, 1, ah[0], af) != ah[0]) { puts("short audio frame"); return 1; }
        if (stream_mp4_audio_fragment(f, ah[0], ah[1], ah[2], seq++, &out, &olen) != 0) {
            puts("audio fragment failed");
            return 1;
        }
        fwrite(out, 1, olen, ao);
        stream_mp4_free(out);
        free(f);
    }
    if (af) fclose(af);
    fclose(ao);

    puts("ok");
    return 0;
}
