/**
 * scaffold - AI Agent Orchestrator CLI
 *
 * Full agent wrapper around libagent with GOAP orchestration,
 * Python tooling, and update management. app_name="scaffold".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include "../../lib/agent/agent.h"
#include "../../lib/agent/change_report.h"
#include "../../lib/agent/prompt_mode.h"
#include "../../lib/util/project_scope.h"
#include "../../lib/util/process_spawn.h"
#include "../../lib/ui/json_output.h"
#include "../../lib/updater/updater.h"
#include "../../lib/plugin/plugin_manager.h"
#include "../../lib/util/executable_path.h"
#include "../../lib/util/app_home.h"
#include "../../lib/util/config.h"
#include "../../lib/auth/openai_login.h"
#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../../lib/util/log.h"
#include "../../lib/util/stdin_reader.h"
#include "../tools/python_extension.h"
#include "../../lib/ui/slash_commands.h"
#include "build/version.h"
#include "ui/tui/app/ui.h"


/**
 * Collect version info from active plugins into caller-allocated arrays.
 * Returns the number of active plugins found.
 * pvi_index maps each active plugin to its PluginManager index (for shutdown_one).
 */
static int collect_plugin_versions(PluginManager *mgr,
                                   plugin_version_info_t *pvi,
                                   int *pvi_index) {
    int active_count = 0;
    for (int i = 0; i < mgr->count; i++) {
        if (!mgr->plugins[i].initialized) continue;
        pvi[active_count].name = mgr->plugins[i].manifest.name;
        pvi[active_count].version = mgr->plugins[i].manifest.version;
        if (pvi_index) pvi_index[active_count] = i;
        active_count++;
    }
    return active_count;
}

static void print_version(void) {
    ui_printf(UI_OUT, "scaffold %s (%s)\n", SCAFFOLD_VERSION, SCAFFOLD_GIT_HASH);
}

static void print_help(const char *program_name) {
    ui_printf(UI_OUT, "scaffold %s - autonomous coding agent\n\n", SCAFFOLD_VERSION);
    ui_printf(UI_OUT, "Usage: %s [OPTIONS] [MESSAGE]\n\n", program_name);
    ui_printf(UI_OUT, "Options:\n");
    ui_printf(UI_OUT, "  -h, --help                   Show this help message and exit\n");
    ui_printf(UI_OUT, "  -v, --version                Show version information and exit\n");
    ui_printf(UI_OUT, "  --debug                      Enable all debug output (legacy, same as --log debug)\n");
    ui_printf(UI_OUT, "  --log <level>                Set log level: error, warn, info, debug\n");
    ui_printf(UI_OUT, "  --log-module <modules>       Comma-separated module filter (e.g. tool,goap,http)\n");
    ui_printf(UI_OUT, "  --log-http-body              Enable raw HTTP body logging (CURLOPT_VERBOSE)\n");
    ui_printf(UI_OUT, "  --no-stream                  Disable response streaming\n");
    ui_printf(UI_OUT, "  --json                       Enable JSON output mode\n");
    ui_printf(UI_OUT, "  --model <name>               Select model (e.g. gpt-4o)\n");
    ui_printf(UI_OUT, "  --context-window <n>         Override context window size (tokens)\n");
    ui_printf(UI_OUT, "  --mode <name>                Start in a mode: default, plan, explore, debug, review\n");
    ui_printf(UI_OUT, "  --home <path>                Override home directory (default: ~/.local/scaffold)\n");
    ui_printf(UI_OUT, "  -p, --prompt <text>          Use custom system prompt (skips default, skills, AGENTS.md)\n");
    ui_printf(UI_OUT, "  --system-prompt-file <path>  Load system prompt from file (read then deleted)\n");
    ui_printf(UI_OUT, "  --login                      Log in to OpenAI via OAuth (ChatGPT subscription)\n");
    ui_printf(UI_OUT, "  --logout                     Log out of OpenAI OAuth session\n");
    ui_printf(UI_OUT, "  --check-update               Check for updates and exit\n");
    ui_printf(UI_OUT, "  --update                     Download and apply the latest update, then exit\n");
    ui_printf(UI_OUT, "  --check-plugin-updates       Check for plugin updates and exit\n");
    ui_printf(UI_OUT, "  --update-plugins             Download and install all available plugin updates, then exit\n");
    ui_printf(UI_OUT, "\n");
    ui_printf(UI_OUT, "Arguments:\n");
    ui_printf(UI_OUT, "  MESSAGE           Process a single message and exit\n");
    ui_printf(UI_OUT, "                    If omitted, enters interactive mode\n");
    ui_printf(UI_OUT, "\n");
    ui_printf(UI_OUT, "Interactive Mode Commands:\n");
    for (size_t i = 0; i < SLASH_COMMAND_COUNT; i++) {
        ui_printf(UI_OUT, "  /%-12s  %s\n",
               SLASH_COMMAND_TABLE[i].name, SLASH_COMMAND_TABLE[i].description);
    }
    ui_printf(UI_OUT, "  quit, exit    Exit the program\n");
    ui_printf(UI_OUT, "  Ctrl+D        End session\n");
}

static int handle_check_update(void) {
    updater_release_t release;
    updater_status_t status = updater_check(&release);

    switch (status) {
    case UPDATE_AVAILABLE:
        ui_printf(UI_OUT, "Update available: %s (current: %s)\n", release.tag, SCAFFOLD_VERSION);
        if (release.body[0] != '\0') {
            ui_printf(UI_OUT, "\n%s\n", release.body);
        }
        ui_printf(UI_OUT, "\nRun: scaffold --update\n");
        return EXIT_SUCCESS;
    case UP_TO_DATE:
        ui_printf(UI_OUT, "scaffold %s is up to date.\n", SCAFFOLD_VERSION);
        return EXIT_SUCCESS;
    case CHECK_FAILED:
        ui_printf(UI_ERR, "Failed to check for updates.\n");
        return EXIT_FAILURE;
    }
    return EXIT_FAILURE;
}

static int handle_update(void) {
    ui_printf(UI_OUT, "Checking for updates...\n");

    updater_release_t release;
    updater_status_t status = updater_check(&release);

    if (status == UP_TO_DATE) {
        ui_printf(UI_OUT, "scaffold %s is already up to date.\n", SCAFFOLD_VERSION);
        return EXIT_SUCCESS;
    }
    if (status == CHECK_FAILED) {
        ui_printf(UI_ERR, "Failed to check for updates.\n");
        return EXIT_FAILURE;
    }

    ui_printf(UI_OUT, "Downloading %s...\n", release.tag);

    char *tmp_path = app_home_path("scaffold.update.tmp");
    if (tmp_path == NULL) {
        ui_printf(UI_ERR, "Error: Could not resolve download path.\n");
        return EXIT_FAILURE;
    }

    if (updater_download(&release, tmp_path) != 0) {
        ui_printf(UI_ERR, "Error: Download failed.\n");
        free(tmp_path);
        return EXIT_FAILURE;
    }

    char *exe_path = get_executable_path();
    if (exe_path == NULL) {
        ui_printf(UI_ERR, "Error: Could not determine executable path.\n");
        unlink(tmp_path);
        free(tmp_path);
        return EXIT_FAILURE;
    }

    ui_printf(UI_OUT, "Applying update to %s...\n", exe_path);

    if (updater_apply(tmp_path, exe_path) != 0) {
        ui_printf(UI_ERR, "Error: Could not replace binary. Try: sudo scaffold --update\n");
        unlink(tmp_path);
        free(tmp_path);
        free(exe_path);
        return EXIT_FAILURE;
    }

    ui_printf(UI_OUT, "Updated to %s successfully.\n", release.tag);
    free(tmp_path);
    free(exe_path);
    return EXIT_SUCCESS;
}

int main(int argc, char *argv[]) {
    int check_update_flag = 0;
    int update_flag = 0;
    int check_plugin_updates_flag = 0;
    int update_plugins_flag = 0;
    int login_flag = 0;
    int logout_flag = 0;
    const char *home_dir_override = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            print_version();
            return EXIT_SUCCESS;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help(argv[0]);
            return EXIT_SUCCESS;
        }
        if (strcmp(argv[i], "--check-update") == 0) {
            check_update_flag = 1;
        }
        if (strcmp(argv[i], "--update") == 0) {
            update_flag = 1;
        }
        if (strcmp(argv[i], "--check-plugin-updates") == 0) {
            check_plugin_updates_flag = 1;
        }
        if (strcmp(argv[i], "--update-plugins") == 0) {
            update_plugins_flag = 1;
        }
        if (strcmp(argv[i], "--login") == 0) {
            login_flag = 1;
        }
        if (strcmp(argv[i], "--logout") == 0) {
            logout_flag = 1;
        }
        if (strcmp(argv[i], "--home") == 0 && i + 1 < argc) {
            home_dir_override = argv[i + 1];
        }
    }

    if (login_flag || logout_flag) {
        app_home_set_app_name("scaffold");
        app_home_init(home_dir_override);
        app_home_ensure_exists();
        char *db = app_home_path("oauth2.db");
        int rc;
        if (logout_flag) {
            rc = openai_logout(db);
        } else {
            rc = openai_login(db);
            if (rc == 0) {
                config_init();
                config_set("api_url", "https://chatgpt.com/backend-api/codex/responses");
                char *cfg_path = app_home_path("config.json");
                if (cfg_path) {
                    config_save_to_file(cfg_path);
                    free(cfg_path);
                }
                config_cleanup();
                ui_printf(UI_OUT, "API URL set to Codex endpoint.\n");
            }
        }
        free(db);
        app_home_cleanup();
        return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (check_update_flag || update_flag) {
        app_home_set_app_name("scaffold");
        app_home_init(home_dir_override);
        app_home_ensure_exists();
        if (update_flag) {
            int rc = handle_update();
            app_home_cleanup();
            return rc;
        }
        int rc = handle_check_update();
        app_home_cleanup();
        return rc;
    }

    if (check_plugin_updates_flag || update_plugins_flag) {
        app_home_set_app_name("scaffold");
        app_home_init(home_dir_override);
        app_home_ensure_exists();

        PluginManager mgr;
        plugin_manager_init(&mgr);
        int discovered = plugin_manager_discover(&mgr);
        if (discovered <= 0) {
            ui_printf(UI_OUT, "No plugins installed.\n");
            app_home_cleanup();
            return EXIT_SUCCESS;
        }

        /* Start all plugins to get manifest versions */
        plugin_manager_start_all(&mgr, NULL);

        plugin_version_info_t *pvi = calloc(mgr.count, sizeof(plugin_version_info_t));
        int *pvi_index = calloc(mgr.count, sizeof(int));
        if (!pvi || !pvi_index) {
            plugin_manager_shutdown_all(&mgr);
            app_home_cleanup();
            free(pvi);
            free(pvi_index);
            return EXIT_FAILURE;
        }

        int active_count = collect_plugin_versions(&mgr, pvi, pvi_index);
        if (active_count == 0) {
            ui_printf(UI_OUT, "No active plugins found.\n");
            plugin_manager_shutdown_all(&mgr);
            free(pvi);
            free(pvi_index);
            app_home_cleanup();
            return EXIT_SUCCESS;
        }

        updater_release_t *uresults = calloc(active_count, sizeof(updater_release_t));
        updater_status_t *ustatuses = calloc(active_count, sizeof(updater_status_t));
        if (!uresults || !ustatuses) {
            plugin_manager_shutdown_all(&mgr);
            free(pvi);
            free(pvi_index);
            free(uresults);
            free(ustatuses);
            app_home_cleanup();
            return EXIT_FAILURE;
        }

        ui_printf(UI_OUT, "Checking for plugin updates...\n");
        updater_check_plugins(pvi, active_count, uresults, ustatuses);

        int updates_found = 0;
        for (int i = 0; i < active_count; i++) {
            if (ustatuses[i] == UPDATE_AVAILABLE) {
                updates_found++;
                if (check_plugin_updates_flag) {
                    ui_printf(UI_OUT, "  %s: %s available (current: %s)\n",
                           pvi[i].name, uresults[i].tag, pvi[i].version);
                }
            } else if (check_plugin_updates_flag && ustatuses[i] == UP_TO_DATE) {
                ui_printf(UI_OUT, "  %s: up to date (%s)\n", pvi[i].name, pvi[i].version);
            }
        }

        if (update_plugins_flag && updates_found > 0) {
            char *plugins_dir = plugin_manager_get_plugins_dir();
            for (int i = 0; i < active_count; i++) {
                if (ustatuses[i] != UPDATE_AVAILABLE) continue;

                char tmp_path[1024];
                snprintf(tmp_path, sizeof(tmp_path), "%s/%s.update.tmp",
                         plugins_dir, pvi[i].name);

                ui_printf(UI_OUT, "Downloading %s %s...\n", pvi[i].name, uresults[i].tag);
                if (updater_download(&uresults[i], tmp_path) != 0) {
                    ui_printf(UI_ERR, "Error: Failed to download %s\n", pvi[i].name);
                    continue;
                }

                /* Shut down the plugin before replacing its binary */
                plugin_manager_shutdown_one(&mgr, pvi_index[i]);

                char plugin_path[1024];
                snprintf(plugin_path, sizeof(plugin_path), "%s/%s",
                         plugins_dir, pvi[i].name);

                if (updater_apply(tmp_path, plugin_path) != 0) {
                    ui_printf(UI_ERR, "Error: Failed to apply update for %s\n",
                            pvi[i].name);
                    unlink(tmp_path);
                    continue;
                }

                ui_printf(UI_OUT, "Updated %s to %s\n", pvi[i].name, uresults[i].tag);
            }
            free(plugins_dir);
        } else if (update_plugins_flag) {
            ui_printf(UI_OUT, "All plugins are up to date.\n");
        } else if (!updates_found) {
            ui_printf(UI_OUT, "All plugins are up to date.\n");
        }

        plugin_manager_shutdown_all(&mgr);
        free(pvi);
        free(pvi_index);
        free(uresults);
        free(ustatuses);
        app_home_cleanup();
        return EXIT_SUCCESS;
    }

    AgentConfig config = agent_config_default();
    config.app_name = "scaffold";

    const char *log_level_str = NULL;
    const char *log_module_str = NULL;

    int message_arg_index = -1;
    char *stdin_message = NULL;
    int subagent_mode = 0;
    char *subagent_task = NULL;
    char *subagent_context = NULL;
    int worker_mode = 0;
    char *worker_queue = NULL;
    int supervisor_mode = 0;
    char *supervisor_goal_id = NULL;
    char *model_override = NULL;
    PromptMode prompt_mode = PROMPT_MODE_DEFAULT;
    int context_window_override = 0;
    char *system_prompt_override = NULL;
    char *system_prompt_file = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--debug") == 0) {
            config.debug = true;
        } else if (strcmp(argv[i], "--log") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --log requires a value\n");
                return 2;
            }
            log_level_str = argv[++i];
        } else if (strcmp(argv[i], "--log-module") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --log-module requires a value\n");
                return 2;
            }
            log_module_str = argv[++i];
        } else if (strcmp(argv[i], "--log-http-body") == 0) {
            config.log_http_body = true;
        } else if (strcmp(argv[i], "--no-stream") == 0) {
            config.no_stream = true;
        } else if (strcmp(argv[i], "--json") == 0) {
            config.json_mode = true;
        } else if (strcmp(argv[i], "--no-auto-messages") == 0) {
            config.no_auto_messages = true;
        } else if (strcmp(argv[i], "--message-poll-interval") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --message-poll-interval requires a value\n");
                return 2;
            }
            config.message_poll_interval_ms = atoi(argv[++i]);
            if (config.message_poll_interval_ms < 100) {
                config.message_poll_interval_ms = 100;
            }
        } else if (strcmp(argv[i], "--home") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --home requires a value\n");
                return 2;
            }
            config.home_dir = argv[++i];
        } else if (strcmp(argv[i], "--subagent") == 0) {
            subagent_mode = 1;
        } else if (strcmp(argv[i], "--task") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --task requires a value\n");
                return 2;
            }
            subagent_task = argv[++i];
        } else if (strcmp(argv[i], "--context") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --context requires a value\n");
                return 2;
            }
            subagent_context = argv[++i];
        } else if (strcmp(argv[i], "--model") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --model requires a value\n");
                return 2;
            }
            model_override = argv[++i];
        } else if (strcmp(argv[i], "--mode") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --mode requires a value\n");
                return 2;
            }
            if (prompt_mode_from_name(argv[++i], &prompt_mode) != 0) {
                ui_printf(UI_ERR, "Error: unknown mode '%s'. Modes: default, plan, explore, debug, review\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--context-window") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --context-window requires a value\n");
                return 2;
            }
            context_window_override = atoi(argv[++i]);
            if (context_window_override <= 0) {
                ui_printf(UI_ERR, "Error: --context-window requires a positive integer\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--worker") == 0) {
            worker_mode = 1;
        } else if (strcmp(argv[i], "--queue") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --queue requires a value\n");
                return 2;
            }
            worker_queue = argv[++i];
        } else if (strcmp(argv[i], "--supervisor") == 0) {
            supervisor_mode = 1;
        } else if (strcmp(argv[i], "--goal") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --goal requires a value\n");
                return 2;
            }
            supervisor_goal_id = argv[++i];
        } else if (strcmp(argv[i], "--phase") == 0) {
            /* Accepted and ignored: older orchestrators/scripts may still
             * pass --phase plan|execute, but the supervisor no longer has a
             * separate plan phase. */
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --phase requires a value\n");
                return 2;
            }
            LOG_DEBUG("Ignoring --phase %s (supervisor no longer has separate phases)", argv[i + 1]);
            i++;
        } else if (strcmp(argv[i], "--prompt") == 0 || strcmp(argv[i], "-p") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: %s requires a value\n", argv[i]);
                return 2;
            }
            system_prompt_override = argv[++i];
        } else if (strcmp(argv[i], "--system-prompt-file") == 0) {
            if (i + 1 >= argc) {
                ui_printf(UI_ERR, "Error: --system-prompt-file requires a value\n");
                return 2;
            }
            system_prompt_file = argv[++i];
        } else if (message_arg_index == -1 && argv[i][0] != '-') {
            message_arg_index = i;
        } else if (argv[i][0] == '-') {
            ui_printf(UI_ERR, "Error: unknown option '%s'. Try --help.\n", argv[i]);
            return 2;
        }
    }

    if (supervisor_mode) {
        if (supervisor_goal_id == NULL) {
            ui_printf(UI_ERR, "Error: --supervisor requires --goal argument\n");
            return EXIT_FAILURE;
        }
        config.mode = AGENT_MODE_SUPERVISOR;
        config.supervisor_goal_id = supervisor_goal_id;
    } else if (worker_mode) {
        if (worker_queue == NULL) {
            ui_printf(UI_ERR, "Error: --worker requires --queue argument\n");
            return EXIT_FAILURE;
        }
        config.mode = AGENT_MODE_WORKER;
        config.worker_queue_name = worker_queue;
    } else if (subagent_mode) {
        if (subagent_task == NULL) {
            ui_printf(UI_ERR, "Error: --subagent requires --task argument\n");
            return EXIT_FAILURE;
        }
        config.mode = AGENT_MODE_BACKGROUND;
        config.subagent_task = subagent_task;
        config.subagent_context = subagent_context;
    } else if (!isatty(STDIN_FILENO)) {
        /* Piped/redirected stdin: read it all and run single-shot */
        int truncated = 0;
        char *stdin_text = stdin_read_all(stdin, 8 * 1024 * 1024, &truncated);
        if (truncated) {
            ui_printf(UI_ERR, "Error: stdin exceeds 8 MiB limit\n");
            free(stdin_text);
            return 2;
        }
        if (stdin_text == NULL) {
            ui_printf(UI_ERR, "Error: failed to read stdin\n");
            return 1;
        }
        if (stdin_text[0] == '\0') {
            if (message_arg_index == -1) {
                ui_printf(UI_ERR, "Error: no input on stdin\n");
                free(stdin_text);
                return 2;
            }
            /* Empty stdin but arg given: use arg only */
            free(stdin_text);
            config.mode = AGENT_MODE_SINGLE_SHOT;
            config.initial_message = argv[message_arg_index];
        } else if (message_arg_index != -1) {
            /* Merge: arg + "\n\n" + stdin */
            const char *arg = argv[message_arg_index];
            size_t arg_len = strlen(arg);
            size_t stdin_len = strlen(stdin_text);
            char *merged = malloc(arg_len + 2 + stdin_len + 1);
            if (merged == NULL) {
                ui_printf(UI_ERR, "Error: out of memory\n");
                free(stdin_text);
                return EXIT_FAILURE;
            }
            memcpy(merged, arg, arg_len);
            merged[arg_len] = '\n';
            merged[arg_len + 1] = '\n';
            memcpy(merged + arg_len + 2, stdin_text, stdin_len + 1);
            free(stdin_text);
            stdin_message = merged;
            config.mode = AGENT_MODE_SINGLE_SHOT;
            config.initial_message = stdin_message;
        } else {
            /* Only stdin, no arg */
            stdin_message = stdin_text;
            config.mode = AGENT_MODE_SINGLE_SHOT;
            config.initial_message = stdin_message;
        }
    } else if (message_arg_index != -1) {
        config.mode = AGENT_MODE_SINGLE_SHOT;
        config.initial_message = argv[message_arg_index];
    } else {
        config.mode = AGENT_MODE_INTERACTIVE;
    }

    config.model_override = model_override;
    config.prompt_mode = prompt_mode;
    config.context_window_override = context_window_override;
    config.system_prompt_override = system_prompt_override;

    if (log_level_str != NULL) {
        int lvl = log_parse_level(log_level_str);
        if (lvl < 0) {
            ui_printf(UI_ERR, "Error: Invalid log level '%s' (use error/warn/info/debug)\n",
                    log_level_str);
            return EXIT_FAILURE;
        }
        config.log_level = lvl;
    }
    if (log_module_str != NULL) {
        uint32_t mods = log_parse_modules(log_module_str);
        if (mods == 0) {
            ui_printf(UI_ERR, "Error: No valid modules in '%s'\n", log_module_str);
            return EXIT_FAILURE;
        }
        config.log_modules = mods;
    }

    char *loaded_system_prompt = NULL;
    if (system_prompt_file != NULL) {
        FILE *fp = fopen(system_prompt_file, "r");
        if (fp == NULL) {
            ui_printf(UI_ERR, "Error: Cannot open system prompt file: %s\n",
                    system_prompt_file);
            return EXIT_FAILURE;
        }
        fseek(fp, 0, SEEK_END);
        long fsize = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (fsize > 0) {
            loaded_system_prompt = malloc(fsize + 1);
            if (loaded_system_prompt != NULL) {
                size_t nread = fread(loaded_system_prompt, 1, fsize, fp);
                loaded_system_prompt[nread] = '\0';
                config.worker_system_prompt = loaded_system_prompt;
            }
        }
        fclose(fp);
        unlink(system_prompt_file);
    }

    if (python_extension_register() != 0) {
        ui_printf(UI_ERR, "Warning: Failed to register Python extension\n");
    }

    Agent agent;
    if (agent_init(&agent, &config) != 0) {
        ui_printf(UI_ERR, "Error: Failed to initialize scaffold agent\n");
        return EXIT_FAILURE;
    }

    if (agent_load_config(&agent) != 0) {
        ui_printf(UI_ERR, "Error: Failed to load scaffold configuration\n");
        agent_cleanup(&agent);
        return EXIT_FAILURE;
    }

    if (config.mode == AGENT_MODE_INTERACTIVE &&
        config_get_bool("check_updates", true)) {
        updater_release_t release;
        if (updater_check(&release) == UPDATE_AVAILABLE) {
            ui_printf(UI_ERR, "Update available: %s (current: %s). Run: scaffold --update\n",
                    release.tag, SCAFFOLD_VERSION);
        }

        /* Check plugin updates (batched — single API call) */
        PluginManager *mgr = &agent.session.plugin_manager;
        if (mgr->count > 0) {
            plugin_version_info_t *pvi = calloc(mgr->count, sizeof(plugin_version_info_t));
            if (pvi) {
                int active_count = collect_plugin_versions(mgr, pvi, NULL);
                if (active_count > 0) {
                    updater_release_t *presults = calloc(active_count, sizeof(updater_release_t));
                    updater_status_t *pstatuses = calloc(active_count, sizeof(updater_status_t));
                    if (presults && pstatuses) {
                        updater_check_plugins(pvi, active_count, presults, pstatuses);
                        for (int i = 0; i < active_count; i++) {
                            if (pstatuses[i] == UPDATE_AVAILABLE) {
                                ui_printf(UI_ERR, "Plugin update: %s %s (current: %s). "
                                        "Run: scaffold --update-plugins\n",
                                        pvi[i].name, presults[i].tag, pvi[i].version);
                            } else if (pstatuses[i] == CHECK_FAILED) {
                                ui_printf(UI_ERR, "Warning: Failed to check updates for plugin %s\n",
                                        pvi[i].name);
                            }
                        }
                    }
                    free(presults);
                    free(pstatuses);
                }
                free(pvi);
            }
        }
    }

    /* Capture git HEAD before the agent runs (single-shot only). */
    char cr_repo_root[PATH_MAX] = {0};
    char cr_head_before[64] = {0};
    bool cr_enabled = false;

    if (config.mode == AGENT_MODE_SINGLE_SHOT) {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) != NULL &&
            project_scope_git_root(cwd, cr_repo_root, sizeof(cr_repo_root)) == 0) {
            char out[64] = {0};
            char *args[] = {
                "git", "-C", cr_repo_root, "rev-parse", "HEAD", NULL
            };
            if (process_spawn_capture(args, out, sizeof(out)) > 0) {
                size_t hlen = strlen(out);
                if (hlen > 0 && out[hlen - 1] == '\n') out[--hlen] = '\0';
                if (out[0] != '\0') {
                    snprintf(cr_head_before, sizeof(cr_head_before), "%s", out);
                    cr_enabled = true;
                }
            }
        }
    }

    int result = agent_run(&agent);

    /* Emit change report after a single-shot run. */
    if (cr_enabled) {
        if (config.json_mode) {
            change_report_t *cr = change_report_collect(cr_repo_root, cr_head_before);
            if (cr) {
                json_output_change_report(cr);
                change_report_free(cr);
            }
        } else {
            char *text = change_report_build(cr_repo_root, cr_head_before);
            if (text) {
                ui_printf(UI_ERR, "%s\n", text);
                free(text);
            }
        }
    }

    agent_cleanup(&agent);
    openai_auth_cleanup();
    free(loaded_system_prompt);
    free(stdin_message);

    /* A single-shot run that waited for its goals (lib/agent/oneshot_wait.c)
     * can return 130 for an interrupted wait; propagate that distinct code
     * instead of collapsing every non-zero result to EXIT_FAILURE. */
    if (result == 130) {
        return 130;
    }
    return (result == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
