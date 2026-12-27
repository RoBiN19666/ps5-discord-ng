/*
 * Host end-to-end DAVE self-test for the stream_dave wrapper.
 *
 * It performs an MLS group setup with the libdave test external sender,
 * exchanges a commit/welcome, verifies E2EE activates, and round-trips
 * encrypted video/audio frames.  Requires a host build of libdave and mlspp
 * (see probes/run_dave_host_tests.sh).
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "external_sender.h"

extern "C" {
#include "stream_dave.h"
#include "stream_log.h"
}

using namespace discord::dave::test;

extern "C" void slog(const char *fmt, ...) {
    (void)fmt;
}

static int failures;

static void check(int ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "dave e2e FAILED: %s\n", what);
        failures++;
    }
}

static uint16_t add_tid(uint16_t tid, std::vector<uint8_t> &out,
                        const std::vector<uint8_t> &body) {
    out.resize(body.size() + 2);
    out[0] = (uint8_t)(tid >> 8);
    out[1] = (uint8_t)(tid & 0xff);
    if (!body.empty()) std::memcpy(out.data() + 2, body.data(), body.size());
    return tid;
}

static int roundtrip(stream_dave_t *sender, stream_dave_t *receiver,
                     int video, uint32_t ssrc, size_t len) {
    std::vector<uint8_t> plain(len);
    for (size_t i = 0; i < len; ++i) plain[i] = (uint8_t)(i * 37u + len);
    if (video && len >= 5) {
        plain[0] = 0;
        plain[1] = 0;
        plain[2] = 0;
        plain[3] = 1;
        plain[4] = 0x65; /* IDR NAL header, Annex B */
    }
    std::vector<uint8_t> cipher(len * 2 + 64);
    std::vector<uint8_t> out(len + 64);
    size_t cipher_len = 0, out_len = 0;
    int rc = stream_dave_encrypt(sender, video, ssrc, plain.data(), plain.size(),
                                 cipher.data(), cipher.size(), &cipher_len);
    check(rc == 0 && cipher_len > 0, "encrypt");
    if (rc != 0) return 0;
    rc = stream_dave_decrypt(receiver, video, cipher.data(), cipher_len,
                             out.data(), out.size(), &out_len);
    check(rc == 0, "decrypt");
    check(out_len == plain.size(), "decrypted length");
    check(out_len == plain.size() &&
              std::memcmp(out.data(), plain.data(), plain.size()) == 0,
          "decrypted content");
    return rc == 0;
}

int main(void) {
    const uint64_t group_id = 1234567890;
    const char *user1 = "111111111111111111";
    const char *user2 = "222222222222222222";
    const uint32_t video_ssrc = 5000;
    const uint32_t audio_ssrc = 5001;

    stream_dave_t *d1 = stream_dave_create();
    stream_dave_t *d2 = stream_dave_create();
    check(d1 != nullptr && d2 != nullptr, "create sessions");
    if (!d1 || !d2) return 1;

    uint8_t *kp1 = nullptr, *kp2 = nullptr;
    size_t kp1_len = 0, kp2_len = 0;
    check(stream_dave_init(d1, 1, group_id, user1, video_ssrc, audio_ssrc,
                           &kp1, &kp1_len) == 0,
          "init session 1");
    check(stream_dave_init(d2, 1, group_id, user2, video_ssrc, audio_ssrc,
                           &kp2, &kp2_len) == 0,
          "init session 2");
    check(kp1 && kp1_len > 0 && kp2 && kp2_len > 0, "key packages");
    if (!kp2 || kp2_len == 0) {
        std::fprintf(stderr, "dave e2e: missing key package\n");
        return 1;
    }

    ExternalSender ext(1, group_id);
    std::vector<uint8_t> ext_pkg = ext.GetMarshalledExternalSender();
    stream_dave_on_external_sender(d1, ext_pkg.data(), ext_pkg.size());
    stream_dave_on_external_sender(d2, ext_pkg.data(), ext_pkg.size());
    stream_dave_add_user(d1, user2);
    stream_dave_add_user(d2, user1);

    std::vector<uint8_t> joiner_pkg(kp2, kp2 + kp2_len);
    std::vector<uint8_t> proposal = ext.ProposeAdd(0, joiner_pkg);
    uint8_t *cw = nullptr;
    size_t cw_len = 0;
    stream_dave_on_proposals(d1, proposal.data(), proposal.size(), &cw, &cw_len);
    check(cw && cw_len > 0, "commit/welcome produced");
    if (!cw || cw_len == 0) return 1;

    auto commit_welcome = ext.SplitCommitWelcome(std::vector<uint8_t>(cw, cw + cw_len));
    std::free(cw);
    check(!commit_welcome.first.empty(), "commit non-empty");
    check(!commit_welcome.second.empty(), "welcome non-empty");

    std::vector<uint8_t> commit_msg, welcome_msg;
    add_tid(0, commit_msg, commit_welcome.first);
    add_tid(0, welcome_msg, commit_welcome.second);

    uint16_t tid = 1;
    int send_ready = 1, invalid = 1;
    stream_dave_on_commit(d1, commit_msg.data(), commit_msg.size(), &tid,
                          &send_ready, &invalid);
    check(tid == 0 && !invalid && !send_ready, "creator commit");
    tid = 1;
    send_ready = 1;
    invalid = 1;
    stream_dave_on_welcome(d2, welcome_msg.data(), welcome_msg.size(), &tid,
                           &send_ready, &invalid);
    check(tid == 0 && !invalid && !send_ready, "joiner welcome");
    check(stream_dave_active_version(d1) == 1, "creator E2EE v1");
    check(stream_dave_active_version(d2) == 1, "joiner E2EE v1");

    stream_dave_set_remote_user(d1, user2);
    stream_dave_set_remote_user(d2, user1);

    for (int i = 0; i < 8; ++i) {
        check(roundtrip(d1, d2, 1, video_ssrc, 200u + (size_t)i * 97u), "video d1->d2");
        check(roundtrip(d1, d2, 0, audio_ssrc, 80u + (size_t)i * 7u), "audio d1->d2");
        check(roundtrip(d2, d1, 1, video_ssrc, 150u + (size_t)i * 37u), "video d2->d1");
        check(roundtrip(d2, d1, 0, audio_ssrc, 60u + (size_t)i * 5u), "audio d2->d1");
    }

    std::free(kp1);
    std::free(kp2);
    stream_dave_destroy(d1);
    stream_dave_destroy(d2);
    if (failures) {
        std::fprintf(stderr, "dave e2e: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("dave e2e ok\n");
    return 0;
}
