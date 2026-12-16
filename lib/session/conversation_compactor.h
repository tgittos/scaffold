#ifndef CONVERSATION_COMPACTOR_H
#define CONVERSATION_COMPACTOR_H

#include "conversation_tracker.h"
#include "session_manager.h"

#define COMPACT_ERROR -1
#define COMPACT_SUCCESS_NO_WORK 0
#define COMPACT_SUCCESS_TRIMMED 1

typedef struct {
    int preserve_recent_messages;
    int background_threshold;  // Token count that triggers background trimming
    int summarize;             // compact_conversation(): summarize trimmed messages first
} CompactionConfig;

typedef struct {
    int messages_trimmed;
    int messages_after_trimming;
    int tokens_saved;
    int summarized;  // 1 when the trimmed messages were merged into the rolling summary
} CompactionResult;

void compaction_config_init(CompactionConfig* config);
int should_background_compact(const ConversationHistory* conversation,
                             const CompactionConfig* config,
                             int current_token_count);
int background_compact_conversation(SessionData* session,
                                   const CompactionConfig* config,
                                   CompactionResult* result);
int compact_conversation(SessionData* session,
                        const CompactionConfig* config,
                        int target_token_count,
                        CompactionResult* result);
/* Summarize every message older than config->preserve_recent_messages into the
 * rolling summary and drop them. They are dropped even when the summary fails
 * (result->summarized stays 0). The kept set never starts with a tool result. */
int compact_conversation_to_recent(SessionData* session,
                                   const CompactionConfig* config,
                                   CompactionResult* result);
void cleanup_compaction_result(CompactionResult* result);

#endif // CONVERSATION_COMPACTOR_H