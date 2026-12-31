#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char *name;            /* owned; config-file key, case-sensitive */
    char *model;           /* owned; required */
    char *api_url;         /* owned; NULL when unset */
    int context_window;    /* 0 when unset */
} model_config_t;

typedef struct {
    char *api_url;
    char *model;
    char *api_key;
    char *anthropic_api_key;
    char *openai_api_key;
    char *openai_api_url;
    char *embedding_api_url;
    char *embedding_model;
    char *system_prompt;
    char *effort;             // reasoning effort sent to the provider; NULL = unset, nothing sent
    int context_window;
    int tool_result_max_bytes;
    int max_tokens;

    int api_max_retries;
    int api_retry_delay_ms;
    float api_backoff_factor;

    int max_subagents;
    int subagent_timeout;       // seconds
    int max_workers_per_goal;
    int shell_max_timeout;      // seconds
    int check_timeout;          // seconds; 0 = unset, use shell_max_timeout
    int check_output_tail_bytes;

    bool enable_streaming;
    bool json_output_mode;
    bool check_updates;

    char *theme;                // built-in theme name, or themes/<name>.json under the app home
    char *color;                // "auto", "never", "16", "256" or "truecolor"
    char *media_transport;      // "auto", "raw" or "png": how a media view's frames are sent
    char *keybindings_json;     // unformatted JSON of the "keybindings" object

    model_config_t *model_configs;
    size_t model_config_count;

    /* Plugin executable basenames that get unlimited hard rlimits at spawn
     * (the built-in "media" entry is always included too). */
    char **plugin_unrestricted;
    size_t plugin_unrestricted_count;

    char *config_file_path;
    bool config_loaded;
} agent_config_t;

/**
 * Initialize the configuration system
 * Loads configuration with increasing priority:
 * 1. Built-in defaults (lowest)
 * 2. $SCAFFOLD_HOME/config.json (default ~/.local/scaffold/config.json)
 * 3. Environment variables (highest, override config file values)
 *
 * @return 0 on success, -1 on error
 */
int config_init(void);

/**
 * Initialize the configuration like config_init() but never write a default
 * file: $SCAFFOLD_HOME/config.json is read when it exists and nothing is
 * created when it does not (defaults and environment variables apply).
 * A no-op when config_init() already ran.
 *
 * @return 0 on success, -1 on error
 */
int config_init_existing(void);

/**
 * Get the global configuration instance
 * Must call config_init() first
 *
 * @return Pointer to global config, or NULL if not initialized
 */
agent_config_t* config_get(void);

/**
 * Clean up configuration resources
 */
void config_cleanup(void);

/**
 * Load configuration from a JSON file
 *
 * @param filepath Path to JSON configuration file
 * @return 0 on success, -1 on error
 */
int config_load_from_file(const char *filepath);

/**
 * Save current configuration to a JSON file
 *
 * @param filepath Path to save JSON configuration file
 * @return 0 on success, -1 on error
 */
int config_save_to_file(const char *filepath);

/**
 * Set a configuration value by key
 *
 * @param key Configuration key
 * @param value Configuration value
 * @return 0 on success, -1 on error
 */
int config_set(const char *key, const char *value);

/**
 * Get a configuration value by key
 *
 * @param key Configuration key
 * @return Configuration value or NULL if not found
 */
const char* config_get_string(const char *key);

/* The unformatted JSON of an object-valued key ("keybindings"), or NULL. */
const char* config_get_json(const char *key);

/**
 * Get an integer configuration value by key
 *
 * @param key Configuration key
 * @param default_value Default value if key not found
 * @return Configuration value or default_value
 */
int config_get_int(const char *key, int default_value);

/**
 * Get a float configuration value by key
 *
 * @param key Configuration key
 * @param default_value Default value if key not found
 * @return Configuration value or default_value
 */
float config_get_float(const char *key, float default_value);

/**
 * Get a boolean configuration value by key
 *
 * @param key Configuration key
 * @param default_value Default value if key not found
 * @return Configuration value or default_value
 */
bool config_get_bool(const char *key, bool default_value);

/**
 * Resolve a model name: if it matches a `model_configs` entry name, return
 * that entry's model ID; otherwise return the input as-is.
 *
 * @param name Model config name or raw model ID
 * @return Model ID string (points to config internals or to name itself — do NOT free)
 */
const char* config_resolve_model(const char *name);

/* Find a model_configs entry by exact, case-sensitive name (first match
 * wins). NULL when !name, when config is not initialized, or on no match. */
const model_config_t *config_find_model_config(const char *name);

/* Number of model_configs entries; 0 when config is not initialized. */
size_t config_model_config_count(void);

/* Model config entry at index, in config-file order. NULL when index is
 * out of range or config is not initialized. */
const model_config_t *config_model_config_at(size_t index);

#endif /* CONFIG_H */
