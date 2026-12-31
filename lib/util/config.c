#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "log.h"
#include "config.h"
#include "app_home.h"
#include "env_expand.h"
#include "../ui/tui/app/ui.h"
#include <defaults.h>
#include <cJSON.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>

static agent_config_t *g_config = NULL;

/* Substring identifying a Codex backend URL; such model_configs entries
 * are skipped at load (the Codex provider is removed and not supported).
 * Kept local
 * rather than borrowed from llm_provider.h. */
#define MODEL_CONFIG_CODEX_URL_PATTERN "chatgpt.com/backend-api/codex"

static void free_model_configs(agent_config_t *config)
{
    if (!config) return;
    for (size_t i = 0; i < config->model_config_count; i++) {
        free(config->model_configs[i].name);
        free(config->model_configs[i].model);
        free(config->model_configs[i].api_url);
    }
    free(config->model_configs);
    config->model_configs = NULL;
    config->model_config_count = 0;
}

static void free_plugin_unrestricted(agent_config_t *config)
{
    if (!config) return;
    for (size_t i = 0; i < config->plugin_unrestricted_count; i++) {
        free(config->plugin_unrestricted[i]);
    }
    free(config->plugin_unrestricted);
    config->plugin_unrestricted = NULL;
    config->plugin_unrestricted_count = 0;
}

/* Valid "effort" values accepted by providers that support a reasoning-effort
 * knob. Anything else is rejected with a warning and treated as unset. */
static int effort_is_valid(const char *value) {
    if (value == NULL) return 0;
    static const char *valid[] = { "low", "medium", "high", "xhigh", "max" };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        if (strcmp(value, valid[i]) == 0) return 1;
    }
    return 0;
}

/* Valid "media_transport" values: raw shared-memory pixels where possible,
 * PNG everywhere, or auto (the default: raw locally, PNG otherwise). */
static int media_transport_is_valid(const char *value) {
    if (value == NULL) return 0;
    return strcmp(value, "auto") == 0 || strcmp(value, "raw") == 0 || strcmp(value, "png") == 0;
}

static int config_set_defaults(agent_config_t *config)
{
    if (!config) return -1;

    config->api_url = NULL;
    config->model = NULL;
    config->api_key = NULL;
    config->anthropic_api_key = NULL;
    config->openai_api_key = NULL;
    config->openai_api_url = NULL;
    config->embedding_api_url = NULL;
    config->embedding_model = NULL;
    config->system_prompt = NULL;
    config->effort = NULL;
    config->config_file_path = NULL;
    config->config_loaded = false;
    config->model_configs = NULL;
    config->model_config_count = 0;
    config->plugin_unrestricted = NULL;
    config->plugin_unrestricted_count = 0;

    config->api_url = strdup(DEFAULT_API_URL);
    if (!config->api_url) return -1;

    config->model = strdup(DEFAULT_MODEL);
    if (!config->model) return -1;

    config->context_window = DEFAULT_CONTEXT_WINDOW;
    config->tool_result_max_bytes = DEFAULT_TOOL_RESULT_MAX_BYTES;
    config->max_tokens = DEFAULT_MAX_TOKENS;

    config->api_max_retries = DEFAULT_API_MAX_RETRIES;
    config->api_retry_delay_ms = DEFAULT_API_RETRY_DELAY_MS;
    config->api_backoff_factor = DEFAULT_API_BACKOFF_FACTOR;

    config->max_subagents = DEFAULT_MAX_SUBAGENTS;
    config->subagent_timeout = DEFAULT_SUBAGENT_TIMEOUT;
    config->max_workers_per_goal = 3;
    config->shell_max_timeout = DEFAULT_SHELL_MAX_TIMEOUT;
    config->check_timeout = 0;
    config->check_output_tail_bytes = DEFAULT_CHECK_OUTPUT_TAIL_BYTES;

    config->enable_streaming = DEFAULT_ENABLE_STREAMING;
    config->json_output_mode = DEFAULT_JSON_OUTPUT_MODE;
    config->check_updates = DEFAULT_CHECK_UPDATES;

    return 0;
}


static int config_update_api_key_selection(agent_config_t *config)
{
    if (!config) return -1;

    // Select the appropriate API key based on which provider the URL points to
    const char *key = config->api_url && strstr(config->api_url, "api.anthropic.com") != NULL
                          ? config->anthropic_api_key
                          : config->openai_api_key;
    if (!key) return 0;

    // Expanded per use so a saved config keeps the ${VAR} reference.
    char *expanded = env_expand_vars(key);
    if (!expanded) return -1;
    free(config->api_key);
    config->api_key = expanded;
    return 0;
}

static void config_generate_default_file(void)
{
    if (!g_config) return;

    const char *env_openai_key = getenv("OPENAI_API_KEY");
    const char *env_anthropic_key = getenv("ANTHROPIC_API_KEY");

    free(g_config->openai_api_key);
    g_config->openai_api_key = strdup(env_openai_key ? env_openai_key : "");
    if (!g_config->openai_api_key) return;

    free(g_config->anthropic_api_key);
    g_config->anthropic_api_key = strdup(env_anthropic_key ? env_anthropic_key : "");
    if (!g_config->anthropic_api_key) return;

    (void)config_update_api_key_selection(g_config);

    if (app_home_ensure_exists() != 0) return;

    char *config_file = app_home_path("config.json");
    if (config_file) {
        if (config_save_to_file(config_file) == 0) {
            LOG_INFO("[Config] Created %s with API keys from environment", config_file);
        }
        free(config_file);
    }
}


int config_load_from_file(const char *filepath)
{
    if (!g_config || !filepath) return -1;

    FILE *file = fopen(filepath, "r");
    if (!file) {
        return -1;
    }

    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    if (file_size <= 0) {
        fclose(file);
        return -1;
    }

    char *json_content = malloc(file_size + 1);
    if (!json_content) {
        fclose(file);
        return -1;
    }

    size_t bytes_read = fread(json_content, 1, file_size, file);
    json_content[bytes_read] = '\0';
    fclose(file);

    cJSON *json = cJSON_Parse(json_content);
    free(json_content);

    if (!json) {
        ui_printf(UI_ERR, "Error: Invalid JSON in config file %s\n", filepath);
        return -1;
    }

    // strdup failures are non-fatal -- we keep the previous value
    cJSON *item;
    char *new_val;

    item = cJSON_GetObjectItem(json, "api_url");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->api_url);
            g_config->api_url = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "model");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->model);
            g_config->model = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "anthropic_api_key");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->anthropic_api_key);
            g_config->anthropic_api_key = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "openai_api_key");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->openai_api_key);
            g_config->openai_api_key = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "openai_api_url");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->openai_api_url);
            g_config->openai_api_url = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "embedding_api_url");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->embedding_api_url);
            g_config->embedding_api_url = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "embedding_model");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->embedding_model);
            g_config->embedding_model = new_val;
        }
    }

    const char *string_keys[] = {"theme", "color"};
    char **string_fields[] = {&g_config->theme, &g_config->color};
    for (size_t i = 0; i < 2; i++) {
        item = cJSON_GetObjectItem(json, string_keys[i]);
        if (cJSON_IsString(item) && (new_val = strdup(item->valuestring)) != NULL) {
            free(*string_fields[i]);
            *string_fields[i] = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "keybindings");
    if (cJSON_IsObject(item) && (new_val = cJSON_PrintUnformatted(item)) != NULL) {
        free(g_config->keybindings_json);
        g_config->keybindings_json = new_val;
    }

    item = cJSON_GetObjectItem(json, "model_configs");
    if (cJSON_IsObject(item)) {
        model_config_t *entries = NULL;
        size_t count = 0;
        size_t capacity = 0;
        cJSON *child;
        cJSON_ArrayForEach(child, item) {
            const char *name = child->string;
            if (!name) {
                LOG_WARN("Ignoring invalid \"model_configs\" entry: unnamed");
                continue;
            }
            if (!cJSON_IsObject(child)) {
                LOG_WARN("Ignoring invalid \"model_configs\" entry \"%s\": not an object", name ? name : "");
                continue;
            }
            cJSON *model_item = cJSON_GetObjectItem(child, "model");
            cJSON *api_item = cJSON_GetObjectItem(child, "api_url");
            cJSON *window_item = cJSON_GetObjectItem(child, "context_window");
            if (!cJSON_IsString(model_item)) {
                LOG_WARN("Ignoring invalid \"model_configs\" entry \"%s\": \"model\" is missing or not a string", name ? name : "");
                continue;
            }
            if (api_item && !cJSON_IsString(api_item)) {
                LOG_WARN("Ignoring invalid \"model_configs\" entry \"%s\": \"api_url\" is not a string", name ? name : "");
                continue;
            }
            if (window_item && (!cJSON_IsNumber(window_item) || window_item->valueint <= 0)) {
                LOG_WARN("Ignoring invalid \"model_configs\" entry \"%s\": \"context_window\" is not a positive number", name ? name : "");
                continue;
            }
            if (cJSON_IsString(api_item) && strstr(api_item->valuestring, MODEL_CONFIG_CODEX_URL_PATTERN) != NULL) {
                LOG_WARN("Ignoring \"model_configs\" entry \"%s\": Codex backend URLs are not supported", name ? name : "");
                continue;
            }
            if (count == capacity) {
                size_t new_capacity = capacity ? capacity * 2 : 4;
                model_config_t *grown = realloc(entries, new_capacity * sizeof(*grown));
                if (!grown) {
                    for (size_t i = 0; i < count; i++) {
                        free(entries[i].name);
                        free(entries[i].model);
                        free(entries[i].api_url);
                    }
                    free(entries);
                    entries = NULL;
                    count = 0;
                    capacity = 0;
                    break;
                }
                entries = grown;
                capacity = new_capacity;
            }
            model_config_t entry;
            memset(&entry, 0, sizeof(entry));
            entry.name = strdup(name);
            entry.model = entry.name ? strdup(model_item->valuestring) : NULL;
            if (cJSON_IsString(api_item))
                entry.api_url = (entry.name && entry.model) ? strdup(api_item->valuestring) : NULL;
            if (!entry.name || !entry.model || (cJSON_IsString(api_item) && !entry.api_url)) {
                free(entry.name);
                free(entry.model);
                free(entry.api_url);
                continue;
            }
            entry.context_window = cJSON_IsNumber(window_item) ? window_item->valueint : 0;
            entries[count++] = entry;
        }
        free_model_configs(g_config);
        g_config->model_configs = entries;
        g_config->model_config_count = count;
    }

    /* plugin_unrestricted: array of plugin executable basenames whose hard
     * rlimits are unlimited at spawn. Invalid entries are ignored. */
    item = cJSON_GetObjectItem(json, "plugin_unrestricted");
    if (cJSON_IsArray(item)) {
        char **names = NULL;
        size_t count = 0;
        cJSON *child;
        cJSON_ArrayForEach(child, item) {
            if (!cJSON_IsString(child) || !child->valuestring[0] ||
                strchr(child->valuestring, '/') != NULL) {
                LOG_WARN("Ignoring invalid \"plugin_unrestricted\" entry: expected a plugin "
                         "executable name without '/'");
                continue;
            }
            char **grown = realloc(names, (count + 1) * sizeof(*grown));
            if (!grown) break;
            names = grown;
            char *dup = strdup(child->valuestring);
            if (!dup) break;
            names[count++] = dup;
        }
        free_plugin_unrestricted(g_config);
        g_config->plugin_unrestricted = names;
        g_config->plugin_unrestricted_count = count;
    } else if (item) {
        LOG_WARN("Ignoring invalid \"plugin_unrestricted\" value: expected an array of "
                 "plugin executable names");
    }

    item = cJSON_GetObjectItem(json, "system_prompt");
    if (cJSON_IsString(item)) {
        new_val = strdup(item->valuestring);
        if (new_val) {
            free(g_config->system_prompt);
            g_config->system_prompt = new_val;
        }
    }

    item = cJSON_GetObjectItem(json, "effort");
    if (cJSON_IsString(item)) {
        if (effort_is_valid(item->valuestring)) {
            new_val = strdup(item->valuestring);
            if (new_val) {
                free(g_config->effort);
                g_config->effort = new_val;
            }
        } else {
            LOG_WARN("Ignoring invalid \"effort\" value %s; expected one of low, medium, high, xhigh, max",
                     item->valuestring);
        }
    }

    item = cJSON_GetObjectItem(json, "media_transport");
    if (cJSON_IsString(item)) {
        if (media_transport_is_valid(item->valuestring)) {
            new_val = strdup(item->valuestring);
            if (new_val) {
                free(g_config->media_transport);
                g_config->media_transport = new_val;
            }
        } else {
            LOG_WARN("Ignoring invalid \"media_transport\" value %s; expected one of auto, raw, png",
                     item->valuestring);
        }
    }

    item = cJSON_GetObjectItem(json, "context_window");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->context_window = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "tool_result_max_bytes");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->tool_result_max_bytes = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "max_tokens");
    if (cJSON_IsNumber(item)) {
        g_config->max_tokens = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "api_max_retries");
    if (cJSON_IsNumber(item) && item->valueint >= 0) {
        g_config->api_max_retries = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "api_retry_delay_ms");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->api_retry_delay_ms = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "api_backoff_factor");
    if (cJSON_IsNumber(item) && item->valuedouble > 0) {
        g_config->api_backoff_factor = (float)item->valuedouble;
    }

    item = cJSON_GetObjectItem(json, "max_subagents");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->max_subagents = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "subagent_timeout");
    if (cJSON_IsNumber(item) && item->valuedouble >= 0 &&
        item->valuedouble <= (double)INT_MAX &&
        item->valuedouble == (double)(int)item->valuedouble) {
        g_config->subagent_timeout = (int)item->valuedouble;
    }

    item = cJSON_GetObjectItem(json, "max_workers_per_goal");
    if (cJSON_IsNumber(item) && item->valueint > 0 && item->valueint <= 20) {
        g_config->max_workers_per_goal = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "shell_max_timeout");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->shell_max_timeout = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "check_timeout");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->check_timeout = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "check_output_tail_bytes");
    if (cJSON_IsNumber(item) && item->valueint > 0) {
        g_config->check_output_tail_bytes = item->valueint;
    }

    item = cJSON_GetObjectItem(json, "enable_streaming");
    if (cJSON_IsBool(item)) {
        g_config->enable_streaming = cJSON_IsTrue(item);
    }

    item = cJSON_GetObjectItem(json, "check_updates");
    if (cJSON_IsBool(item)) {
        g_config->check_updates = cJSON_IsTrue(item);
    }

    (void)config_update_api_key_selection(g_config);

    cJSON_Delete(json);
    g_config->config_loaded = true;

    new_val = strdup(filepath);
    if (new_val) {
        free(g_config->config_file_path);
        g_config->config_file_path = new_val;
    }

    return 0;
}

int config_save_to_file(const char *filepath)
{
    if (!g_config || !filepath) return -1;

    cJSON *json = cJSON_CreateObject();
    if (!json) return -1;

    if (g_config->api_url)
        cJSON_AddStringToObject(json, "api_url", g_config->api_url);
    if (g_config->model)
        cJSON_AddStringToObject(json, "model", g_config->model);

    // Both key fields are always written so users see them in the config file
    cJSON_AddStringToObject(json, "anthropic_api_key", g_config->anthropic_api_key ? g_config->anthropic_api_key : "");
    cJSON_AddStringToObject(json, "openai_api_key", g_config->openai_api_key ? g_config->openai_api_key : "");

    if (g_config->openai_api_url)
        cJSON_AddStringToObject(json, "openai_api_url", g_config->openai_api_url);
    if (g_config->embedding_api_url)
        cJSON_AddStringToObject(json, "embedding_api_url", g_config->embedding_api_url);
    if (g_config->embedding_model)
        cJSON_AddStringToObject(json, "embedding_model", g_config->embedding_model);
    if (g_config->system_prompt)
        cJSON_AddStringToObject(json, "system_prompt", g_config->system_prompt);
    if (g_config->effort)
        cJSON_AddStringToObject(json, "effort", g_config->effort);
    if (g_config->theme)
        cJSON_AddStringToObject(json, "theme", g_config->theme);
    if (g_config->color)
        cJSON_AddStringToObject(json, "color", g_config->color);
    if (g_config->media_transport)
        cJSON_AddStringToObject(json, "media_transport", g_config->media_transport);
    if (g_config->keybindings_json) {
        cJSON *keybindings = cJSON_Parse(g_config->keybindings_json);
        if (keybindings) cJSON_AddItemToObject(json, "keybindings", keybindings);
    }

    cJSON_AddNumberToObject(json, "context_window", g_config->context_window);
    cJSON_AddNumberToObject(json, "tool_result_max_bytes", g_config->tool_result_max_bytes);
    cJSON_AddNumberToObject(json, "max_tokens", g_config->max_tokens);

    cJSON_AddNumberToObject(json, "api_max_retries", g_config->api_max_retries);
    cJSON_AddNumberToObject(json, "api_retry_delay_ms", g_config->api_retry_delay_ms);
    cJSON_AddNumberToObject(json, "api_backoff_factor", (double)g_config->api_backoff_factor);

    cJSON_AddNumberToObject(json, "max_subagents", g_config->max_subagents);
    cJSON_AddNumberToObject(json, "subagent_timeout", g_config->subagent_timeout);
    cJSON_AddNumberToObject(json, "max_workers_per_goal", g_config->max_workers_per_goal);
    cJSON_AddNumberToObject(json, "shell_max_timeout", g_config->shell_max_timeout);
    if (g_config->check_timeout > 0) {
        cJSON_AddNumberToObject(json, "check_timeout", g_config->check_timeout);
    }
    cJSON_AddNumberToObject(json, "check_output_tail_bytes", g_config->check_output_tail_bytes);

    cJSON_AddBoolToObject(json, "enable_streaming", g_config->enable_streaming);
    cJSON_AddBoolToObject(json, "check_updates", g_config->check_updates);

    if (g_config->model_config_count > 0 && g_config->model_configs) {
        cJSON *model_configs = cJSON_CreateObject();
        if (model_configs) {
            for (size_t i = 0; i < g_config->model_config_count; i++) {
                const model_config_t *entry = &g_config->model_configs[i];
                if (!entry->name || !entry->model) continue;
                cJSON *entry_json = cJSON_CreateObject();
                if (!entry_json) continue;
                cJSON_AddStringToObject(entry_json, "model", entry->model);
                if (entry->api_url)
                    cJSON_AddStringToObject(entry_json, "api_url", entry->api_url);
                if (entry->context_window > 0)
                    cJSON_AddNumberToObject(entry_json, "context_window", entry->context_window);
                cJSON_AddItemToObject(model_configs, entry->name, entry_json);
            }
            cJSON_AddItemToObject(json, "model_configs", model_configs);
        }
    }

    if (g_config->plugin_unrestricted_count > 0 && g_config->plugin_unrestricted) {
        cJSON *names = cJSON_CreateArray();
        if (names) {
            for (size_t i = 0; i < g_config->plugin_unrestricted_count; i++) {
                if (g_config->plugin_unrestricted[i])
                    cJSON_AddItemToArray(names, cJSON_CreateString(g_config->plugin_unrestricted[i]));
            }
            cJSON_AddItemToObject(json, "plugin_unrestricted", names);
        }
    }

    char *json_string = cJSON_Print(json);
    cJSON_Delete(json);

    if (!json_string) return -1;

    FILE *file = fopen(filepath, "w");
    if (!file) {
        free(json_string);
        return -1;
    }

    size_t written = fwrite(json_string, 1, strlen(json_string), file);
    fclose(file);
    free(json_string);

    return (written > 0) ? 0 : -1;
}

static int config_init_internal(int create_default_file)
{
    if (g_config) {
        return 0;
    }

    g_config = malloc(sizeof(agent_config_t));
    if (!g_config) return -1;

    memset(g_config, 0, sizeof(agent_config_t));

    if (config_set_defaults(g_config) != 0) {
        config_cleanup();
        return -1;
    }

    bool config_loaded = false;

    char *config_file = app_home_path("config.json");
    if (config_file) {
        if (access(config_file, R_OK) == 0) {
            if (config_load_from_file(config_file) == 0) {
                config_loaded = true;
            }
        }
        free(config_file);
    }

    if (!config_loaded && create_default_file) {
        config_generate_default_file();
    }

    // Environment variables take precedence over config file values
    const char *env_openai_key = getenv("OPENAI_API_KEY");
    const char *env_anthropic_key = getenv("ANTHROPIC_API_KEY");

    if (env_openai_key) {
        char *new_key = strdup(env_openai_key);
        if (new_key) {
            free(g_config->openai_api_key);
            g_config->openai_api_key = new_key;
        }
    }

    if (env_anthropic_key) {
        char *new_key = strdup(env_anthropic_key);
        if (new_key) {
            free(g_config->anthropic_api_key);
            g_config->anthropic_api_key = new_key;
        }
    }

    (void)config_update_api_key_selection(g_config);

    return 0;
}

int config_init(void)
{
    return config_init_internal(1);
}

int config_init_existing(void)
{
    return config_init_internal(0);
}

agent_config_t* config_get(void)
{
    return g_config;
}

void config_cleanup(void)
{
    if (!g_config) return;

    free(g_config->api_url);
    free(g_config->model);
    free(g_config->api_key);
    free(g_config->anthropic_api_key);
    free(g_config->openai_api_key);
    free(g_config->openai_api_url);
    free(g_config->embedding_api_url);
    free(g_config->embedding_model);
    free(g_config->system_prompt);
    free(g_config->effort);
    free(g_config->config_file_path);
    free(g_config->theme);
    free(g_config->color);
    free(g_config->media_transport);
    free(g_config->keybindings_json);
    free_model_configs(g_config);
    free_plugin_unrestricted(g_config);

    free(g_config);
    g_config = NULL;
}

int config_set(const char *key, const char *value)
{
    if (!g_config || !key) return -1;

    bool need_api_key_update = false;
    char *new_val = NULL;

    if (value) {
        new_val = strdup(value);
        if (!new_val) return -1;
    }

    if (strcmp(key, "api_url") == 0) {
        free(g_config->api_url);
        g_config->api_url = new_val;
        need_api_key_update = true;
    } else if (strcmp(key, "model") == 0) {
        free(g_config->model);
        g_config->model = new_val;
    } else if (strcmp(key, "anthropic_api_key") == 0) {
        free(g_config->anthropic_api_key);
        g_config->anthropic_api_key = new_val;
        need_api_key_update = true;
    } else if (strcmp(key, "openai_api_key") == 0) {
        free(g_config->openai_api_key);
        g_config->openai_api_key = new_val;
        need_api_key_update = true;
    } else if (strcmp(key, "openai_api_url") == 0) {
        free(g_config->openai_api_url);
        g_config->openai_api_url = new_val;
    } else if (strcmp(key, "embedding_api_url") == 0) {
        free(g_config->embedding_api_url);
        g_config->embedding_api_url = new_val;
    } else if (strcmp(key, "embedding_model") == 0) {
        free(g_config->embedding_model);
        g_config->embedding_model = new_val;
    } else if (strcmp(key, "system_prompt") == 0) {
        free(g_config->system_prompt);
        g_config->system_prompt = new_val;
    } else if (strcmp(key, "effort") == 0) {
        if (new_val == NULL || effort_is_valid(new_val)) {
            free(g_config->effort);
            g_config->effort = new_val;
        } else {
            LOG_WARN("Ignoring invalid \"effort\" value %s; expected one of low, medium, high, xhigh, max",
                     new_val);
            free(new_val);
        }
    } else if (strcmp(key, "media_transport") == 0) {
        if (new_val == NULL || media_transport_is_valid(new_val)) {
            free(g_config->media_transport);
            g_config->media_transport = new_val;
        } else {
            LOG_WARN("Ignoring invalid \"media_transport\" value %s; expected one of auto, raw, png",
                     new_val);
            free(new_val);
        }
    } else if (strcmp(key, "context_window") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            if (parsed > 0) g_config->context_window = parsed;
        }
    } else if (strcmp(key, "tool_result_max_bytes") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            if (parsed > 0) g_config->tool_result_max_bytes = parsed;
        }
    } else if (strcmp(key, "shell_max_timeout") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            if (parsed > 0) g_config->shell_max_timeout = parsed;
        }
    } else if (strcmp(key, "max_tokens") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            g_config->max_tokens = parsed;
        }
    } else if (strcmp(key, "api_max_retries") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            if (parsed >= 0) g_config->api_max_retries = parsed;
        }
    } else if (strcmp(key, "max_workers_per_goal") == 0) {
        free(new_val);
        if (value) {
            int parsed = atoi(value);
            if (parsed > 0 && parsed <= 20) g_config->max_workers_per_goal = parsed;
        }
    } else if (strcmp(key, "subagent_timeout") == 0) {
        free(new_val);
        if (value) {
            char *end = NULL;
            errno = 0;
            long parsed = strtol(value, &end, 10);
            if (end != value && *end == '\0' && errno == 0 &&
                parsed >= 0 && parsed <= INT_MAX) {
                g_config->subagent_timeout = (int)parsed;
            } else {
                LOG_WARN("Ignoring invalid \"subagent_timeout\" value %s; expected a non-negative integer",
                         value);
            }
        }
    } else {
        free(new_val);
        return -1;
    }

    if (need_api_key_update) {
        (void)config_update_api_key_selection(g_config);
    }

    return 0;
}

const char* config_get_string(const char *key)
{
    if (!g_config || !key) return NULL;

    if (strcmp(key, "api_url") == 0) {
        return g_config->api_url;
    } else if (strcmp(key, "model") == 0) {
        return g_config->model;
    } else if (strcmp(key, "api_key") == 0) {
        return g_config->api_key;
    } else if (strcmp(key, "anthropic_api_key") == 0) {
        return g_config->anthropic_api_key;
    } else if (strcmp(key, "openai_api_key") == 0) {
        return g_config->openai_api_key;
    } else if (strcmp(key, "openai_api_url") == 0) {
        return g_config->openai_api_url;
    } else if (strcmp(key, "embedding_api_url") == 0) {
        return g_config->embedding_api_url;
    } else if (strcmp(key, "embedding_model") == 0) {
        return g_config->embedding_model;
    } else if (strcmp(key, "system_prompt") == 0) {
        return g_config->system_prompt;
    } else if (strcmp(key, "effort") == 0) {
        return g_config->effort;
    } else if (strcmp(key, "theme") == 0) {
        return g_config->theme;
    } else if (strcmp(key, "color") == 0) {
        return g_config->color;
    } else if (strcmp(key, "media_transport") == 0) {
        return g_config->media_transport;
    }

    return NULL;
}

const char* config_get_json(const char *key)
{
    if (!g_config || !key) return NULL;
    if (strcmp(key, "keybindings") == 0) return g_config->keybindings_json;
    return NULL;
}

int config_get_int(const char *key, int default_value)
{
    if (!g_config || !key) return default_value;

    if (strcmp(key, "context_window") == 0) {
        return g_config->context_window;
    } else if (strcmp(key, "tool_result_max_bytes") == 0) {
        return g_config->tool_result_max_bytes;
    } else if (strcmp(key, "max_tokens") == 0) {
        return g_config->max_tokens;
    } else if (strcmp(key, "api_max_retries") == 0) {
        return g_config->api_max_retries;
    } else if (strcmp(key, "api_retry_delay_ms") == 0) {
        return g_config->api_retry_delay_ms;
    } else if (strcmp(key, "max_subagents") == 0) {
        return g_config->max_subagents;
    } else if (strcmp(key, "subagent_timeout") == 0) {
        return g_config->subagent_timeout;
    } else if (strcmp(key, "max_workers_per_goal") == 0) {
        return g_config->max_workers_per_goal;
    } else if (strcmp(key, "shell_max_timeout") == 0) {
        return g_config->shell_max_timeout;
    } else if (strcmp(key, "check_timeout") == 0) {
        return g_config->check_timeout > 0 ? g_config->check_timeout
                                           : g_config->shell_max_timeout;
    } else if (strcmp(key, "check_output_tail_bytes") == 0) {
        return g_config->check_output_tail_bytes;
    }

    return default_value;
}

float config_get_float(const char *key, float default_value)
{
    if (!g_config || !key) return default_value;

    if (strcmp(key, "api_backoff_factor") == 0) {
        return g_config->api_backoff_factor;
    }

    return default_value;
}

bool config_get_bool(const char *key, bool default_value)
{
    if (!g_config || !key) return default_value;

    if (strcmp(key, "enable_streaming") == 0) {
        return g_config->enable_streaming;
    } else if (strcmp(key, "check_updates") == 0) {
        return g_config->check_updates;
    }

    return default_value;
}

const char* config_resolve_model(const char *name)
{
    if (!name || !g_config) return name;

    const model_config_t *mc = config_find_model_config(name);
    if (mc) return mc->model;

    return name;
}

const model_config_t *config_find_model_config(const char *name)
{
    if (!name || !g_config || !g_config->model_configs) return NULL;
    for (size_t i = 0; i < g_config->model_config_count; i++) {
        if (g_config->model_configs[i].name && strcmp(g_config->model_configs[i].name, name) == 0)
            return &g_config->model_configs[i];
    }
    return NULL;
}

size_t config_model_config_count(void)
{
    return g_config ? g_config->model_config_count : 0;
}

const model_config_t *config_model_config_at(size_t index)
{
    if (!g_config || !g_config->model_configs || index >= g_config->model_config_count) return NULL;
    return &g_config->model_configs[index];
}
