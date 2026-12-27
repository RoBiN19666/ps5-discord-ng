/* Host self-test for the bounded JSON escaper used by /api/status. */
#include <stdio.h>
#include <string.h>

#include "stream_json_util.h"

int main(void) {
    const char in[] = "a\"b\\c\nd\te\r\bf\x01" "f\xc3\xa9";
    const char want[] = "a\\\"b\\\\c\\nd\\te\\r\\bf\\u0001" "f\xc3\xa9";
    char out[128];
    json_escape(in, out, sizeof(out));
    if (strcmp(out, want) != 0) {
        fprintf(stderr, "json_escape mismatch:\n got  %s\n want %s\n", out, want);
        return 1;
    }

    char small[5];
    memset(small, 'X', sizeof(small));
    json_escape("abcdef", small, sizeof(small));
    if (small[4] != '\0' || strcmp(small, "abcd") != 0) {
        fprintf(stderr, "json_escape truncation failed\n");
        return 1;
    }

    char empty[1] = {'X'};
    json_escape("abc", empty, 0);
    if (empty[0] != 'X') {
        fprintf(stderr, "json_escape cap=0 wrote memory\n");
        return 1;
    }
    puts("json escape self-test ok");
    return 0;
}
