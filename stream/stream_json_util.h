#ifndef STREAM_JSON_UTIL_H
#define STREAM_JSON_UTIL_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Bounded JSON string escaping for the C HTTP API. Always NUL-terminates. */
static inline void json_escape(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    size_t o = 0;
    if (in) {
        for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < cap; p++) {
            unsigned char c = *p;
            const char *rep = NULL;
            char ubuf[7];
            if (c == '"') rep = "\\\"";
            else if (c == '\\') rep = "\\\\";
            else if (c == '\n') rep = "\\n";
            else if (c == '\r') rep = "\\r";
            else if (c == '\t') rep = "\\t";
            else if (c == '\b') rep = "\\b";
            else if (c == '\f') rep = "\\f";
            else if (c < 0x20) {
                snprintf(ubuf, sizeof(ubuf), "\\u%04x", (unsigned)c);
                rep = ubuf;
            }
            if (rep) {
                size_t rl = strlen(rep);
                if (o + rl >= cap) break;
                memcpy(out + o, rep, rl);
                o += rl;
            } else {
                out[o++] = (char)c;
            }
        }
    }
    out[o] = '\0';
}

#endif
