/*
 * tg_probe — PATH search for `tg` and per-platform install hints.
 */
#include "tg_probe.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

/* The OS is read at run time: a cosmopolitan fat binary compiles one half per
 * OS and neither __APPLE__ nor __linux__ is defined for either. */
static const char *host_os(void) {
    struct utsname info;
    if (uname(&info) != 0) return "other";
    if (strcmp(info.sysname, "Darwin") == 0) return "macos";
    if (strcmp(info.sysname, "Linux") == 0) return "linux";
    return "other";
}

static const char *host_arch(void) {
#if defined(__aarch64__) || defined(__arm64__) || defined(__ARM64__)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#else
    return "other";
#endif
}

static int file_is_executable(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode)) return 0;
    return access(path, X_OK) == 0;
}

/* Debian or Ubuntu: the hint is the .deb, not the tarball. */
static int is_debian_like(void) {
    FILE *f = fopen("/etc/os-release", "r");
    if (!f) return 0;
    char line[256];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "ID=", 3) == 0 || strncmp(line, "ID_LIKE=", 8) == 0) {
            if (strstr(line, "debian") || strstr(line, "ubuntu")) found = 1;
        }
    }
    fclose(f);
    return found;
}

const char *tg_platform_id(void) {
    const char *os = host_os();
    const char *arch = host_arch();
    if (strcmp(os, "macos") == 0) return strcmp(arch, "arm64") == 0 ? "macos-arm64" : "macos-x86_64";
    if (strcmp(os, "linux") == 0) {
        if (strcmp(arch, "x86_64") == 0) return is_debian_like() ? "linux-debian" : "linux-x86_64";
        if (strcmp(arch, "arm64") == 0) return is_debian_like() ? "linux-debian" : "linux-arm64";
    }
    return "unsupported";
}

const char *tg_platform_hint(const char *platform) {
    static const struct {
        const char *id;
        const char *hint;
    } kHints[] = {
        {"macos-arm64", "install tgk with brew install --cask tgk, then restart scaffold; tg doctor checks the install"},
        {"linux-debian", "install the tgk .deb for Debian/Ubuntu, then restart scaffold; tg doctor checks the install"},
        {"linux-x86_64", "unpack the tgk Linux x86-64 tarball and put tg on PATH, then restart scaffold; tg doctor checks the install"},
        {"linux-arm64", "tgk has no Linux arm64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64"},
        {"macos-x86_64", "tgk has no macOS x86-64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64"},
        {"unsupported", "tgk has no build for this platform: media views need macOS arm64, Debian/Ubuntu or Linux x86-64"},
    };
    if (platform == NULL) return kHints[sizeof(kHints) / sizeof(kHints[0]) - 1].hint;
    for (size_t i = 0; i < sizeof(kHints) / sizeof(kHints[0]); i++) {
        if (strcmp(kHints[i].id, platform) == 0) return kHints[i].hint;
    }
    return kHints[sizeof(kHints) / sizeof(kHints[0]) - 1].hint;
}

const char *tg_hint(void) { return tg_platform_hint(tg_platform_id()); }

int tg_probe_path(char *out, size_t len) {
    if (out == NULL || len == 0) return 0;
    out[0] = '\0';
    const char *path = getenv("PATH");
    if (path == NULL || path[0] == '\0') return 0;
    const char *p = path;
    while (*p != '\0') {
        const char *end = strchr(p, ':');
        const size_t dir_len = end != NULL ? (size_t)(end - p) : strlen(p);
        if (dir_len > 0 && dir_len < len) {
            char candidate[4096];
            const int n = snprintf(candidate, sizeof(candidate), "%.*s/tg", (int)dir_len, p);
            if (n > 0 && (size_t)n < sizeof(candidate) && (size_t)n < len && file_is_executable(candidate)) {
                memcpy(out, candidate, (size_t)n + 1);
                return 1;
            }
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return 0;
}

/* Read a run's whole output into `buf` until EOF or `deadline_ms` elapses, then
 * reap it. Used only for `tg --version`, which prints one line and exits. */
static int run_and_capture(const char *path, const char *arg, char *buf, size_t len, int deadline_ms) {
    if (len == 0) return 0;
    buf[0] = '\0';
    int fds[2];
    if (pipe(fds) != 0) return 0;
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    if (pid == 0) {
        close(fds[0]);
        const int devnull_in = open("/dev/null", O_RDONLY);
        if (devnull_in >= 0) {
            dup2(devnull_in, 0);
            close(devnull_in);
        }
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 2);
            close(devnull);
        }
        dup2(fds[1], 1);
        close(fds[1]);
        char *const argv[] = {(char *)path, (char *)arg, NULL};
        execv(path, argv);
        _exit(127);
    }
    close(fds[1]);
    size_t used = 0;
    for (;;) {
        struct pollfd p = {.fd = fds[0], .events = POLLIN};
        const int pr = poll(&p, 1, deadline_ms);
        if (pr <= 0) break;
        char chunk[128];
        const ssize_t n = read(fds[0], chunk, sizeof(chunk));
        if (n <= 0) break;
        const size_t take = (size_t)n < len - 1 - used ? (size_t)n : len - 1 - used;
        memcpy(buf + used, chunk, take);
        used += take;
        if (used >= len - 1) break;
    }
    buf[used] = '\0';
    close(fds[0]);
    int status = 0;
    for (int waited = 0; waited < 200; waited += 10) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return 0;
}

/* Parse "1.2.3" at the start of `p`; 1 when three numbers were read. */
static int parse_version(const char *p, int *major, int *minor, int *patch) {
    int a = 0, b = 0, c = 0;
    int consumed = 0;
    if (sscanf(p, "%d.%d.%d%n", &a, &b, &c, &consumed) != 3 || consumed == 0) return 0;
    *major = a;
    *minor = b;
    *patch = c;
    return 1;
}

int tg_probe_version(const char *path, char *version, size_t len) {
    if (version != NULL && len > 0) version[0] = '\0';
    if (path == NULL || path[0] == '\0') return 0;
    char output[128];
    if (!run_and_capture(path, "--version", output, sizeof(output), 500)) return 0;
    int major = 0, minor = 0, patch = 0;
    int found = 0;
    for (const char *p = output; *p != '\0'; p++) {
        if (*p >= '0' && *p <= '9' && parse_version(p, &major, &minor, &patch)) {
            found = 1;
            break;
        }
    }
    if (!found) return 0;
    if (version != NULL && len > 0) snprintf(version, len, "%d.%d.%d", major, minor, patch);
    if (major != 0) return major > 0;
    if (minor != 2) return minor > 2;
    return patch >= 0;
}
