#define LOG_MODULE     LOG_MOD_PLUGIN
#define LOG_MODULE_STR "plugin"
#include "../util/log.h"
#include "plugin_manager.h"
#include "../util/app_home.h"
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

static int spawn_plugin(PluginProcess *plugin) {
    if (!plugin || !plugin->path) return -1;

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

        /* Cap resources for the plugin subprocess */
        struct rlimit rl;
        rl.rlim_cur = 512 * 1024 * 1024; rl.rlim_max = 512 * 1024 * 1024;
        setrlimit(RLIMIT_AS, &rl);    /* 512MB virtual memory */
        rl.rlim_cur = 30; rl.rlim_max = 30;
        setrlimit(RLIMIT_CPU, &rl);   /* 30s CPU time */
        rl.rlim_cur = 50 * 1024 * 1024; rl.rlim_max = 50 * 1024 * 1024;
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
            NULL
        };
        char *safe_env[sizeof(safe_vars) / sizeof(safe_vars[0])] = {0};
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

/* Consumes complete lines from buf; returns a heap copy of the first whose
 * numeric "id" is expected_id (bytes after it are dropped), else NULL. */
static char *take_matching_line(PluginProcess *plugin, char *buf, size_t *used, int expected_id, int *oom) {
    for (;;) {
        char *nl = memchr(buf, '\n', *used);
        if (!nl) return NULL;
        size_t len = (size_t)(nl - buf);
        *nl = '\0';
        cJSON *msg = cJSON_Parse(buf);
        const cJSON *id = msg ? cJSON_GetObjectItemCaseSensitive(msg, "id") : NULL;
        int match = cJSON_IsNumber(id) && id->valuedouble == (double)expected_id;
        cJSON_Delete(msg);
        if (match) {
            char *line = malloc(len + 1);
            if (line) memcpy(line, buf, len + 1);
            *used = 0;
            *oom = (line == NULL);
            return line;
        }
        LOG_DEBUG("Plugin %s: discarding line without id %d", plugin->path, expected_id);
        size_t consumed = len + 1;
        memmove(buf, buf + consumed, *used - consumed);
        *used -= consumed;
    }
}

/* Never blocks: a line shorter than PIPE_BUF is written whole or not at all,
 * so a full pipe drops the notification without splitting a line. */
static void notify_cancelled(PluginProcess *plugin, int request_id, const char *reason) {
    char line[160];
    int n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\","
                     "\"params\":{\"requestId\":%d,\"reason\":\"%s\"}}\n",
                     request_id, reason);
    if (n <= 0 || (size_t)n >= sizeof(line)) return;

    int flags = fcntl(plugin->stdin_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(plugin->stdin_fd, F_SETFL, flags | O_NONBLOCK) < 0) return;
    ssize_t w;
    do {
        w = write(plugin->stdin_fd, line, (size_t)n);
    } while (w < 0 && errno == EINTR);
    fcntl(plugin->stdin_fd, F_SETFL, flags);
    if (w != n) LOG_WARN("Plugin %s: could not send cancellation for request %d", plugin->path, request_id);
}

/* Waits for the line answering expected_id. On failure *reason says why the
 * request was abandoned, or is NULL when the plugin closed its stdout. */
static int await_response(PluginProcess *plugin, int expected_id, int timeout_ms,
                          int interruptible, char **response, const char **reason) {
    /* Read response with wall-clock timeout */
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

    size_t buf_size = 8192;
    size_t buf_used = 0;
    char *buffer = malloc(buf_size);
    if (!buffer) return -1;

    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long remaining_ms = (deadline.tv_sec - now.tv_sec) * 1000
                          + (deadline.tv_nsec - now.tv_nsec) / 1000000;
        if (remaining_ms <= 0) break;

        if (interruptible && interrupt_pending()) {
            LOG_DEBUG("Plugin %s: request aborted by interrupt", plugin->path);
            *reason = "cancelled";
            free(buffer);
            return -1;
        }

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
            free(buffer);
            return -1;
        }

        if (sel == 0) continue;

        if (buf_used + 4096 >= buf_size) {
            if (buf_size * 2 > PLUGIN_MAX_RESPONSE_BYTES) {
                LOG_ERROR("Plugin %s: response exceeds %d byte limit",
                          plugin->path, PLUGIN_MAX_RESPONSE_BYTES);
                free(buffer);
                return -1;
            }
            buf_size *= 2;
            char *nb = realloc(buffer, buf_size);
            if (!nb) { free(buffer); return -1; }
            buffer = nb;
        }

        ssize_t nr = read(plugin->stdout_fd, buffer + buf_used, buf_size - buf_used - 1);
        if (nr > 0) {
            buf_used += nr;
            if (buf_used > PLUGIN_MAX_RESPONSE_BYTES) {
                LOG_ERROR("Plugin %s: response exceeds %d byte limit",
                          plugin->path, PLUGIN_MAX_RESPONSE_BYTES);
                free(buffer);
                return -1;
            }
            int oom = 0;
            char *line = take_matching_line(plugin, buffer, &buf_used, expected_id, &oom);
            if (oom) {
                free(buffer);
                return -1;
            }
            if (line) {
                free(buffer);
                *response = line;
                return 0;
            }
            continue;
        }

        if (nr < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            LOG_ERROR("Plugin %s: read error: %s", plugin->path, strerror(errno));
            free(buffer);
            return -1;
        }

        LOG_ERROR("Plugin %s: unexpected EOF", plugin->path);
        *reason = NULL;
        free(buffer);
        return -1;
    }

    LOG_WARN("Plugin %s: timeout waiting for response", plugin->path);
    *reason = "timeout";
    free(buffer);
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

    pthread_mutex_unlock(&plugin->ipc_lock);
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

    return 0;
}

static void shutdown_plugin(PluginProcess *plugin) {
    if (!plugin) return;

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

    plugin_manifest_cleanup(&plugin->manifest);
    pthread_mutex_destroy(&plugin->ipc_lock);
    free(plugin->path);
    plugin->path = NULL;
    plugin->initialized = 0;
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
    mgr->count = 0;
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
        result->result = strdup(interrupt_pending()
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

