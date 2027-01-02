# BearSSL for the TV HTTPS client

Vendored BearSSL **0.6**, a small TLS 1.2 client (BearSSL implements no
TLS 1.3), for fetching HTTPS HLS playlists and segments in the loader.
It is plain C99, no exceptions/RTTI, and needs no allocator: contexts and
the I/O buffer are caller-owned.

## Provenance

- Source: `https://bearssl.org/bearssl-0.6.tar.gz`
- Tarball sha256:
  `6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14`
- Vendored 2026-12-30, unmodified: `inc/*.h` (13 public headers),
  `src/**/*.c` (277 files) plus the two internal headers
  `src/config.h` and `src/inner.h`, and `LICENSE.txt`.
  Not vendored: `tools/`, `test/`, `samples/`, the `*.t0` T0 sources,
  and the upstream Makefile. `src/config.h` is as shipped (every flag
  commented out, so platform autodetection in `src/inner.h` applies).
- Licence: MIT-style, Copyright (c) 2016 Thomas Pornin — see
  `LICENSE.txt` beside this file. Keep it with any redistribution.

## Trust anchors

`trust_anchors.h` (113 anchors, `TAs[]` / `TAs_NUM`) was generated with
the upstream `brssl` tool built from the same 0.6 tarball, from the
Mozilla root bundle published by curl:

- Input: `https://curl.se/ca/cacert.pem`
  (Mozilla data as of 2026-12-03; file sha256
  `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`,
  113 certificates)
- Command: `brssl ta cacert.pem > trust_anchors.h`

To regenerate (e.g. yearly, or when a root is distrusted): download a
fresh `cacert.pem` from curl.se, build `brssl` from the pinned tarball
(`make` in the extracted tree produces `build/brssl`), rerun the command
above, and replace `trust_anchors.h`. The header is plain C and also
compiles as C++ (designated initializers); include it in exactly one
translation unit, after `bearssl.h`, as the arrays are `static const`.

## Building

Both Makefiles compile every `src/**/*.c` with the loader/test C++
compiler driven as C (`-x c -std=c99 -O2 -fPIC -w`, include paths
`inc/` and `src/`): `base/loader/Makefile` into the payload, and
`base/build.mk` into the host `loader` test binary. There is no
separate BearSSL build step and no prebuilt library to refresh.

## Platform notes (PS5 payload)

- Entropy: BearSSL's system seeder (`br_prng_seeder_system()`) only
  knows RDRAND, `/dev/urandom` (autodetected on unix/linux/Apple), and
  Win32. On the PS5 payload target none of the OS paths is expected to
  be compiled in, and RDRAND support is a runtime CPUID check — do not
  rely on it. The client code must inject at least 128 bits of real
  randomness itself with `br_ssl_engine_inject_entropy()` before
  `br_ssl_client_reset()`, or the handshake fails with
  `BR_ERR_NO_RANDOM`.
- Validation time: `br_x509_minimal` autodetects `time()` only on
  unix/linux/Apple/Win32. Elsewhere the caller must set the time with
  `br_x509_minimal_set_time()` (days since 1 Jan 0 AD, seconds since
  midnight UTC; Unix epoch = day 719528), or certificate validation
  fails. A wrong console clock therefore breaks HTTPS even with
  correct anchors.
- Client profile: `br_ssl_client_init_full()` (all suites, TLS
  1.0–1.2). Restrict to TLS 1.2 afterwards with
  `br_ssl_engine_set_versions(&cc.eng, BR_TLS12, BR_TLS12)` if wanted.
  CDN HLS endpoints are served by ECDHE+AES-GCM / ChaCha20-Poly1305
  suites, which the full profile offers first.
