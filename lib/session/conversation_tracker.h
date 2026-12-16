#ifndef CONVERSATION_TRACKER_H
#define CONVERSATION_TRACKER_H

#include <stdint.h>
#include <time.h>
#include "../util/darray.h"

typedef struct Services Services;

typedef struct ConversationMessage {
    char *role;         // "user", "assistant", or "tool"
    char *content;
    char *tool_call_id; // nullable, only set for "tool" role
    char *tool_name;    // nullable, only set for "tool" role
    int has_tool_calls; // 1 if assistant message contains serialized tool_calls
} ConversationMessage;

DARRAY_DECLARE(ConversationHistory, ConversationMessage)

void conversation_tracker_set_services(Services* services);

/* History index for the project containing the working directory when
 * conversation_tracker_set_services() was called. */
const char* conversation_tracker_index_name(void);

/* Session id recorded on every conversation message written after this call;
 * NULL clears it. */
void conversation_tracker_set_session_id(const char* session_id);

/* When off, load_conversation_history() returns an empty history and appended
 * messages are kept in memory only. On by default. */
void conversation_tracker_set_persistent(int persistent);

/* NULL when no session id is set. */
const char* conversation_tracker_session_id(void);

/* Ids in conversation_tracker_index_name(); -1 when absent. */
typedef struct {
    int64_t user_message_id;
    int64_t assistant_message_id;
} ConversationTurnRefs;

/* The stored user message that opened the current turn and the most recent
 * assistant message stored since. */
ConversationTurnRefs conversation_tracker_current_turn_refs(void);

int load_conversation_history(ConversationHistory *history);
int append_conversation_message(ConversationHistory *history, const char *role, const char *content);
int append_tool_message(ConversationHistory *history, const char *content, const char *tool_call_id, const char *tool_name);
void cleanup_conversation_history(ConversationHistory *history);
void init_conversation_history(ConversationHistory *history);

// days_back=0 means all history
int load_extended_conversation_history(ConversationHistory *history, int days_back, size_t max_messages);

// Caller owns returned history and must free with cleanup_conversation_history + free
ConversationHistory* search_conversation_history(const char *query, size_t max_results);

/**
 * Return the timestamp of the most recent conversation message stored in the
 * document store, or 0 if the store is unavailable or empty.
 */
time_t conversation_tracker_last_message_time(void);

#endif // CONVERSATION_TRACKER_H
