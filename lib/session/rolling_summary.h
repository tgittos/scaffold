#ifndef ROLLING_SUMMARY_H
#define ROLLING_SUMMARY_H

#include "conversation_tracker.h"


// Compaction thresholds as fractions of context window
#define COMPACTION_TRIGGER_THRESHOLD 0.75f   // Trigger when context reaches 75%
#define COMPACTION_TARGET_THRESHOLD 0.35f    // Trim down to 35% of context
#define CONTEXT_FULL_THRESHOLD 0.92f         // Context nearly full (above compaction trigger)

typedef struct {
    char* summary_text;
    int estimated_tokens;
    int messages_summarized;
    char* files_read;       // newline-separated, deduplicated; NULL when empty
    char* files_modified;   // newline-separated, deduplicated; NULL when empty
} RollingSummary;

void rolling_summary_init(RollingSummary* summary);
void rolling_summary_cleanup(RollingSummary* summary);

/* Add the paths that tool calls in messages read (read_file, search_files) or
 * modified (write_file, apply_patch) to the summary's cumulative lists. */
void rolling_summary_track_files(RollingSummary* summary,
                                 const ConversationMessage* messages,
                                 int message_count);

/* Summary text followed by "Files read:"/"Files modified:" lines, or NULL
 * when there is nothing to show. Caller frees. */
char* rolling_summary_render(const RollingSummary* summary);

struct SessionConfig;

/* Summarize messages (merging existing_summary, which may be NULL) with one
 * streamed request to config's provider and model. The response budget is
 * config->max_tokens when set, otherwise what the window leaves after the
 * summary prompt. Fails when the reply has no text, such as a reasoning model
 * that spent the budget thinking. On success *out_summary is newly allocated.
 * Returns 0 on success, -1 on failure. */
int generate_rolling_summary(const struct SessionConfig* config,
                             const ConversationMessage* messages,
                             int message_count,
                             const char* existing_summary,
                             char** out_summary);

#endif // ROLLING_SUMMARY_H
