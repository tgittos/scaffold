#ifndef SLASH_COMMANDS_H
#define SLASH_COMMANDS_H

#include <stddef.h>
#include <stdbool.h>
#include "../plugin/plugin_manager.h"

/** Returned by slash_command_dispatch when the command is not found. */
#define SLASH_NOT_FOUND (-2)

typedef struct AgentSession AgentSession;

typedef int (*SlashCommandHandler)(const char *args, AgentSession *session);

/**
 * Public slash command descriptor (name + description only).
 * Used by print_help to list available commands without coupling to handlers.
 */
typedef struct {
    const char *name;
    const char *description;
    bool turn; /* runs on the executor as an unsaved turn */
} SlashCommandInfo;

/** Capacity of the command registry. */
#define MAX_SLASH_COMMANDS 256

/** Read-only table of built-in slash commands, populated at compile time. */
extern const SlashCommandInfo SLASH_COMMAND_TABLE[];
extern const size_t SLASH_COMMAND_COUNT;

/** Refuses, with a printed warning and -1, a name already registered or a
 * full table. handler is NULL for a plugin entry, which dispatch routes to
 * its plugin. */
int slash_command_register(const char *name, const char *description,
                           SlashCommandHandler handler);
int slash_command_dispatch(const char *line, AgentSession *session);

/** Register a command that runs on the executor as an unsaved turn, so its
 * output streams like a reply and Ctrl-C cancels it. */
int slash_command_register_turn(const char *name, const char *description,
                                SlashCommandHandler handler);

/** 1 when line names a command registered with slash_command_register_turn. */
int slash_command_is_turn(const char *line);

/** 1 when line names a command a plugin declared. */
int slash_command_is_plugin(const char *line);

/** async_turn_fn for a turn command: arg is the command line (a char *). */
int slash_command_run_turn(AgentSession *session, void *line);
void slash_commands_init(AgentSession *session);

/** 1 when command `command` of started plugin `plugin` is refused because a
 * built-in, an earlier started plugin, or an earlier command of the same
 * plugin already holds its name. */
int slash_command_plugin_shadowed(const PluginManager *mgr, int plugin, int command);
void slash_commands_cleanup(void);

/** Fills out with up to max registered commands (borrowed pointers) and
 * returns the total registered count. */
int slash_commands_get_infos(SlashCommandInfo *out, int max);

/** Takes the submit text stored by the last plugin turn command. Returns it
 * (caller frees) when event is ASYNC_EVENT_COMPLETE; otherwise discards it
 * and returns NULL. */
char *slash_command_take_submit(int event);

/**
 * Returns true when a REPL input line should be forwarded to the LLM.
 * Lines starting with '/' are slash commands and are never forwarded.
 */
bool repl_should_forward_to_llm(const char *line);

#endif /* SLASH_COMMANDS_H */
