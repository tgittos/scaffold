/*
 * mcp_transport_stdio.c - STDIO Transport Implementation
 *
 * Implements MCP communication via a child process's stdin/stdout.
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_transport.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <sys/select.h>
#include <time.h>
#include <sys/stat.h>
#include "../util/app_home.h"
#include <cJSON.h>

#define STDIO_REQUEST_TIMEOUT_MS 30000

/* Exit status of a child whose command could not be executed. */
#define STDIO_EXEC_FAILED 127

extern char **environ;

/* execve needs a path: a command with a slash is used as is, a bare name is searched
 * for in `path_list`. Returns a malloc'd path, or NULL when none is executable. */
static char *resolve_command(const char *command, const char *path_list) {
    if (strchr(command, '/')) {
        return strdup(command);
    }
    if (!path_list) {
        return NULL;
    }
    size_t cmd_len = strlen(command);
    for (const char *dir = path_list; ; ) {
        const char *end = strchr(dir, ':');
        size_t dir_len = end ? (size_t)(end - dir) : strlen(dir);
        char *candidate = malloc(dir_len + cmd_len + 3);
        if (!candidate) {
            return NULL;
        }
        snprintf(candidate, dir_len + cmd_len + 3, "%.*s/%s", (int)(dir_len ? dir_len : 1), dir_len ? dir : ".", command);
        if (access(candidate, X_OK) == 0) {
            return candidate;
        }
        free(candidate);
        if (!end) {
            return NULL;
        }
        dir = end + 1;
    }
}

/* Everything the child needs, built before fork() so the child only calls
 * async-signal-safe functions: no malloc, setenv or logging between fork and exec. */
typedef struct {
    char *path;
    char **argv;
    char **envp;
    char **owned;      /* "KEY=value" strings created for envp */
    size_t owned_count;
} SpawnPlan;

static void spawn_plan_free(SpawnPlan *plan) {
    free(plan->path);
    free(plan->argv);
    free(plan->envp);
    for (size_t i = 0; i < plan->owned_count; i++) {
        free(plan->owned[i]);
    }
    free(plan->owned);
    memset(plan, 0, sizeof(*plan));
}

static int spawn_plan_build(SpawnPlan *plan, const MCPServerConfig *config) {
    memset(plan, 0, sizeof(*plan));
    size_t env_count = 0;
    while (environ && environ[env_count]) {
        env_count++;
    }

    plan->argv = calloc(config->args.count + 2, sizeof(char *));
    plan->envp = calloc(env_count + config->env_vars.count + 1, sizeof(char *));
    plan->owned = calloc(config->env_vars.count + 1, sizeof(char *));
    if (!plan->argv || !plan->envp || !plan->owned) {
        spawn_plan_free(plan);
        return -1;
    }

    plan->argv[0] = config->command;
    for (size_t i = 0; i < config->args.count; i++) {
        plan->argv[i + 1] = config->args.data[i];
    }

    /* Configured variables replace inherited ones of the same name. */
    size_t n = 0;
    for (size_t i = 0; i < env_count; i++) {
        int replaced = 0;
        for (size_t j = 0; j < config->env_vars.count; j++) {
            size_t key_len = strlen(config->env_vars.data[j].key);
            replaced |= strncmp(environ[i], config->env_vars.data[j].key, key_len) == 0 && environ[i][key_len] == '=';
        }
        if (!replaced) {
            plan->envp[n++] = environ[i];
        }
    }
    const char *path_list = getenv("PATH");
    for (size_t j = 0; j < config->env_vars.count; j++) {
        const KeyValue *kv = &config->env_vars.data[j];
        size_t len = strlen(kv->key) + strlen(kv->value) + 2;
        char *entry = malloc(len);
        if (!entry) {
            spawn_plan_free(plan);
            return -1;
        }
        snprintf(entry, len, "%s=%s", kv->key, kv->value);
        plan->owned[plan->owned_count++] = entry;
        plan->envp[n++] = entry;
        if (strcmp(kv->key, "PATH") == 0) {
            path_list = kv->value;
        }
    }

    plan->path = resolve_command(config->command, path_list);
    return 0;
}

/* Opens the append-only stderr log for a server and writes a header for this start.
 * Falls back to /dev/null; returns -1 when that fails too, and the child then closes
 * its stderr so it never inherits the terminal. */
static int open_stderr_log(const MCPServerConfig *config) {
    char path[512];
    int fd = -1;
    if (mcp_server_log_path(config->name, path, sizeof(path)) == 0) {
        char *slash = strrchr(path, '/');
        if (slash) {
            app_home_ensure_exists();
            *slash = '\0';
            mkdir(path, 0700);
            *slash = '/';
        }
        fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    }
    if (fd < 0) {
        LOG_WARN("STDIO transport: cannot open the stderr log for %s; discarding its stderr", config->name);
        return open("/dev/null", O_WRONLY | O_CLOEXEC);
    }

    char stamp[32];
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    char header[512];
    int len = snprintf(header, sizeof(header), "--- %s starting %s\n", stamp, config->command);
    if (len > 0) {
        ssize_t ignored = write(fd, header, (size_t)(len < (int)sizeof(header) ? len : (int)sizeof(header) - 1));
        (void)ignored;
    }
    return fd;
}

static int stdio_connect(MCPTransport *transport, const MCPServerConfig *config) {
    if (!transport || !config) {
        return -1;
    }

    if (config->type != MCP_SERVER_STDIO) {
        LOG_ERROR("STDIO transport: wrong server type");
        return -1;
    }

    if (!config->command) {
        LOG_ERROR("STDIO transport: no command specified");
        return -1;
    }

    StdioTransportData *data = transport->data;
    if (!data) {
        return -1;
    }

    int stdin_pipe[2], stdout_pipe[2];

    if (pipe2(stdin_pipe, O_CLOEXEC) == -1) {
        LOG_ERROR("STDIO transport: failed to create stdin pipe: %s", strerror(errno));
        return -1;
    }

    if (pipe2(stdout_pipe, O_CLOEXEC) == -1) {
        LOG_ERROR("STDIO transport: failed to create stdout pipe: %s", strerror(errno));
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        return -1;
    }

    int stderr_fd = open_stderr_log(config);

    SpawnPlan plan;
    if (spawn_plan_build(&plan, config) != 0) {
        LOG_ERROR("STDIO transport: out of memory preparing %s", config->name);
        if (stderr_fd >= 0) {
            close(stderr_fd);
        }
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        LOG_ERROR("STDIO transport: failed to fork: %s", strerror(errno));
        spawn_plan_free(&plan);
        if (stderr_fd >= 0) {
            close(stderr_fd);
        }
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        /* Child process: only async-signal-safe calls from here to exec. A new session keeps
         * the terminal's Ctrl-C and Ctrl-Z, which go to the foreground group, away from the
         * server. Teardown signals its whole group and closes its stdin. */
        setsid();
        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        if (stderr_fd >= 0) {
            dup2(stderr_fd, STDERR_FILENO);
        } else {
            close(STDERR_FILENO);
        }

        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdin_pipe[0]);
        close(stdout_pipe[1]);

        if (plan.path) {
            execve(plan.path, plan.argv, plan.envp);
        }
        _exit(STDIO_EXEC_FAILED);
    }

    /* Parent process */
    spawn_plan_free(&plan);
    data->process_id = pid;
    data->eof = 0;
    data->stdin_fd = stdin_pipe[1];
    data->stdout_fd = stdout_pipe[0];

    if (stderr_fd >= 0) {
        close(stderr_fd);
    }
    close(stdin_pipe[0]);
    close(stdout_pipe[1]);

    /* Non-blocking so reads don't hang if the server is slow to respond */
    int flags = fcntl(data->stdout_fd, F_GETFL, 0);
    fcntl(data->stdout_fd, F_SETFL, flags | O_NONBLOCK);

    transport->config = config;
    transport->connected = 1;

    LOG_INFO("STDIO transport: started process %d for %s", pid, config->name);
    return 0;
}

static int stdio_disconnect(MCPTransport *transport) {
    if (!transport || !transport->connected) {
        return 0;
    }

    StdioTransportData *data = transport->data;
    if (!data) {
        return 0;
    }

    if (data->stdin_fd > 0) {
        close(data->stdin_fd);
        data->stdin_fd = 0;
    }

    if (data->stdout_fd > 0) {
        close(data->stdout_fd);
        data->stdout_fd = 0;
    }

    if (data->process_id > 0) {
        kill(-data->process_id, SIGTERM);
        int status;
        pid_t reaped = 0;
        for (int i = 0; i < 100 && reaped == 0; i++) {
            reaped = waitpid(data->process_id, &status, WNOHANG);
            if (reaped == 0) {
                usleep(10000);
            }
        }
        /* The server leads its own group (setsid); SIGKILL sweeps any child that outlived it. */
        kill(-data->process_id, SIGKILL);
        if (reaped == 0) {
            waitpid(data->process_id, &status, 0);
        }
        data->process_id = 0;
    }
    data->read_len = 0;
    data->eof = 0;

    transport->connected = 0;

    LOG_INFO("STDIO transport: disconnected");
    return 0;
}

static int stdio_is_alive(MCPTransport *transport) {
    StdioTransportData *data = transport ? transport->data : NULL;
    if (!data || data->process_id <= 0 || data->eof) {
        return 0;
    }
    int status;
    if (waitpid(data->process_id, &status, WNOHANG) == 0) {
        return 1;
    }
    data->process_id = 0;
    return 0;
}

static int write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static long elapsed_ms(const struct timespec *start) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
}

/* Removes and returns the next newline-terminated line from the read buffer,
 * or NULL when none is complete. */
static char *take_line(StdioTransportData *data) {
    char *nl = data->read_len ? memchr(data->read_buf, '\n', data->read_len) : NULL;
    if (!nl) {
        return NULL;
    }
    size_t line_len = (size_t)(nl - data->read_buf);
    char *line = strndup(data->read_buf, line_len);
    size_t rest = data->read_len - line_len - 1;
    memmove(data->read_buf, nl + 1, rest);
    data->read_len = rest;
    return line;
}

static int is_response_to(const char *line, double id) {
    cJSON *json = cJSON_Parse(line);
    cJSON *msg_id = json ? cJSON_GetObjectItem(json, "id") : NULL;
    int match = cJSON_IsNumber(msg_id) && msg_id->valuedouble == id &&
                (cJSON_GetObjectItem(json, "result") || cJSON_GetObjectItem(json, "error"));
    cJSON_Delete(json);
    return match;
}

static int fill_read_buffer(StdioTransportData *data, int wait_ms) {
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(data->stdout_fd, &read_fds);
    struct timeval timeout = { .tv_sec = wait_ms / 1000, .tv_usec = (wait_ms % 1000) * 1000 };

    int ready = select(data->stdout_fd + 1, &read_fds, NULL, NULL, &timeout);
    if (ready < 0) {
        return errno == EINTR ? 0 : -1;
    }
    if (ready == 0) {
        return 0;
    }

    if (data->read_cap - data->read_len < 4096) {
        size_t cap = data->read_cap ? data->read_cap * 2 : 8192;
        char *grown = realloc(data->read_buf, cap);
        if (!grown) {
            return -1;
        }
        data->read_buf = grown;
        data->read_cap = cap;
    }

    ssize_t n = read(data->stdout_fd, data->read_buf + data->read_len,
                     data->read_cap - data->read_len);
    if (n > 0) {
        data->read_len += (size_t)n;
        return 0;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return 0;
    }
    data->eof = 1;
    return -1;  /* EOF or read error */
}

/* Describes how the child exited, for the log, when it already has. */
static const char *exit_note(StdioTransportData *data, char *buf, size_t size) {
    int status = 0;
    if (data->process_id > 0 && waitpid(data->process_id, &status, WNOHANG) == data->process_id) {
        data->process_id = 0;
        if (WIFEXITED(status)) {
            snprintf(buf, size, " (exit status %d%s)", WEXITSTATUS(status),
                     WEXITSTATUS(status) == STDIO_EXEC_FAILED ? ", command could not be executed" : "");
            return buf;
        }
    }
    return "";
}

static int stdio_send_request(MCPTransport *transport, const char *request, char **response) {
    if (!transport || !transport->connected || !request || !response || mcp_transport_cancelled(transport)) {
        return -1;
    }

    StdioTransportData *data = transport->data;
    if (!data || data->stdin_fd <= 0 || data->stdout_fd <= 0) {
        LOG_ERROR("STDIO transport: not connected");
        return -1;
    }

    *response = NULL;

    McpRequestInfo info;
    if (mcp_request_info_parse(request, &info) != 0) {
        LOG_ERROR("STDIO transport: request is not a JSON object");
        return -1;
    }

    if (write_all(data->stdin_fd, request, strlen(request)) != 0 ||
        write_all(data->stdin_fd, "\n", 1) != 0) {
        LOG_ERROR("STDIO transport: failed to write request");
        return -1;
    }

    if (!info.has_id) {
        return 0;
    }

    /* Lines that are not the response to this request (notifications, replies
     * to requests that already timed out) are discarded. */
    char note[96] = "";
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        char *line;
        while ((line = take_line(data)) != NULL) {
            if (is_response_to(line, info.id)) {
                *response = line;
                return 0;
            }
            free(line);
        }

        if (mcp_transport_cancelled(transport)) {
            LOG_INFO("STDIO transport: request cancelled");
            return -1;
        }

        long remaining = STDIO_REQUEST_TIMEOUT_MS - elapsed_ms(&start);
        if (remaining <= 0) {
            LOG_ERROR("STDIO transport: timeout waiting for response");
            return -1;
        }
        if (fill_read_buffer(data, remaining < 100 ? (int)remaining : 100) != 0) {
            LOG_ERROR("STDIO transport: server closed the connection%s", exit_note(data, note, sizeof(note)));
            return -1;
        }
    }
}


static void stdio_destroy(MCPTransport *transport) {
    if (!transport) {
        return;
    }

    stdio_disconnect(transport);
    StdioTransportData *data = transport->data;
    if (data) {
        free(data->read_buf);
    }
    free(transport->data);
    free(transport);
}

const MCPTransportOps mcp_transport_stdio_ops = {
    .connect = stdio_connect,
    .disconnect = stdio_disconnect,
    .send_request = stdio_send_request,
    .is_alive = stdio_is_alive,
    .destroy = stdio_destroy
};
