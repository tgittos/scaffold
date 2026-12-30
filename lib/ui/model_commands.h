#ifndef MODEL_COMMANDS_H
#define MODEL_COMMANDS_H

typedef struct AgentSession AgentSession;

/**
 * Process a /model command.
 *
 * Handles:
 *   /model           -- pick from the model_configs list, or show the
 *                       current model and the list when there is no
 *                       terminal sink
 *   /model list      -- list model_configs, marking the active entry
 *   /model <name>    -- apply a model_configs entry by name, or a raw
 *                       model ID keeping the current API URL
 *
 * @param args  Everything after "/model " (may be empty string)
 * @param session  The current agent session
 * @return 0 if command was handled, -1 on error
 */
int process_model_command(const char *args, AgentSession *session);

#endif /* MODEL_COMMANDS_H */
