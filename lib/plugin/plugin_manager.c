#define LOG_MODULE     LOG_MOD_PLUGIN
#define LOG_MODULE_STR "plugin"
#include "../util/log.h"
#include "plugin_manager.h"
#include "../util/app_home.h"
#include "../util/config.h"
#include "../util/interrupt.h"
#include "../ui/tui/app/ui.h"
#include <cJSON.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <sys/resource.h>

char *plugin_manager_get_plugins_dir(void) {
    return app_home_path("plugins");
}

void plugin_manager_init(PluginManager *mgr) {
    if (!mgr) return;
    memset(mgr, 0, sizeof(PluginManager));
    pthread_mutex_init(&mgr->events_lock, NULL);
    for (int i = 0; i < MAX_PLUGINS; i++) {
        pthread_mutex_init(&mgr->plugins[i].outbox_lock, NULL);
    }
    mgr->wake.read_fd = -1;
    mgr->wake.write_fd = -1;
}

void plugin_manager_set_context(PluginManager *mgr, const char *mode, const char *session_id) {
    if (!mgr) return;
    snprintf(mgr->mode, sizeof(mgr->mode), "%s", mode ? mode : "");
    snprintf(mgr->session_id, sizeof(mgr->session_id), "%s", session_id ? session_id : "");
}

int plugin_manager_discover(PluginManager *mgr) {
    if (!mgr) return -1;

    char *plugins_dir = plugin_manager_get_plugins_dir();
    if (!plugins_dir) {
        LOG_ERROR("Plugin: failed to resolve plugins directory");
        return 0;
    }

    DIR *dir = opendir(plugins_dir);
    if (!dir) {
        LOG_DEBUG("Plugin: no plugins directory at %s", plugins_dir);
        free(plugins_dir);
        return 0;
    }

    int discovered = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && mgr->count < MAX_PLUGINS) {
        if (entry->d_name[0] == '.') continue;

        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", plugins_dir, entry->d_name);

        struct stat lst;
        if (lstat(path, &lst) != 0) continue;
        if (S_ISLNK(lst.st_mode)) {
            LOG_DEBUG("Plugin: skipping symlink %s", path);
            continue;
        }
        if (!S_ISREG(lst.st_mode)) continue;
        if (!(lst.st_mode & S_IXUSR)) continue;

        mgr->plugins[mgr->count].path = strdup(path);
        if (!mgr->plugins[mgr->count].path) continue;

        mgr->plugins[mgr->count].pid = 0;
        mgr->plugins[mgr->count].stdin_fd = -1;
        mgr->plugins[mgr->count].stdout_fd = -1;
        mgr->plugins[mgr->count].initialized = 0;
        mgr->plugins[mgr->count].request_id = 1;
        mgr->plugins[mgr->count].owner = mgr;
        pthread_mutex_init(&mgr->plugins[mgr->count].ipc_lock, NULL);
        mgr->count++;
        discovered++;

        LOG_DEBUG("Plugin: discovered %s", path);
    }

    closedir(dir);
    free(plugins_dir);

    LOG_INFO("Plugin: discovered %d plugin(s)", discovered);
    return discovered;
}

/* The plugin executable's basename: the only identity known before execve
 * (the manifest name arrives in the initialize reply). */
static const char *plugin_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* Plugins that get unlimited hard rlimits: the built-in "media" plus the
 * config key plugin_unrestricted. Every other plugin keeps soft = hard. */
static int plugin_is_unrestricted(const char *path) {
    const char *base = plugin_basename(path);
    if (strcmp(base, "media") == 0) return 1;
    const agent_config_t *cfg = config_get();
    if (!cfg) return 0;
    for (size_t i = 0; i < cfg->plugin_unrestricted_count; i++) {
        if (cfg->plugin_unrestricted[i] && strcmp(cfg->plugin_unrestricted[i], base) == 0) return 1;
    }
    return 0;
}

static int spawn_plugin(PluginProcess *plugin) {
    if (!plugin || !plugin->path) return -1;
    const int unrestricted = plugin_is_unrestricted(plugin->path);

    int stdin_pipe[2], stdout_pipe[2];

    if (pipe2(stdin_pipe, O_CLOEXEC) == -1) {
        LOG_ERROR("Plugin: failed to create stdin pipe: %s", strerror(errno));
        return -1;
    }

    if (pipe2(stdout_pipe, O_CLOEXEC) == -1) {
        LOG_ERROR("Plugin: failed to create stdout pipe: %s", strerror(errno));
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        LOG_ERROR("Plugin: fork failed: %s", strerror(errno));
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        /* Child process */

        /* Its own session keeps the terminal's Ctrl+C and Ctrl+Z away
         * from the plugin; scaffold decides what a Ctrl+C cancels. */
        setsid();

        /* Cap resources for the plugin subprocess. A gated plugin keeps the
         * same soft limits with an unlimited hard limit, so it can raise its
         * own soft limits before the handshake; every other plugin cannot. */
        struct rlimit rl;
        rl.rlim_cur = 512 * 1024 * 1024;
        rl.rlim_max = unrestricted ? RLIM_INFINITY : rl.rlim_cur;
        setrlimit(RLIMIT_AS, &rl);    /* 512MB virtual memory */
        rl.rlim_cur = 30;
        rl.rlim_max = unrestricted ? RLIM_INFINITY : rl.rlim_cur;
        setrlimit(RLIMIT_CPU, &rl);   /* 30s CPU time */
        rl.rlim_cur = 50 * 1024 * 1024;
        rl.rlim_max = unrestricted ? RLIM_INFINITY : rl.rlim_cur;
        setrlimit(RLIMIT_FSIZE, &rl); /* 50MB file size */

        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdin_pipe[0]);
        close(stdout_pipe[1]);

        /* Close inherited FDs (SQLite connections, pipes, etc.).
         * Iterate /proc/self/fd to avoid a potentially huge brute-force loop
         * (sysconf(_SC_OPEN_MAX) can be 1M+ on modern Linux). */
        DIR *fddir = opendir("/proc/self/fd");
        if (fddir) {
            int dirfd_num = dirfd(fddir);
            struct dirent *fde;
            while ((fde = readdir(fddir)) != NULL) {
                int fd = atoi(fde->d_name);
                if (fd > STDERR_FILENO && fd != dirfd_num) {
                    close(fd);
                }
            }
            closedir(fddir);
        } else {
            long max_fd = sysconf(_SC_OPEN_MAX);
            if (max_fd < 0 || max_fd > 4096) max_fd = 4096;
            for (int fd = STDERR_FILENO + 1; fd < (int)max_fd; fd++) {
                close(fd);
            }
        }

        /* Sanitize environment: only pass through safe variables.
         * Prevents leaking API keys and credentials to plugin subprocesses. */
        static const char *safe_vars[] = {
            "PATH", "HOME", "LANG", "LC_ALL", "TERM", "USER", "LOGNAME",
            "TMPDIR", "TZ", "HERDR_ENV", "HERDR_SOCKET_PATH", "HERDR_PANE_ID",
            "XDG_RUNTIME_DIR", "PULSE_SERVER",
            "TERM_PROGRAM", "TERM_PROGRAM_VERSION", "COLORTERM", "KITTY_WINDOW_ID",
            "LC_TERMINAL", "SSH_CONNECTION", "SSH_TTY", "DISPLAY", "WAYLAND_DISPLAY",
            NULL
        };
        char *safe_env[sizeof(safe_vars) / sizeof(safe_vars[0]) + 1] = {0};
        int env_idx = 0;
        for (int v = 0; safe_vars[v]; v++) {
            char *val = getenv(safe_vars[v]);
            if (val) {
                size_t klen = strlen(safe_vars[v]);
                size_t vlen = strlen(val);
                char *entry = malloc(klen + 1 + vlen + 1);
                if (entry) {
                    memcpy(entry, safe_vars[v], klen);
                    entry[klen] = '=';
                    memcpy(entry + klen + 1, val, vlen + 1);
                    safe_env[env_idx++] = entry;
                }
            }
        }
        /* Always set, even when the parent has none, because --home overrides
         * the default location. */
        const char *home = app_home_get();
        if (home) {
            static const char home_var[] = "SCAFFOLD_HOME=";
            size_t hlen = strlen(home);
            char *entry = malloc(sizeof(home_var) - 1 + hlen + 1);
            if (entry) {
                memcpy(entry, home_var, sizeof(home_var) - 1);
                memcpy(entry + sizeof(home_var) - 1, home, hlen + 1);
                safe_env[env_idx++] = entry;
            }
        }
        safe_env[env_idx] = NULL;

        char *argv[] = { plugin->path, NULL };
        execve(plugin->path, argv, safe_env);
        _exit(1);
    }

    /* Parent */
    close(stdin_pipe[0]);
    close(stdout_pipe[1]);

    plugin->pid = pid;
    plugin->stdin_fd = stdin_pipe[1];
    plugin->stdout_fd = stdout_pipe[0];

    /* Non-blocking reads */
    int flags = fcntl(plugin->stdout_fd, F_GETFL, 0);
    fcntl(plugin->stdout_fd, F_SETFL, flags | O_NONBLOCK);

    LOG_INFO("Plugin: spawned %s (pid %d)", plugin->path, pid);
    return 0;
}

#define INTERRUPT_LINE "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/interrupt\"}\n"

/* Caller holds events_lock. */
static void format_status_locked(const PluginManager *mgr, char *buf, size_t size) {
    size_t used = 0;
    buf[0] = '\0';
    for (int i = 0; i < mgr->count; i++) {
        const char *seg = mgr->plugins[i].status;
        if (!seg[0]) continue;
        int n = snprintf(buf + used, size - used, "%s%s", used ? "  " : "", seg);
        if (n < 0 || (size_t)n >= size - used) break;
        used += (size_t)n;
    }
}

void plugin_manager_format_status(PluginManager *mgr, char *buf, size_t size) {
    if (!buf || size == 0) return;
    buf[0] = '\0';
    if (!mgr) return;
    pthread_mutex_lock(&mgr->events_lock);
    format_status_locked(mgr, buf, size);
    pthread_mutex_unlock(&mgr->events_lock);
}

static void set_status(PluginProcess *plugin, const char *text) {
    PluginManager *mgr = plugin->owner;
    if (!mgr) return;
    pthread_mutex_lock(&mgr->events_lock);
    if (strcmp(plugin->status, text) != 0) {
        snprintf(plugin->status, sizeof(plugin->status), "%s", text);
        char footer[MAX_PLUGINS * (sizeof(plugin->status) + 2)];
        format_status_locked(mgr, footer, sizeof(footer));
        ui_status_plugins(footer);
    }
    pthread_mutex_unlock(&mgr->events_lock);
}

/* Takes ownership of text. */
static void queue_input(PluginProcess *plugin, char *text) {
    if (!text[strspn(text, " \t\r\n\f\v")]) {
        free(text);
        return;
    }
    PluginManager *mgr = plugin->owner;
    if (mgr) pthread_mutex_lock(&mgr->events_lock);
    if (!mgr || !mgr->input_enabled) {
        if (mgr) pthread_mutex_unlock(&mgr->events_lock);
        if (!plugin->input_drop_logged) {
            LOG_DEBUG("Plugin %s: input/submit is accepted only by the interactive REPL; dropping it",
                      plugin->path);
            plugin->input_drop_logged = 1;
        }
        free(text);
        return;
    }
    char **grown = realloc(mgr->inbox, (size_t)(mgr->inbox_count + 1) * sizeof(*grown));
    if (grown) {
        mgr->inbox = grown;
        mgr->inbox[mgr->inbox_count++] = text;
        pipe_notifier_send(&mgr->wake, 'i');
    } else {
        free(text);
    }
    pthread_mutex_unlock(&mgr->events_lock);
}

/* An id-less line: one of the messages a plugin sends unasked. */
static void handle_notification(PluginProcess *plugin, const char *line) {
    char *text = NULL;
    switch (plugin_protocol_parse_notification(line, &text)) {
    case PLUGIN_NOTIFY_INPUT_SUBMIT:
        queue_input(plugin, text);
        return;
    case PLUGIN_NOTIFY_STATUS_SET: {
        char segment[sizeof(plugin->status)];
        plugin_protocol_sanitize_text(segment, sizeof(segment), text, PLUGIN_STATUS_MAX_CELLS);
        set_status(plugin, segment);
        break;
    }
    case PLUGIN_NOTIFY_NOTICE:
        plugin_protocol_show_notice_text(plugin->manifest.name, text);
        break;
    case PLUGIN_NOTIFY_NONE:
        LOG_DEBUG("Plugin %s: discarding unrecognized line without an id", plugin->path);
        break;
    }
    free(text);
}

/* --- Media notification routing (plugin -> host) --- */

static PluginMediaRouteFn g_media_route;

void plugin_manager_set_media_route(PluginMediaRouteFn fn) {
    g_media_route = fn;
}

/* One debug log per plugin for media lines that go nowhere: no route hook is
 * installed, or the plugin did not declare the media capability. */
static void log_media_dropped(PluginProcess *plugin) {
    if (plugin->media_drop_logged) return;
    plugin->media_drop_logged = 1;
    LOG_DEBUG("Plugin %s: dropping media/... notifications", plugin->path ? plugin->path : "?");
}

/* An id-less line starting with PLUGIN_MEDIA_NOTIFY_PREFIX. Only a plugin
 * whose manifest declares the "media" capability may send one. `dropped` marks
 * the captured prefix of an overlong line the reader dropped. */
static void route_media_line(PluginProcess *plugin, const char *line, int dropped) {
    if (!plugin_manifest_capability(&plugin->manifest, "media") || !g_media_route) {
        log_media_dropped(plugin);
        return;
    }
    g_media_route(plugin->manifest.name ? plugin->manifest.name : "?", line, dropped);
}

/* Consumes the complete lines in plugin->rbuf, leaving a partial one.
 * Id-less lines are handled; returns a heap copy of the first whose numeric
 * "id" is expected_id (< 0: none is awaited), dropping other replies. */
static char *drain_lines(PluginProcess *plugin, int expected_id, int *oom) {
    char *match = NULL;
    size_t start = 0;
    for (;;) {
        char *line = plugin->rbuf + start;
        char *nl = memchr(line, '\n', plugin->rbuf_used - start);
        if (!nl) break;
        size_t len = (size_t)(nl - line);
        *nl = '\0';
        if (strncmp(line, PLUGIN_MEDIA_NOTIFY_PREFIX, sizeof(PLUGIN_MEDIA_NOTIFY_PREFIX) - 1) == 0) {
            /* The media route matches the prefix before any JSON parse. */
            route_media_line(plugin, line, 0);
        } else {
            cJSON *msg = cJSON_Parse(line);
            const cJSON *id = msg ? cJSON_GetObjectItemCaseSensitive(msg, "id") : NULL;
            if (!id) {
                handle_notification(plugin, line);
            } else if (!match && expected_id >= 0 && cJSON_IsNumber(id) &&
                       id->valuedouble == (double)expected_id) {
                match = malloc(len + 1);
                if (match) memcpy(match, line, len + 1);
                else *oom = 1;
            } else {
                LOG_DEBUG("Plugin %s: discarding a reply no request is waiting for", plugin->path);
            }
            cJSON_Delete(msg);
        }
        start += len + 1;
    }
    memmove(plugin->rbuf, plugin->rbuf + start, plugin->rbuf_used - start);
    plugin->rbuf_used -= start;
    return match;
}

/* A line filled plugin->rbuf to PLUGIN_MAX_RESPONSE_BYTES with no newline:
 * keep its first PLUGIN_LINE_PREFIX_MAX bytes for identification and start
 * discarding the rest of it. */
static void begin_overlong_line(PluginProcess *plugin) {
    size_t n = plugin->rbuf_used < PLUGIN_LINE_PREFIX_MAX ? plugin->rbuf_used
                                                          : PLUGIN_LINE_PREFIX_MAX;
    memcpy(plugin->line_prefix, plugin->rbuf, n);
    plugin->line_prefix[n] = '\0';
    plugin->rbuf_used = 0;
    plugin->overlong = 1;
    LOG_ERROR("Plugin %s: dropping a line over %d bytes",
              plugin->path ? plugin->path : "?", PLUGIN_MAX_RESPONSE_BYTES);
}

/* Consumes the rest of an overlong line. Returns 2 when its newline was found
 * (bytes after it, if any, are in rbuf), 0 when nothing more is readable, -1
 * on a read error and -2 at end of file. */
static int discard_overlong_line(PluginProcess *plugin) {
    char discard[4096];
    for (;;) {
        ssize_t nr = read(plugin->stdout_fd, discard, sizeof(discard));
        if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        if (nr < 0) {
            LOG_ERROR("Plugin %s: read error: %s", plugin->path, strerror(errno));
            return -1;
        }
        if (nr == 0) return -2;
        char *nl = memchr(discard, '\n', (size_t)nr);
        if (!nl) continue;
        plugin->overlong = 0;
        size_t after = (size_t)(discard + nr - (nl + 1));
        if (after > plugin->rbuf_size) after = plugin->rbuf_size;
        if (after > 0) memcpy(plugin->rbuf, nl + 1, after);
        plugin->rbuf_used = after;
        return 2;
    }
}

/* One nonblocking read into plugin->rbuf: 1 read bytes, 2 an overlong line
 * was finished and dropped (its prefix is in plugin->line_prefix), 0 nothing
 * to read, -1 error, -2 end of file. */
static int read_more(PluginProcess *plugin) {
    for (;;) {
        if (plugin->overlong) return discard_overlong_line(plugin);

        if (plugin->rbuf_size - plugin->rbuf_used < 4096) {
            size_t size = plugin->rbuf_size ? plugin->rbuf_size * 2 : 8192;
            if (size > PLUGIN_MAX_RESPONSE_BYTES) size = PLUGIN_MAX_RESPONSE_BYTES;
            if (size > plugin->rbuf_size) {
                char *grown = realloc(plugin->rbuf, size);
                if (!grown) return -1;
                plugin->rbuf = grown;
                plugin->rbuf_size = size;
            } else if (plugin->rbuf_used == plugin->rbuf_size) {
                /* At the cap and full. A newline at the end would have been
                 * drained by the caller; no newline means the line is too
                 * long, so drop it and resync at the next one. */
                if (memchr(plugin->rbuf, '\n', plugin->rbuf_used)) return 1;
                begin_overlong_line(plugin);
                continue;
            }
        }

        ssize_t nr = read(plugin->stdout_fd, plugin->rbuf + plugin->rbuf_used,
                          plugin->rbuf_size - plugin->rbuf_used);
        if (nr > 0) {
            plugin->rbuf_used += (size_t)nr;
            return 1;
        }
        if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        if (nr < 0) {
            LOG_ERROR("Plugin %s: read error: %s", plugin->path, strerror(errno));
            return -1;
        }
        return -2;
    }
}

/* Reports a line the reader dropped for exceeding the cap: a media line's
 * prefix goes to the media route so the frame host can fail that view. */
static void report_dropped_line(PluginProcess *plugin) {
    char prefix[PLUGIN_LINE_PREFIX_MAX + 1];
    memcpy(prefix, plugin->line_prefix, sizeof(prefix));
    plugin->line_prefix[0] = '\0';
    if (strncmp(prefix, PLUGIN_MEDIA_NOTIFY_PREFIX, sizeof(PLUGIN_MEDIA_NOTIFY_PREFIX) - 1) == 0) {
        route_media_line(plugin, prefix, 1);
    } else {
        LOG_DEBUG("Plugin %s: dropped an overlong line", plugin->path ? plugin->path : "?");
    }
}

static void release_rbuf(PluginProcess *plugin) {
    free(plugin->rbuf);
    plugin->rbuf = NULL;
    plugin->rbuf_used = 0;
    plugin->rbuf_size = 0;
    plugin->overlong = 0;
    plugin->line_prefix[0] = '\0';
}

/* Never blocks: writes line[*offset .. n) to stdin_fd and advances *offset by
 * the bytes the pipe took. A line of at most PIPE_BUF bytes is written whole
 * or not at all; a longer one may go in parts, the rest written by a later
 * call with the advanced offset. Returns 0 when the whole line is written, 1
 * when part (or none) of it was (the pipe is full; the rest waits for the
 * reader) and -1 on any other write error. Caller holds ipc_lock. */
static int write_notification(PluginProcess *plugin, const char *line, size_t n, size_t *offset) {
    if (*offset >= n) return 0;
    int flags = fcntl(plugin->stdin_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(plugin->stdin_fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    ssize_t w;
    do {
        w = write(plugin->stdin_fd, line + *offset, n - *offset);
    } while (w < 0 && errno == EINTR);
    int err = errno;
    fcntl(plugin->stdin_fd, F_SETFL, flags);
    if (w > 0) {
        *offset += (size_t)w;
        return *offset == n ? 0 : 1;
    }
    if (w < 0 && (err == EAGAIN || err == EWOULDBLOCK)) return 1;
    if (w == 0) return 1;
    return -1;
}

/* --- Host-to-plugin notifications (outbox) --- */

/* Caller holds mgr->events_lock. */
static PluginProcess *find_plugin_locked(PluginManager *mgr, const char *name) {
    for (int i = 0; i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];
        if (p->initialized && p->manifest.name && strcmp(p->manifest.name, name) == 0) return p;
    }
    return NULL;
}

/* A copy of line with its trailing newline. */
static char *line_with_newline(const char *line) {
    size_t n = strlen(line);
    char *out = malloc(n + 2);
    if (!out) return NULL;
    memcpy(out, line, n);
    out[n] = '\n';
    out[n + 1] = '\0';
    return out;
}

/* Caller holds outbox_lock. */
static void clear_outbox_locked(PluginProcess *plugin) {
    for (int i = 0; i < plugin->outbox_count; i++) {
        free(plugin->outbox[i].line);
        free(plugin->outbox[i].view);
        free(plugin->outbox[i].method);
    }
    free(plugin->outbox);
    plugin->outbox = NULL;
    plugin->outbox_count = 0;
}

int plugin_manager_notify(PluginManager *mgr, const char *plugin_name, const char *json_line) {
    if (!mgr || !plugin_name || !json_line) return -1;

    cJSON *root = cJSON_Parse(json_line);
    if (!root) return -1;
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(root, "method"));
    const char *view = cJSON_GetStringValue(
        cJSON_GetObjectItem(cJSON_GetObjectItem(root, "params"), "view"));
    int has_key = method && method[0] && view && view[0];
    /* media/input carries ordered user events (keys, pointer, wheel): two
     * queued lines for the same view are two distinct events and must both be
     * delivered, never superseded. Every other same-view-and-method line
     * coalesces to the newest (a later ack, activity or close supersedes an
     * earlier one). */
    const int coalesce = has_key && strcmp(method, "media/input") != 0;

    int rc = 0;
    /* events_lock holds off a concurrent shutdown_plugin(), which frees the
     * manifest and destroys the outbox lock in shutdown_all(), for the whole
     * lookup and enqueue. ipc_lock is never taken here. */
    pthread_mutex_lock(&mgr->events_lock);
    PluginProcess *plugin = find_plugin_locked(mgr, plugin_name);
    if (!plugin) {
        rc = -1;
    } else {
        pthread_mutex_lock(&plugin->outbox_lock);
        if (plugin->channel_dead || plugin->stdin_fd < 0) {
            rc = -1;
        } else {
            for (int i = 0; coalesce && i < plugin->outbox_count; i++) {
                PluginOutboxLine *e = &plugin->outbox[i];
                /* A line already partly in the pipe cannot be replaced. */
                if (e->written > 0) continue;
                if (e->view && e->method && strcmp(e->view, view) == 0 &&
                    strcmp(e->method, method) == 0) {
                    /* Same view and method: supersede the queued line in place. */
                    char *line = line_with_newline(json_line);
                    if (line) {
                        free(e->line);
                        e->line = line;
                    } else {
                        rc = -1;
                    }
                    goto unlock;
                }
            }
            if (plugin->outbox_count >= PLUGIN_OUTBOX_MAX) {
                LOG_WARN("Plugin %s: outbox is full; dropping a notification", plugin_name);
                rc = -1;
                goto unlock;
            }
            PluginOutboxLine *grown = realloc(plugin->outbox,
                                              (size_t)(plugin->outbox_count + 1) * sizeof(*grown));
            if (!grown) {
                rc = -1;
                goto unlock;
            }
            plugin->outbox = grown;
            PluginOutboxLine *e = &plugin->outbox[plugin->outbox_count];
            memset(e, 0, sizeof(*e));
            e->line = line_with_newline(json_line);
            if (has_key) {
                e->view = strdup(view);
                e->method = strdup(method);
            }
            if (e->line && (!has_key || (e->view && e->method))) {
                plugin->outbox_count++;
            } else {
                free(e->line);
                free(e->view);
                free(e->method);
                memset(e, 0, sizeof(*e));
                rc = -1;
            }
        }
    unlock:
        pthread_mutex_unlock(&plugin->outbox_lock);
    }
    pthread_mutex_unlock(&mgr->events_lock);
    cJSON_Delete(root);
    if (rc == 0) pipe_notifier_send(&mgr->wake, 'o');
    return rc;
}

/* Writes queued lines from the head until one cannot be written whole now. A
 * line leaves the queue only after its last byte is written: a partial write
 * (a line longer than the pipe buffer) advances the head's written offset and
 * the remainder is written by a later flush. A permanent write error marks
 * the channel dead and clears the queue. Caller holds ipc_lock. */
static void flush_outbox(PluginProcess *plugin) {
    if (plugin->stdin_fd < 0) return;
    for (;;) {
        pthread_mutex_lock(&plugin->outbox_lock);
        if (plugin->outbox_count == 0 || plugin->channel_dead) {
            pthread_mutex_unlock(&plugin->outbox_lock);
            return;
        }
        PluginOutboxLine *e = &plugin->outbox[0];
        int rc = write_notification(plugin, e->line, strlen(e->line), &e->written);
        if (rc == 0) {
            free(e->line);
            free(e->view);
            free(e->method);
            plugin->outbox_count--;
            memmove(plugin->outbox, plugin->outbox + 1,
                    (size_t)plugin->outbox_count * sizeof(*plugin->outbox));
            pthread_mutex_unlock(&plugin->outbox_lock);
            continue;
        }
        if (rc == 1) {
            /* Pipe full: the head, and any part of it already written, stays
             * queued for the next flush. */
            pthread_mutex_unlock(&plugin->outbox_lock);
            return;
        }
        clear_outbox_locked(plugin);
        plugin->channel_dead = 1;
        pthread_mutex_unlock(&plugin->outbox_lock);
        LOG_WARN("Plugin %s: could not send a queued notification; channel closed",
                 plugin->path ? plugin->path : "?");
        return;
    }
}

static void notify_cancelled(PluginProcess *plugin, int request_id, const char *reason) {
    char line[160];
    int n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\","
                     "\"params\":{\"requestId\":%d,\"reason\":\"%s\"}}\n",
                     request_id, reason);
    if (n <= 0 || (size_t)n >= sizeof(line)) return;
    size_t offset = 0;
    if (write_notification(plugin, line, (size_t)n, &offset) != 0)
        LOG_WARN("Plugin %s: could not send cancellation for request %d", plugin->path, request_id);
}

/* Caller holds ipc_lock. */
static int notify_interrupt(PluginProcess *plugin) {
    __atomic_store_n(&plugin->interrupt_owed, 0, __ATOMIC_SEQ_CST);
    if (plugin->stdin_fd < 0) return -1;
    size_t offset = 0;
    if (write_notification(plugin, INTERRUPT_LINE, sizeof(INTERRUPT_LINE) - 1, &offset) != 0) {
        LOG_WARN("Plugin %s: could not send interrupt", plugin->path);
        return -1;
    }
    return 0;
}

/* Caller holds ipc_lock. */
static void flush_owed_interrupt(PluginProcess *plugin) {
    if (__atomic_exchange_n(&plugin->interrupt_owed, 0, __ATOMIC_SEQ_CST)) notify_interrupt(plugin);
}

/* Waits for the line answering expected_id. On failure *reason says why the
 * request was abandoned, or is NULL when the plugin closed its stdout. */
static int await_response(PluginProcess *plugin, int expected_id, int timeout_ms,
                          int interruptible, char **response, const char **reason) {
    fd_set read_fds;
    struct timeval tv;

    if (timeout_ms <= 0) timeout_ms = PLUGIN_TIMEOUT_MS;
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }

    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long remaining_ms = (deadline.tv_sec - now.tv_sec) * 1000
                          + (deadline.tv_nsec - now.tv_nsec) / 1000000;
        if (remaining_ms <= 0) break;

        if (interruptible && interrupt_requested()) {
            LOG_DEBUG("Plugin %s: request aborted by interrupt", plugin->path);
            *reason = "cancelled";
            return -1;
        }

        /* Host-to-plugin notifications queued while the request waits go out
         * now: the plugin may be blocked on its own stdin before it answers
         * (the media plugin waits for media/ready to open a view for a
         * snapshot), and plugin_manager_pump() skips a plugin whose ipc_lock
         * this request holds. Caller holds ipc_lock, so this is the only
         * writer to the plugin's stdin. */
        flush_outbox(plugin);

        /* Cap each select at 100ms for responsiveness */
        if (remaining_ms > 100) remaining_ms = 100;

        FD_ZERO(&read_fds);
        FD_SET(plugin->stdout_fd, &read_fds);
        tv.tv_sec = remaining_ms / 1000;
        tv.tv_usec = (remaining_ms % 1000) * 1000;

        int sel = select(plugin->stdout_fd + 1, &read_fds, NULL, NULL, &tv);
        if (sel < 0) {
            if (errno == EINTR) continue;
            LOG_ERROR("Plugin %s: select failed: %s", plugin->path, strerror(errno));
            return -1;
        }
        if (sel == 0) continue;

        int got = read_more(plugin);
        if (got == 0) continue;
        if (got == -2) {
            LOG_ERROR("Plugin %s: unexpected EOF", plugin->path);
            *reason = NULL;
            return -1;
        }
        if (got < 0) return -1;
        if (got == 2) report_dropped_line(plugin);

        int oom = 0;
        char *line = drain_lines(plugin, expected_id, &oom);
        if (oom) return -1;
        if (line) {
            *response = line;
            return 0;
        }
    }

    LOG_WARN("Plugin %s: timeout waiting for response", plugin->path);
    *reason = "timeout";
    return -1;
}

static int plugin_manager_send_request(PluginProcess *plugin, const char *json, int expected_id,
                                       int timeout_ms, int interruptible, char **response) {
    if (!plugin || !json || !response) return -1;
    if (plugin->stdin_fd < 0 || plugin->stdout_fd < 0) return -1;

    *response = NULL;

    /* Write full message + newline, handling partial writes */
    size_t json_len = strlen(json);
    size_t total = 0;
    while (total < json_len) {
        ssize_t w = write(plugin->stdin_fd, json + total, json_len - total);
        if (w < 0) {
            if (errno == EINTR) continue;
            LOG_ERROR("Plugin %s: write failed: %s", plugin->path, strerror(errno));
            return -1;
        }
        total += w;
    }

    ssize_t nw;
    do {
        nw = write(plugin->stdin_fd, "\n", 1);
    } while (nw < 0 && errno == EINTR);
    if (nw != 1) {
        LOG_ERROR("Plugin %s: newline write failed", plugin->path);
        return -1;
    }

    const char *reason = "error";
    int rc = await_response(plugin, expected_id, timeout_ms, interruptible, response, &reason);
    if (rc != 0 && reason) notify_cancelled(plugin, expected_id, reason);
    return rc;
}

int plugin_send_stamped_request(PluginProcess *plugin, const char *json_template, int timeout_ms,
                                int interruptible, char **response) {
    if (!plugin || !json_template || !response) return -1;

    pthread_mutex_lock(&plugin->ipc_lock);

    if (!plugin_check_alive(plugin)) {
        pthread_mutex_unlock(&plugin->ipc_lock);
        return -1;
    }

    cJSON *root = cJSON_Parse(json_template);
    if (!root) {
        pthread_mutex_unlock(&plugin->ipc_lock);
        return -1;
    }

    int id = plugin->request_id++;
    cJSON_ReplaceItemInObject(root, "id", cJSON_CreateNumber(id));
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        pthread_mutex_unlock(&plugin->ipc_lock);
        return -1;
    }

    int rc = plugin_manager_send_request(plugin, json, id, timeout_ms, interruptible, response);
    free(json);
    flush_owed_interrupt(plugin);
    flush_outbox(plugin);

    pthread_mutex_unlock(&plugin->ipc_lock);
    /* The REPL left this plugin out of its select set while the lock was held. */
    if (plugin->owner) pipe_notifier_send(&plugin->owner->wake, 'r');
    return rc;
}

int plugin_check_alive(PluginProcess *plugin) {
    if (!plugin || plugin->pid <= 0) return 0;

    int status;
    pid_t ret = waitpid(plugin->pid, &status, WNOHANG);
    if (ret > 0 || ret < 0) {
        LOG_DEBUG("Plugin %s: process %d exited",
                  plugin->manifest.name ? plugin->manifest.name : "?",
                  plugin->pid);
        plugin->pid = 0;
        plugin->initialized = 0;
        if (plugin->stdin_fd >= 0) { close(plugin->stdin_fd); plugin->stdin_fd = -1; }
        if (plugin->stdout_fd >= 0) { close(plugin->stdout_fd); plugin->stdout_fd = -1; }
        release_rbuf(plugin);
        set_status(plugin, "");
        return 0;
    }
    return 1;
}

static int handshake_plugin(PluginProcess *plugin, const PluginManager *mgr) {
    char *init_msg = plugin_protocol_build_initialize(
        PLUGIN_PROTOCOL_VERSION,
        mgr->mode[0] ? mgr->mode : NULL,
        mgr->session_id[0] ? mgr->session_id : NULL);
    if (!init_msg) return -1;

    char *response = NULL;
    int rc = plugin_send_stamped_request(plugin, init_msg, PLUGIN_TIMEOUT_MS, 0, &response);
    free(init_msg);

    if (rc != 0 || !response) {
        LOG_ERROR("Plugin %s: handshake failed", plugin->path);
        return -1;
    }

    char *refusal = plugin_protocol_parse_error(response);
    if (refusal) {
        ui_printf(UI_ERR, "Warning: plugin %s not loaded: %s\n", plugin->path, refusal);
        LOG_ERROR("Plugin %s: initialize refused: %s", plugin->path, refusal);
        free(refusal);
        free(response);
        return -1;
    }

    if (plugin_protocol_parse_manifest(response, &plugin->manifest) != 0) {
        LOG_ERROR("Plugin %s: invalid manifest", plugin->path);
        free(response);
        return -1;
    }

    if (plugin_validate_name(plugin->manifest.name) != 0) {
        LOG_ERROR("Plugin %s: invalid name '%s'", plugin->path,
                  plugin->manifest.name ? plugin->manifest.name : "(null)");
        plugin_manifest_cleanup(&plugin->manifest);
        free(response);
        return -1;
    }

    free(response);

    /* Warn on unrecognized hook subscriptions to help plugin authors debug */
    static const char *known_hooks[] = {
        "post_user_input", "context_enhance", "pre_llm_send",
        "post_llm_response", "pre_tool_execute", "post_tool_execute", "turn_end", NULL
    };
    for (int h = 0; h < plugin->manifest.hook_count; h++) {
        int known = 0;
        for (int k = 0; known_hooks[k]; k++) {
            if (strcmp(plugin->manifest.hooks[h], known_hooks[k]) == 0) {
                known = 1;
                break;
            }
        }
        if (!known) {
            ui_printf(UI_ERR, "Warning: plugin '%s' subscribes to unknown hook '%s'\n",
                    plugin->manifest.name, plugin->manifest.hooks[h]);
        }
    }

    plugin->initialized = 1;

    LOG_INFO("Plugin: initialized '%s' v%s (priority %d, %d hooks, %d tools)",
             plugin->manifest.name, plugin->manifest.version,
             plugin->manifest.priority, plugin->manifest.hook_count,
             plugin->manifest.tool_count);
    return 0;
}

int plugin_manager_start_all(PluginManager *mgr, ToolRegistry *registry) {
    if (!mgr) return -1;

    /* The rlimit gate reads plugin_unrestricted from the config, which the
     * session otherwise loads after the plugins start. Read an existing
     * config.json for the spawn and never write one (an update check that
     * starts plugins must not leave a generated config file behind), then
     * drop it again when this call was the one that loaded it. */
    const int loaded_config = (config_get() == NULL);
    if (loaded_config) (void)config_init_existing();

    for (int i = 0; i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];

        if (spawn_plugin(p) != 0) {
            LOG_ERROR("Plugin: failed to spawn %s", p->path);
            continue;
        }

        if (handshake_plugin(p, mgr) != 0) {
            LOG_ERROR("Plugin: failed to handshake %s, killing", p->path);
            if (p->pid > 0) {
                kill(-p->pid, SIGKILL);
                waitpid(p->pid, NULL, 0);
                p->pid = 0;
            }
            if (p->stdin_fd >= 0) { close(p->stdin_fd); p->stdin_fd = -1; }
            if (p->stdout_fd >= 0) { close(p->stdout_fd); p->stdout_fd = -1; }
            release_rbuf(p);
            set_status(p, "");
            continue;
        }

        /* Reject duplicate plugin names */
        int duplicate = 0;
        for (int j = 0; j < i; j++) {
            if (!mgr->plugins[j].initialized) continue;
            if (strcmp(mgr->plugins[j].manifest.name, p->manifest.name) == 0) {
                ui_printf(UI_ERR, "Warning: duplicate plugin name '%s' from %s "
                                "(already loaded from %s), shutting down duplicate\n",
                        p->manifest.name, p->path, mgr->plugins[j].path);
                duplicate = 1;
                break;
            }
        }
        if (duplicate) {
            if (p->pid > 0) {
                kill(-p->pid, SIGKILL);
                waitpid(p->pid, NULL, 0);
                p->pid = 0;
            }
            if (p->stdin_fd >= 0) { close(p->stdin_fd); p->stdin_fd = -1; }
            if (p->stdout_fd >= 0) { close(p->stdout_fd); p->stdout_fd = -1; }
            release_rbuf(p);
            set_status(p, "");
            plugin_manifest_cleanup(&p->manifest);
            p->initialized = 0;
            continue;
        }

        /* Register plugin-provided tools */
        if (registry && p->manifest.tool_count > 0) {
            for (int j = 0; j < p->manifest.tool_count; j++) {
                ToolFunction *src = &p->manifest.tools[j];

                char prefixed[256];
                snprintf(prefixed, sizeof(prefixed), PLUGIN_TOOL_PREFIX "%s_%s",
                         p->manifest.name, src->name);

                ToolFunction reg = {0};
                reg.name = strdup(prefixed);
                reg.description = src->description ? strdup(src->description) : NULL;
                reg.execute_func = NULL;
                reg.thread_safe = 0;
                reg.parameter_count = src->parameter_count;

                if (src->parameter_count > 0 && src->parameters) {
                    reg.parameters = calloc(src->parameter_count, sizeof(ToolParameter));
                    if (reg.parameters) {
                        for (int k = 0; k < src->parameter_count; k++) {
                            reg.parameters[k].name = src->parameters[k].name ? strdup(src->parameters[k].name) : NULL;
                            reg.parameters[k].type = src->parameters[k].type ? strdup(src->parameters[k].type) : NULL;
                            reg.parameters[k].description = src->parameters[k].description ? strdup(src->parameters[k].description) : NULL;
                            reg.parameters[k].required = src->parameters[k].required;
                            reg.parameters[k].enum_values = NULL;
                            reg.parameters[k].enum_count = 0;
                            reg.parameters[k].items_schema = NULL;
                        }
                    }
                }

                if (ToolFunctionArray_push(&registry->functions, reg) != 0) {
                    LOG_ERROR("Plugin: failed to register tool %s", prefixed);
                    free(reg.name);
                    free(reg.description);
                    for (int k = 0; k < reg.parameter_count; k++) {
                        free(reg.parameters[k].name);
                        free(reg.parameters[k].type);
                        free(reg.parameters[k].description);
                    }
                    free(reg.parameters);
                } else {
                    LOG_DEBUG("Plugin: registered tool %s", prefixed);
                }
            }
        }
    }

    if (loaded_config) config_cleanup();
    return 0;
}

static void shutdown_plugin(PluginProcess *plugin) {
    if (!plugin) return;

    pthread_mutex_lock(&plugin->outbox_lock);
    clear_outbox_locked(plugin);
    plugin->channel_dead = 1;
    pthread_mutex_unlock(&plugin->outbox_lock);

    if (plugin->stdin_fd >= 0 && plugin->initialized) {
        char *shutdown_msg = plugin_protocol_build_shutdown();
        if (shutdown_msg) {
            char *response = NULL;
            plugin_send_stamped_request(plugin, shutdown_msg, PLUGIN_TIMEOUT_MS, 0, &response);
            free(shutdown_msg);
            free(response);
        }
    }

    if (plugin->stdin_fd >= 0) {
        close(plugin->stdin_fd);
        plugin->stdin_fd = -1;
    }
    if (plugin->stdout_fd >= 0) {
        close(plugin->stdout_fd);
        plugin->stdout_fd = -1;
    }

    if (plugin->pid > 0) {
        /* The plugin leads its own process group; signalling the group takes
         * the processes it started with it. */
        kill(-plugin->pid, SIGTERM);

        int status;
        int waited = 0;
        for (int i = 0; i < 10; i++) {
            if (waitpid(plugin->pid, &status, WNOHANG) > 0) {
                waited = 1;
                break;
            }
            usleep(100000);
        }

        kill(-plugin->pid, SIGKILL);
        if (!waited) waitpid(plugin->pid, &status, 0);
        plugin->pid = 0;
    }

    release_rbuf(plugin);
    set_status(plugin, "");
    /* events_lock keeps plugin_manager_notify() from looking the plugin up
     * while its manifest and path are freed and it is marked not running. */
    PluginManager *mgr = plugin->owner;
    if (mgr) pthread_mutex_lock(&mgr->events_lock);
    plugin_manifest_cleanup(&plugin->manifest);
    free(plugin->path);
    plugin->path = NULL;
    plugin->initialized = 0;
    if (mgr) pthread_mutex_unlock(&mgr->events_lock);
    pthread_mutex_destroy(&plugin->ipc_lock);
}

void plugin_manager_shutdown_one(PluginManager *mgr, int index) {
    if (!mgr || index < 0 || index >= mgr->count) return;
    shutdown_plugin(&mgr->plugins[index]);
}

void plugin_manager_shutdown_all(PluginManager *mgr) {
    if (!mgr) return;

    for (int i = 0; i < mgr->count; i++) {
        shutdown_plugin(&mgr->plugins[i]);
    }
    plugin_manager_disable_input(mgr);
    /* events_lock orders the teardown against plugin_manager_notify() on
     * another thread: it holds events_lock before touching an outbox lock. */
    pthread_mutex_lock(&mgr->events_lock);
    mgr->count = 0;
    for (int i = 0; i < MAX_PLUGINS; i++) {
        pthread_mutex_destroy(&mgr->plugins[i].outbox_lock);
    }
    pthread_mutex_unlock(&mgr->events_lock);
    pthread_mutex_destroy(&mgr->events_lock);
}

int plugin_manager_execute_tool(PluginManager *mgr, const ToolCall *tool_call, ToolResult *result) {
    if (!mgr || !tool_call || !result) return -1;

    /* Tool name format: plugin_<pluginname>_<toolname> */
    if (strncmp(tool_call->name, PLUGIN_TOOL_PREFIX, PLUGIN_TOOL_PREFIX_LEN) != 0) return -1;

    const char *rest = tool_call->name + PLUGIN_TOOL_PREFIX_LEN;
    /* Safe: plugin_validate_name() rejects underscores in plugin names,
     * so the first '_' in rest is always the separator. */
    const char *sep = strchr(rest, '_');
    if (!sep) return -1;

    size_t plugin_name_len = sep - rest;
    const char *tool_name = sep + 1;

    PluginProcess *target = NULL;
    for (int i = 0; i < mgr->count; i++) {
        if (!mgr->plugins[i].initialized) continue;
        if (strlen(mgr->plugins[i].manifest.name) == plugin_name_len &&
            strncmp(mgr->plugins[i].manifest.name, rest, plugin_name_len) == 0) {
            target = &mgr->plugins[i];
            break;
        }
    }

    if (!target) {
        result->tool_call_id = tool_call->id ? strdup(tool_call->id) : NULL;
        result->result = strdup("Plugin not found");
        result->success = 0;
        return -1;
    }

    char *request = plugin_protocol_build_tool_execute(tool_name, tool_call->arguments);
    if (!request) {
        result->tool_call_id = tool_call->id ? strdup(tool_call->id) : NULL;
        result->result = strdup("Failed to build plugin tool request");
        result->success = 0;
        return -1;
    }

    char *response = NULL;
    int rc = plugin_send_stamped_request(target, request, PLUGIN_TIMEOUT_MS, 1, &response);
    free(request);

    if (rc != 0 || !response) {
        result->tool_call_id = tool_call->id ? strdup(tool_call->id) : NULL;
        result->result = strdup(interrupt_requested()
                                    ? "{\"error\": \"interrupted\", \"message\": \"Cancelled by user\"}"
                                    : "Plugin communication failed");
        result->success = 0;
        return -1;
    }

    PluginToolResult ptr;
    if (plugin_protocol_parse_tool_result(response, &ptr) != 0) {
        free(response);
        result->tool_call_id = tool_call->id ? strdup(tool_call->id) : NULL;
        result->result = strdup("Failed to parse plugin tool result");
        result->success = 0;
        return -1;
    }
    free(response);

    result->tool_call_id = tool_call->id ? strdup(tool_call->id) : NULL;
    result->result = ptr.result ? ptr.result : strdup("");
    result->success = ptr.success;
    /* Don't call plugin_tool_result_cleanup since we transferred ownership of result */
    return 0;
}

void plugin_manager_enable_input(PluginManager *mgr) {
    if (!mgr) return;
    pthread_mutex_lock(&mgr->events_lock);
    if (!mgr->input_enabled && pipe_notifier_init(&mgr->wake) == 0) mgr->input_enabled = 1;
    pthread_mutex_unlock(&mgr->events_lock);
}

void plugin_manager_disable_input(PluginManager *mgr) {
    if (!mgr) return;
    pthread_mutex_lock(&mgr->events_lock);
    for (int i = 0; i < mgr->inbox_count; i++) free(mgr->inbox[i]);
    free(mgr->inbox);
    mgr->inbox = NULL;
    mgr->inbox_count = 0;
    if (mgr->input_enabled) pipe_notifier_destroy(&mgr->wake);
    mgr->input_enabled = 0;
    pthread_mutex_unlock(&mgr->events_lock);
}

int plugin_manager_wake_fd(const PluginManager *mgr) {
    return mgr ? mgr->wake.read_fd : -1;
}

int plugin_manager_fds(PluginManager *mgr, int *fds, int max) {
    int n = 0;
    for (int i = 0; mgr && fds && i < mgr->count && n < max; i++) {
        PluginProcess *p = &mgr->plugins[i];
        if (!p->path || pthread_mutex_trylock(&p->ipc_lock) != 0) continue;
        if (p->initialized && p->stdout_fd >= 0) fds[n++] = p->stdout_fd;
        pthread_mutex_unlock(&p->ipc_lock);
    }
    return n;
}

void plugin_manager_pump(PluginManager *mgr) {
    if (!mgr) return;
    pipe_notifier_drain(&mgr->wake);
    for (int i = 0; i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];
        /* A shut-down plugin's lock is destroyed along with its path. */
        if (!p->path || pthread_mutex_trylock(&p->ipc_lock) != 0) continue;
        int got = 0;
        while (p->initialized && p->stdout_fd >= 0 && (got = read_more(p)) > 0) {
            if (got == 2) report_dropped_line(p);
            int oom = 0;
            drain_lines(p, -1, &oom);
        }
        if (got == -2 && plugin_check_alive(p)) {
            /* Still running without a stdout: no reply can reach scaffold. */
            close(p->stdout_fd);
            p->stdout_fd = -1;
            release_rbuf(p);
            set_status(p, "");
        }
        flush_owed_interrupt(p);
        flush_outbox(p);
        pthread_mutex_unlock(&p->ipc_lock);
    }
}

char *plugin_manager_take_input(PluginManager *mgr) {
    if (!mgr) return NULL;
    pthread_mutex_lock(&mgr->events_lock);
    char *text = NULL;
    if (mgr->inbox_count > 0) {
        text = mgr->inbox[0];
        memmove(mgr->inbox, mgr->inbox + 1, (size_t)(mgr->inbox_count - 1) * sizeof(*mgr->inbox));
        mgr->inbox_count--;
    }
    pthread_mutex_unlock(&mgr->events_lock);
    return text;
}

int plugin_manager_send_interrupt(PluginManager *mgr) {
    int sent = 0;
    for (int i = 0; mgr && i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];
        if (!p->initialized) continue;
        if (pthread_mutex_trylock(&p->ipc_lock) != 0) {
            __atomic_store_n(&p->interrupt_owed, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        if (notify_interrupt(p) == 0) sent++;
        pthread_mutex_unlock(&p->ipc_lock);
    }
    return sent;
}

int plugin_manager_media_capable(const PluginManager *mgr, const char *plugin_name) {
    if (!mgr || !plugin_name) return 0;
    for (int i = 0; i < mgr->count; i++) {
        const PluginProcess *p = &mgr->plugins[i];
        if (!p->initialized || !p->manifest.name) continue;
        if (strcmp(p->manifest.name, plugin_name) != 0) continue;
        const PluginCapability *cap = plugin_manifest_capability(&p->manifest, "media");
        if (!cap || !cap->status) return 0;
        return strcmp(cap->status, "ready") == 0 || strcmp(cap->status, "partial") == 0;
    }
    return 0;
}
