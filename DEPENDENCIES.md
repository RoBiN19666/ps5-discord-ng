# Dependencies

The source code in this repository is under the [MIT License](LICENSE). The released `ps5-discord-ng.elf` includes GPLv3+ code from the PS5 Payload SDK, so the binary is distributed under the [GNU GPL v3](licenses/GPL-3.0.txt).

License texts for the libraries are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

## Libraries linked into `ps5-discord-ng.elf`

[`probes/build_dave_test.sh`](probes/build_dave_test.sh) downloads and builds these at the exact versions below.

| Library | Version | License | Used for |
|---|---|---|---|
| [libdave](https://github.com/discord/libdave) | 1.3.0 (`b5463c4`) | MIT | End-to-end encryption (DAVE) for Go Live |
| [mlspp](https://github.com/cisco/mlspp) | `1cc50a1` (the version libdave asks for) | BSD-2-Clause | MLS key exchange for libdave |
| [BoringSSL](https://github.com/google/boringssl) | `e9c7cc6` | Apache-2.0 | TLS and encryption |
| [nlohmann/json](https://github.com/nlohmann/json) | `3220638` | MIT | JSON parsing |
| [Opus](https://github.com/xiph/opus) | 1.5.2 (`ddbe483`) | BSD-3-Clause | Native watch audio decoder and backup audio encoder |
| Edge264 (`third_party/edge264`) | `db888b8` | BSD-3-Clause | Software H.264 decoder used when the payload process has no direct memory |
| [stb_image_write](https://github.com/nothings/stb) | v1.19 (`stream/stb_image_write.h`) | MIT or public domain | JPEG frame encoding for the PiP/ShellUI image path |

Edge264 is vendored under `third_party/edge264`; its upstream commit is recorded in `SOURCE_COMMIT.txt`, and the host-checks workflow verifies that this file and its BSD license are present. Local teardown backports are listed in `third_party/edge264/LOCAL_PATCHES.md`. Update all Edge264 sources together and update the recorded commit and local-patch notes when bumping it.

## Discord interface assets

The ELF embeds four original Discord interface sounds (`stream/sounds/*.pcm`)
and the Discord notification icon (`stream/sounds/discord_notify.png`). Sources,
hash values and provenance are in [`stream/sounds/README.md`](stream/sounds/README.md).
These files are the property of Discord, Inc. and are not covered by the MIT
license of this repository; they are included for compatibility with the
Discord client. Builds that redistribute the ELF should review that note.

The script makes two small source changes: BoringSSL gets its random bytes from `arc4random_buf` instead of `getentropy`, and two mlspp libraries this project doesn't use are left out of the build.

To change a version, update it here and in the script, then delete that library's `.a` files from `~/dave-ps5-test/prefix/lib` so it gets rebuilt.

`probes/build_dave_test.sh` installs into `~/dave-ps5-test/prefix`. If you use another location, set `DAVE_PREFIX` to that prefix when running `src/build_payload.sh`.

## PS5 Payload SDK

| Dependency | Version | License |
|---|---|---|
| [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) | `dfcd88c` or newer | GPL-3.0-or-later, except where a file says otherwise |

The SDK's startup code and its LLVM C++ runtime (libc++, libc++abi, libunwind) are linked into the ELF.

SDK release v0.50 is too old: support for 14.23, 14.40 and 14.42 was added after it. Until a newer release is out, build the SDK from source.

## Build tools

These are not included in the ELF. Other recent versions should work too.

| Tool | Tested version |
|---|---|
| `clang`, `ld.lld` and LLVM tools | 21.1.8 |
| CMake | 4.2.3 |
| `bash`, `git`, `make`, `python3`, binutils | Any recent version |

Rebuilding the Hermes deltas also needs Node.js. Normal builds don't.
