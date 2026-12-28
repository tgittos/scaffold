#include "status_line.h"
#include "output_formatter.h"
#include "tui/app/ui.h"
#include "terminal_width.h"
#include "tui/text/text_c.h"
#include "../agent/prompt_mode.h"
#include "../util/ansi_codes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define STATUS_MAX_AGENTS 8
#define STATUS_AGENT_TASK_LEN 64
#define STATUS_MODEL_NAME_LEN 96

typedef struct {
    char id_short[5];
    char task[STATUS_AGENT_TASK_LEN];
    time_t start_time;
    int shell;
} AgentSummary;

typedef struct {
    pthread_mutex_t mutex;
    bool initialized;

    int active_agent_count;
    AgentSummary agents[STATUS_MAX_AGENTS];
    time_t agents_shown_at;

    bool system_busy;
    char activity_label[64];
    time_t activity_start_time;

    int session_prompt_tokens;
    int session_completion_tokens;
    int last_response_tokens;

    int current_mode;

    char model_name[STATUS_MODEL_NAME_LEN];
    int context_window;
} StatusLineState;

static StatusLineState g_status = {0};

/* Main-thread-only flag — render_info() and clear_rendered() are
 * only called from the REPL main thread. */

void status_line_init(void) {
    memset(&g_status, 0, sizeof(g_status));
    pthread_mutex_init(&g_status.mutex, NULL);
    g_status.initialized = true;
}

void status_line_cleanup(void) {
    if (!g_status.initialized) return;
    pthread_mutex_destroy(&g_status.mutex);
    g_status.initialized = false;
}

void status_line_update_agents(int count, const StatusAgentInfo *agents) {
    if (!g_status.initialized) return;

    AgentSummary next[STATUS_MAX_AGENTS];
    memset(next, 0, sizeof(next));
    int n = 0;
    for (int i = 0; i < count && n < STATUS_MAX_AGENTS; i++) {
        AgentSummary *a = &next[n++];
        if (agents[i].id) snprintf(a->id_short, sizeof(a->id_short), "%s", agents[i].id);
        if (agents[i].task) snprintf(a->task, STATUS_AGENT_TASK_LEN, "%s", agents[i].task);
        a->start_time = agents[i].start_time;
        a->shell = agents[i].shell;
    }
    const time_t now = time(NULL);

    pthread_mutex_lock(&g_status.mutex);
    /* Callers poll this; only a change in the set or in the displayed
     * seconds reaches the UI. */
    const bool same = n == g_status.active_agent_count &&
                      memcmp(next, g_status.agents, sizeof(next)) == 0 &&
                      (n == 0 || now == g_status.agents_shown_at);
    if (!same) {
        memcpy(g_status.agents, next, sizeof(next));
        g_status.active_agent_count = n;
        g_status.agents_shown_at = now;

        const char *tasks[STATUS_MAX_AGENTS];
        int elapsed[STATUS_MAX_AGENTS];
        int shell[STATUS_MAX_AGENTS];
        for (int i = 0; i < n; i++) {
            tasks[i] = g_status.agents[i].task;
            elapsed[i] = (int)(now - g_status.agents[i].start_time);
            shell[i] = g_status.agents[i].shell;
        }
        ui_status_agents(n, tasks, elapsed, shell);
    }
    pthread_mutex_unlock(&g_status.mutex);
}

void status_line_set_busy(const char *label) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    g_status.system_busy = true;
    if (label) {
        snprintf(g_status.activity_label, sizeof(g_status.activity_label), "%s", label);
    } else {
        g_status.activity_label[0] = '\0';
    }
    g_status.activity_start_time = time(NULL);
    pthread_mutex_unlock(&g_status.mutex);
}

void status_line_set_idle(void) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    g_status.system_busy = false;
    g_status.activity_label[0] = '\0';
    pthread_mutex_unlock(&g_status.mutex);
}

bool status_line_is_busy(void) {
    if (!g_status.initialized) return false;
    pthread_mutex_lock(&g_status.mutex);
    bool busy = g_status.system_busy;
    pthread_mutex_unlock(&g_status.mutex);
    return busy;
}

void status_line_update_tokens(int prompt_tokens, int completion_tokens) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    if (prompt_tokens > 0) g_status.session_prompt_tokens = prompt_tokens;
    if (completion_tokens > 0) g_status.session_completion_tokens += completion_tokens;
    ui_status_tokens(g_status.session_prompt_tokens, g_status.session_completion_tokens);
    pthread_mutex_unlock(&g_status.mutex);
}

void status_line_set_last_response_tokens(int tokens) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    g_status.last_response_tokens = tokens;
    ui_status_last_response(tokens);
    pthread_mutex_unlock(&g_status.mutex);
}

void status_line_set_model(const char *model, int context_window) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    snprintf(g_status.model_name, sizeof(g_status.model_name), "%s", model ? model : "");
    g_status.context_window = context_window;
    ui_status_model(g_status.model_name, context_window);
    pthread_mutex_unlock(&g_status.mutex);
}

void status_line_invalidate_context(void) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    g_status.session_prompt_tokens = 0;
    pthread_mutex_unlock(&g_status.mutex);
    ui_status_invalidate_context();
}

static void format_token_count(int tokens, char *buf, size_t buf_size) {
    if (tokens >= 10000000) {
        snprintf(buf, buf_size, "%dM", (tokens + 500000) / 1000000);
    } else if (tokens >= 1000000) {
        snprintf(buf, buf_size, "%.1fM", tokens / 1000000.0);
    } else if (tokens >= 10000) {
        snprintf(buf, buf_size, "%dk", (tokens + 500) / 1000);
    } else if (tokens >= 1000) {
        snprintf(buf, buf_size, "%.1fk", tokens / 1000.0);
    } else {
        snprintf(buf, buf_size, "%d", tokens);
    }
}

static void format_context(char *buf, size_t buf_size, bool with_model) {
    if (!buf || buf_size == 0) return;
    buf[0] = '\0';
    if (!g_status.initialized) return;

    pthread_mutex_lock(&g_status.mutex);
    char model[STATUS_MODEL_NAME_LEN];
    memcpy(model, g_status.model_name, sizeof(model));
    int window = g_status.context_window;
    int tokens = g_status.session_prompt_tokens;
    pthread_mutex_unlock(&g_status.mutex);

    if (window <= 0 && !model[0]) return;

    char ctx[48] = {0};
    const char *color = "";
    if (window > 0) {
        char window_str[16] = {0};
        format_token_count(window, window_str, sizeof(window_str));
        if (tokens > 0) {
            double pct = tokens * 100.0 / window;
            if (pct > 90.0) color = TERM_BRIGHT_RED;
            else if (pct > 70.0) color = TERM_BRIGHT_YELLOW;
            snprintf(ctx, sizeof(ctx), "%.1f%%/%s", pct, window_str);
        } else {
            snprintf(ctx, sizeof(ctx), "?/%s", window_str);
        }
    } else {
        snprintf(ctx, sizeof(ctx), "?");
    }

    const char *reset = color[0] ? TERM_RESET : "";
    if (with_model && model[0]) {
        snprintf(buf, buf_size, "%s%s%s  " TERM_DIM "%s" TERM_RESET, color, ctx, reset, model);
    } else {
        snprintf(buf, buf_size, "%s%s%s", color, ctx, reset);
    }
}

void status_line_format_context(char *buf, size_t buf_size) {
    format_context(buf, buf_size, true);
}


void status_line_set_mode(int mode) {
    if (!g_status.initialized) return;
    pthread_mutex_lock(&g_status.mutex);
    g_status.current_mode = mode;
    ui_status_mode(mode);
    pthread_mutex_unlock(&g_status.mutex);
}

