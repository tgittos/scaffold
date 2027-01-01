/*
 * tg_probe — find tgk's `tg` executable on PATH and describe how to install it.
 *
 * The platform hint table is a pure function of a platform id string so every
 * entry is testable without running on that platform. The only identity tgk
 * publishes for itself is the `tg` binary; `tg serve` speaks protocol 1.3 and
 * the pinned release is v0.2.0 (`tg --version` prints "Version: 0.2.0").
 */
#ifndef TG_PROBE_H
#define TG_PROBE_H

#include <stddef.h>

/* The tgk release this plugin is written against (protocol 1.3). */
#define TG_PINNED_VERSION "0.2.0"

/* This host's platform id: "macos-arm64", "macos-x86_64", "linux-x86_64",
 * "linux-arm64", "linux-debian", or "unsupported". The architecture is a
 * compile-time macro (cosmopolitan builds one half per architecture), the OS
 * comes from uname() at run time, and Debian/Ubuntu from /etc/os-release. */
const char *tg_platform_id(void);

/* The install hint for a platform id. Pure: every id the plugin can report,
 * plus "unsupported", has an entry, and an unknown id falls back to the
 * unsupported text. */
const char *tg_platform_hint(const char *platform);

/* The install hint for this host. */
const char *tg_hint(void);

/* 1 when `tg` is an executable regular file in one of PATH's directories
 * (access(X_OK), no shell), with its absolute path copied into `out`.
 * 0 when it is not on PATH. `out` is always NUL-terminated. */
int tg_probe_path(char *out, size_t len);

/* 1 when `tg --version` reports a release at least TG_PINNED_VERSION, with
 * the reported version copied into `version` (may be NULL) as "0.2.0".
 * 0 when it is older, unparseable, or the probe could not run it. */
int tg_probe_version(const char *path, char *version, size_t len);

#endif
