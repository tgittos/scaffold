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
#include <cJSON.h>

#define STDIO_REQUEST_TIMEOUT_MS 30000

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

    if (pipe(stdin_pipe) == -1) {
        LOG_ERROR("STDIO transport: failed to create stdin pipe: %s", strerror(errno));
        return -1;
    }

    if (pipe(stdout_pipe) == -1) {
        LOG_ERROR("STDIO transport: failed to create stdout pipe: %s", strerror(errno));
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        LOG_ERROR("STDIO transport: failed to fork: %s", strerror(errno));
        close(stdin_pipe[0]);
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        /* Child process */
        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);

        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stdin_pipe[0]);
        close(stdout_pipe[1]);

        /* Set environment variables */
        for (size_t i = 0; i < config->env_vars.count; i++) {
            setenv(config->env_vars.data[i].key,
                   config->env_vars.data[i].value, 1);
        }

        /* Build argv array */
        char **argv = malloc((config->args.count + 2) * sizeof(char *));
        if (!argv) {
            _exit(1);
        }

        argv[0] = config->command;
        for (size_t i = 0; i < config->args.count; i++) {
            argv[i + 1] = config->args.data[i];
        }
        argv[config->args.count + 1] = NULL;

        execvp(config->command, argv);
        LOG_ERROR("STDIO transport: execvp failed: %s", strerror(errno));
        _exit(1);
    }

    /* Parent process */
    data->process_id = pid;
    data->stdin_fd = stdin_pipe[1];
    data->stdout_fd = stdout_pipe[0];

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
        kill(data->process_id, SIGTERM);
        int status;
        waitpid(data->process_id, &status, WNOHANG);
        data->process_id = 0;
    }

    transport->connected = 0;

    LOG_INFO("STDIO transport: disconnected");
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
    return -1;  /* EOF or read error */
}

static int stdio_send_request(MCPTransport *transport, const char *request, char **response) {
    if (!transport || !transport->connected || !request || !response) {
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

        long remaining = STDIO_REQUEST_TIMEOUT_MS - elapsed_ms(&start);
        if (remaining <= 0) {
            LOG_ERROR("STDIO transport: timeout waiting for response");
            return -1;
        }
        if (fill_read_buffer(data, remaining < 100 ? (int)remaining : 100) != 0) {
            LOG_ERROR("STDIO transport: server closed the connection");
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
    .destroy = stdio_destroy
};
