#define LOG_MODULE     LOG_MOD_CONTEXT
#define LOG_MODULE_STR "context"
#include "../util/log.h"
#include "conversation_tracker.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cJSON.h>
#include <time.h>
#include "../db/document_store.h"
#include "../db/vector_db_service.h"
#include "../services/services.h"
#include "../util/project_scope.h"

#define CONVERSATION_INDEX_UNSCOPED "conversations_unscoped"

static Services* g_services = NULL;
static char g_conversation_index[PROJECT_SCOPE_NAME_MAX] = CONVERSATION_INDEX_UNSCOPED;
static char* g_session_id = NULL;
static int g_persistent = 1;
static ConversationTurnRefs g_turn_refs = {-1, -1};

void conversation_tracker_set_services(Services* services) {
    g_services = services;
    g_turn_refs = (ConversationTurnRefs){-1, -1};
    if (project_scope_index_name("conversations", g_conversation_index,
                                 sizeof(g_conversation_index)) != 0) {
        snprintf(g_conversation_index, sizeof(g_conversation_index), "%s",
                 CONVERSATION_INDEX_UNSCOPED);
    }
}

const char* conversation_tracker_index_name(void) {
    return g_conversation_index;
}

void conversation_tracker_set_session_id(const char* session_id) {
    free(g_session_id);
    g_session_id = session_id != NULL ? strdup(session_id) : NULL;
}

void conversation_tracker_set_persistent(int persistent) {
    g_persistent = persistent;
}

const char* conversation_tracker_session_id(void) {
    return g_session_id;
}

ConversationTurnRefs conversation_tracker_current_turn_refs(void) {
    return g_turn_refs;
}

#define CONVERSATION_INDEX g_conversation_index

/* Index dimension follows the configured embedding model (probed on
 * first use); falls back to the default when the feature is disabled. */
static size_t conversation_index_dimension(void) {
    return embeddings_service_get_dimension(services_get_embeddings(g_services));
}

DARRAY_DEFINE(ConversationHistory, ConversationMessage)

static int compare_results_by_timestamp(const void* a, const void* b) {
    const document_result_t* res_a = (const document_result_t*)a;
    const document_result_t* res_b = (const document_result_t*)b;

    if (res_a->document == NULL && res_b->document == NULL) return 0;
    if (res_a->document == NULL) return 1;
    if (res_b->document == NULL) return -1;

    if (res_a->document->timestamp < res_b->document->timestamp) return -1;
    if (res_a->document->timestamp > res_b->document->timestamp) return 1;
    /* Stable tiebreaker: insertion order (id) preserves message sequence
     * when multiple messages share the same second-resolution timestamp. */
    if (res_a->document->id < res_b->document->id) return -1;
    if (res_a->document->id > res_b->document->id) return 1;
    return 0;
}

typedef struct {
    ConversationMessage* data;
    size_t count;
    size_t capacity;
    time_t start_time;
    time_t end_time;
} ConversationTurn;

static void ConversationTurn_init(ConversationTurn* turn) {
    turn->data = NULL;
    turn->count = 0;
    turn->capacity = 0;
    turn->start_time = 0;
    turn->end_time = 0;
}

static int ConversationTurn_grow(ConversationTurn* turn) {
    size_t new_capacity = (turn->capacity == 0) ? 4 : turn->capacity * 2;
    ConversationMessage* new_data = realloc(turn->data, new_capacity * sizeof(ConversationMessage));
    if (!new_data) return -1;
    turn->data = new_data;
    turn->capacity = new_capacity;
    return 0;
}

static int ConversationTurn_push(ConversationTurn* turn, ConversationMessage msg) {
    if (turn->count >= turn->capacity) {
        if (ConversationTurn_grow(turn) != 0) return -1;
    }
    turn->data[turn->count++] = msg;
    return 0;
}

static void ConversationTurn_destroy(ConversationTurn* turn) {
    for (size_t i = 0; i < turn->count; i++) {
        free(turn->data[i].role);
        free(turn->data[i].content);
        free(turn->data[i].tool_call_id);
        free(turn->data[i].tool_name);
    }
    free(turn->data);
    turn->data = NULL;
    turn->count = 0;
    turn->capacity = 0;
}

// Loads whole conversation turns (user + assistant + tool messages) to avoid
// splitting a tool call sequence across the boundary, which would confuse the LLM.
static int load_complete_conversation_turns(ConversationHistory* history, time_t start_time, time_t end_time, size_t max_turns) {
    document_store_t* store = services_get_document_store(g_services);
    if (!store) return -1;

    // Fetch every message in the window (limit=0) so turns are grouped before truncating;
    // the store returns newest first, so restore chronological order below.
    document_search_results_t* results = document_store_search_by_time(
        store, CONVERSATION_INDEX, start_time, end_time, 0, NULL);

    if (!results || results->results.count == 0) {
        if (results) document_store_free_results(results);
        return 0;
    }

    qsort(results->results.data, results->results.count, sizeof(document_result_t), compare_results_by_timestamp);

    ConversationTurn* turns = NULL;
    size_t turns_count = 0;
    size_t turns_capacity = 0;
    ConversationTurn* current_turn = NULL;

    for (size_t i = 0; i < results->results.count; i++) {
        document_t* doc = results->results.data[i].document;
        if (!doc || !doc->content) continue;
        
        char *role = NULL;
        char *tool_call_id = NULL;
        char *tool_name = NULL;
        
        if (doc->metadata_json) {
            cJSON *metadata = cJSON_Parse(doc->metadata_json);
            if (metadata) {
                cJSON *role_item = cJSON_GetObjectItem(metadata, "role");
                cJSON *tool_call_id_item = cJSON_GetObjectItem(metadata, "tool_call_id");
                cJSON *tool_name_item = cJSON_GetObjectItem(metadata, "tool_name");

                if (cJSON_IsString(role_item)) {
                    role = strdup(cJSON_GetStringValue(role_item));
                    if (role == NULL) {
                        cJSON_Delete(metadata);
                        goto cleanup;
                    }
                }
                if (cJSON_IsString(tool_call_id_item)) {
                    tool_call_id = strdup(cJSON_GetStringValue(tool_call_id_item));
                    if (tool_call_id == NULL) {
                        free(role);
                        cJSON_Delete(metadata);
                        goto cleanup;
                    }
                }
                if (cJSON_IsString(tool_name_item)) {
                    tool_name = strdup(cJSON_GetStringValue(tool_name_item));
                    if (tool_name == NULL) {
                        free(role);
                        free(tool_call_id);
                        cJSON_Delete(metadata);
                        goto cleanup;
                    }
                }

                cJSON_Delete(metadata);
            }
        }

        if (!role && doc->source) {
            role = strdup(doc->source);
            if (role == NULL) {
                free(tool_call_id);
                free(tool_name);
                goto cleanup;
            }
        }
        if (!role) {
            free(tool_call_id);
            free(tool_name);
            continue;
        }

        // A new turn begins on each user message, or on an assistant message
        // when no turn is active (e.g., first message in the range).
        if (strcmp(role, "user") == 0 || (strcmp(role, "assistant") == 0 && current_turn == NULL)) {
            current_turn = NULL;
            if (turns_count >= turns_capacity) {
                turns_capacity = (turns_capacity == 0) ? 4 : turns_capacity * 2;
                ConversationTurn* new_turns = realloc(turns, turns_capacity * sizeof(ConversationTurn));
                if (!new_turns) {
                    free(role); free(tool_call_id); free(tool_name);
                    goto cleanup;
                }
                turns = new_turns;
            }

            current_turn = &turns[turns_count++];
            ConversationTurn_init(current_turn);
            current_turn->start_time = doc->timestamp;
            current_turn->end_time = doc->timestamp;
        }

        if (current_turn) {
            char *content_copy = strdup(doc->content);
            if (content_copy == NULL) {
                free(role);
                free(tool_call_id);
                free(tool_name);
                goto cleanup;
            }

            ConversationMessage msg = {
                .role = role,
                .content = content_copy,
                .tool_call_id = tool_call_id,
                .tool_name = tool_name
            };

            if (ConversationTurn_push(current_turn, msg) != 0) {
                free(role);
                free(content_copy);
                free(tool_call_id);
                free(tool_name);
                goto cleanup;
            }

            current_turn->end_time = doc->timestamp;
        } else {
            free(role);
            free(tool_call_id);
            free(tool_name);
        }
    }

    // A turn without a reply would be replayed as an open request.
    size_t answered = 0;
    for (size_t t = 0; t < turns_count; t++) {
        ConversationTurn* turn = &turns[t];
        if (turn->count > 0 && strcmp(turn->data[turn->count - 1].role, "assistant") == 0) {
            turns[answered++] = *turn;
        } else {
            ConversationTurn_destroy(turn);
        }
    }
    turns_count = answered;

    size_t turns_to_add =(max_turns > 0 && turns_count > max_turns) ? max_turns : turns_count;
    size_t start_turn = (turns_count > turns_to_add) ? turns_count - turns_to_add : 0;

    for (size_t t = start_turn; t < turns_count; t++) {
        ConversationTurn* turn = &turns[t];

        for (size_t m = 0; m < turn->count; m++) {
            if (ConversationHistory_push(history, turn->data[m]) != 0) {
                // Null out already-transferred messages to prevent double-free in cleanup
                for (size_t j = 0; j < m; j++) {
                    turn->data[j].role = NULL;
                    turn->data[j].content = NULL;
                    turn->data[j].tool_call_id = NULL;
                    turn->data[j].tool_name = NULL;
                }
                goto cleanup;
            }
        }
        // Ownership transferred -- null out pointers so ConversationTurn_destroy
        // won't free memory now owned by history
        for (size_t m = 0; m < turn->count; m++) {
            turn->data[m].role = NULL;
            turn->data[m].content = NULL;
            turn->data[m].tool_call_id = NULL;
            turn->data[m].tool_name = NULL;
        }
    }

cleanup:
    for (size_t t = 0; t < turns_count; t++) {
        ConversationTurn_destroy(&turns[t]);
    }
    free(turns);
    
    document_store_free_results(results);
    return 0;
}

void init_conversation_history(ConversationHistory *history) {
    if (history == NULL) {
        return;
    }

    ConversationHistory_init(history);
}

static int add_message_to_history(ConversationHistory *history, const char *role, const char *content, const char *tool_call_id, const char *tool_name) {
    if (history == NULL || role == NULL || content == NULL) {
        return -1;
    }

    char *role_copy = strdup(role);
    char *content_copy = strdup(content);
    char *tool_call_id_copy = NULL;
    char *tool_name_copy = NULL;

    if (role_copy == NULL || content_copy == NULL) {
        free(role_copy);
        free(content_copy);
        return -1;
    }

    if (tool_call_id != NULL) {
        tool_call_id_copy = strdup(tool_call_id);
        if (tool_call_id_copy == NULL) {
            free(role_copy);
            free(content_copy);
            return -1;
        }
    }

    if (tool_name != NULL) {
        tool_name_copy = strdup(tool_name);
        if (tool_name_copy == NULL) {
            free(role_copy);
            free(content_copy);
            free(tool_call_id_copy);
            return -1;
        }
    }

    ConversationMessage msg = {
        .role = role_copy,
        .content = content_copy,
        .tool_call_id = tool_call_id_copy,
        .tool_name = tool_name_copy
    };

    if (ConversationHistory_push(history, msg) != 0) {
        free(role_copy);
        free(content_copy);
        free(tool_call_id_copy);
        free(tool_name_copy);
        return -1;
    }

    if (strcmp(role, "user") == 0) {
        g_turn_refs = (ConversationTurnRefs){-1, -1};
    }

    // Store in vector database only for user and assistant messages
    // Tool messages are ephemeral context and not worth the embedding cost
    if (g_persistent && strcmp(role, "tool") != 0) {
        // For assistant messages, check if content contains tool_calls
        // and extract only the actual content for storage in long-term memory.
        // Tool calls are ephemeral implementation details that don't need to be remembered.
        const char* content_to_store = content;
        char* extracted_content = NULL;
        int skip_storage = 0;

        if (strcmp(role, "assistant") == 0) {
            cJSON* json = cJSON_Parse(content);
            if (json) {
                cJSON* tool_calls = cJSON_GetObjectItem(json, "tool_calls");
                if (tool_calls && cJSON_IsArray(tool_calls)) {
                    history->data[history->count - 1].has_tool_calls = 1;
                    // Strip tool_calls from long-term storage -- only store the
                    // natural language content. Tool calls are ephemeral.
                    cJSON* content_item = cJSON_GetObjectItem(json, "content");
                    if (content_item) {
                        if (cJSON_IsString(content_item)) {
                            const char* content_str = cJSON_GetStringValue(content_item);
                            if (content_str && strlen(content_str) > 0) {
                                extracted_content = strdup(content_str);
                                content_to_store = extracted_content;
                            } else {
                                skip_storage = 1;
                            }
                        } else if (cJSON_IsNull(content_item)) {
                            skip_storage = 1;
                        }
                    } else {
                        skip_storage = 1;
                    }
                } else if (cJSON_IsArray(cJSON_GetObjectItem(json, "content"))) {
                    /* Anthropic tool round: keep only its text blocks */
                    cJSON* blocks = cJSON_GetObjectItem(json, "content");
                    int has_tool_use = 0;
                    size_t text_len = 0;
                    cJSON* block = NULL;
                    cJSON_ArrayForEach(block, blocks) {
                        const char* type = cJSON_GetStringValue(cJSON_GetObjectItem(block, "type"));
                        const char* text = cJSON_GetStringValue(cJSON_GetObjectItem(block, "text"));
                        if (type && strcmp(type, "tool_use") == 0) has_tool_use = 1;
                        if (type && strcmp(type, "text") == 0 && text) text_len += strlen(text) + 1;
                    }
                    if (has_tool_use) {
                        history->data[history->count - 1].has_tool_calls = 1;
                        extracted_content = text_len > 0 ? calloc(1, text_len) : NULL;
                        if (extracted_content) {
                            cJSON_ArrayForEach(block, blocks) {
                                const char* type = cJSON_GetStringValue(cJSON_GetObjectItem(block, "type"));
                                const char* text = cJSON_GetStringValue(cJSON_GetObjectItem(block, "text"));
                                if (!type || strcmp(type, "text") != 0 || !text) continue;
                                if (extracted_content[0] != '\0') strcat(extracted_content, "\n");
                                strcat(extracted_content, text);
                            }
                            content_to_store = extracted_content;
                        }
                        if (extracted_content == NULL || extracted_content[0] == '\0') skip_storage = 1;
                    }
                }
                cJSON_Delete(json);
            }
        }

        if (!skip_storage) {
            document_store_t* store = services_get_document_store(g_services);
            if (store != NULL) {
                int index_result = document_store_ensure_index(store, CONVERSATION_INDEX, conversation_index_dimension(), 10000);
                if (index_result != 0) {
                    LOG_WARN("Failed to ensure conversation index");
                }

                cJSON *metadata = cJSON_CreateObject();
                cJSON_AddStringToObject(metadata, "role", role);

                char *metadata_json = cJSON_PrintUnformatted(metadata);
                cJSON_Delete(metadata);

                if (metadata_json) {
                    int64_t id = vector_db_service_add_text(g_services, CONVERSATION_INDEX, content_to_store,
                                                            "conversation", role, metadata_json, g_session_id);
                    if (id < 0) {
                        LOG_WARN("Failed to add conversation message to document store");
                    } else if (strcmp(role, "user") == 0) {
                        g_turn_refs.user_message_id = id;
                    } else if (strcmp(role, "assistant") == 0) {
                        g_turn_refs.assistant_message_id = id;
                    }
                    free(metadata_json);
                }
            }
        }

        free(extracted_content);
    }

    return 0;
}



int load_conversation_history(ConversationHistory *history) {
    if (history == NULL) {
        return -1;
    }
    
    init_conversation_history(history);

    document_store_t* store = services_get_document_store(g_services);
    if (store == NULL || !g_persistent) {
        return 0;
    }

    time_t now = time(NULL);
    time_t start_time = now - (7 * 24 * 60 * 60);

    load_complete_conversation_turns(history, start_time, now, 10);
    
    return 0;
}

int append_conversation_message(ConversationHistory *history, const char *role, const char *content) {
    if (history == NULL || role == NULL || content == NULL) {
        return -1;
    }
    
    return add_message_to_history(history, role, content, NULL, NULL);
}

int append_tool_message(ConversationHistory *history, const char *content, const char *tool_call_id, const char *tool_name) {
    if (history == NULL || content == NULL || tool_call_id == NULL || tool_name == NULL) {
        return -1;
    }

    return add_message_to_history(history, "tool", content, tool_call_id, tool_name);
}

void cleanup_conversation_history(ConversationHistory *history) {
    if (history == NULL) {
        return;
    }

    for (size_t i = 0; i < history->count; i++) {
        free(history->data[i].role);
        free(history->data[i].content);
        free(history->data[i].tool_call_id);
        free(history->data[i].tool_name);
    }

    ConversationHistory_destroy(history);
}

int load_extended_conversation_history(ConversationHistory *history, int days_back, size_t max_messages) {
    if (history == NULL) {
        return -1;
    }
    
    init_conversation_history(history);
    
    document_store_t* store = services_get_document_store(g_services);
    if (store == NULL) {
        return -1;
    }
    
    time_t now = time(NULL);
    time_t start_time = 0;
    if (days_back > 0) {
        start_time = now - (days_back * 24 * 60 * 60);
    }
    
    // Convert message count to turn count assuming ~3-4 messages per turn
    // (user + assistant + tool responses)
    size_t max_turns = (max_messages + 3) / 4;

    load_complete_conversation_turns(history, start_time, now, max_turns);
    
    return 0;
}

ConversationHistory* search_conversation_history(const char *query, size_t max_results) {
    if (query == NULL) {
        return NULL;
    }
    
    document_store_t* store = services_get_document_store(g_services);
    if (store == NULL) {
        return NULL;
    }
    
    document_search_results_t* results = vector_db_service_search_text(
        g_services, CONVERSATION_INDEX, query, max_results, SEARCH_MODE_HYBRID, NULL);
    
    if (results == NULL || results->results.count == 0) {
        if (results) document_store_free_results(results);
        return NULL;
    }

    ConversationHistory* history = malloc(sizeof(ConversationHistory));
    if (history == NULL) {
        document_store_free_results(results);
        return NULL;
    }

    init_conversation_history(history);

    qsort(results->results.data, results->results.count, sizeof(document_result_t), compare_results_by_timestamp);

    for (size_t i = 0; i < results->results.count; i++) {
        document_t* doc = results->results.data[i].document;
        if (doc == NULL) continue;
        
        char *role = NULL;
        char *tool_call_id = NULL;
        char *tool_name = NULL;
        
        if (doc->metadata_json != NULL) {
            cJSON *metadata = cJSON_Parse(doc->metadata_json);
            if (metadata != NULL) {
                cJSON *role_item = cJSON_GetObjectItem(metadata, "role");
                cJSON *tool_call_id_item = cJSON_GetObjectItem(metadata, "tool_call_id");
                cJSON *tool_name_item = cJSON_GetObjectItem(metadata, "tool_name");

                if (cJSON_IsString(role_item)) {
                    role = strdup(cJSON_GetStringValue(role_item));
                    if (role == NULL) {
                        cJSON_Delete(metadata);
                        cleanup_conversation_history(history);
                        free(history);
                        document_store_free_results(results);
                        return NULL;
                    }
                }
                if (cJSON_IsString(tool_call_id_item)) {
                    tool_call_id = strdup(cJSON_GetStringValue(tool_call_id_item));
                    if (tool_call_id == NULL) {
                        free(role);
                        cJSON_Delete(metadata);
                        cleanup_conversation_history(history);
                        free(history);
                        document_store_free_results(results);
                        return NULL;
                    }
                }
                if (cJSON_IsString(tool_name_item)) {
                    tool_name = strdup(cJSON_GetStringValue(tool_name_item));
                    if (tool_name == NULL) {
                        free(role);
                        free(tool_call_id);
                        cJSON_Delete(metadata);
                        cleanup_conversation_history(history);
                        free(history);
                        document_store_free_results(results);
                        return NULL;
                    }
                }

                cJSON_Delete(metadata);
            }
        }

        // Fall back to document source field when metadata lacks a role
        if (role == NULL && doc->source != NULL) {
            role = strdup(doc->source);
            if (role == NULL) {
                free(tool_call_id);
                free(tool_name);
                cleanup_conversation_history(history);
                free(history);
                document_store_free_results(results);
                return NULL;
            }
        }

        if (role != NULL && doc->content != NULL) {
            char *content_copy = strdup(doc->content);
            if (content_copy == NULL) {
                free(role);
                free(tool_call_id);
                free(tool_name);
                cleanup_conversation_history(history);
                free(history);
                document_store_free_results(results);
                return NULL;
            }

            ConversationMessage msg = {
                .role = role,
                .content = content_copy,
                .tool_call_id = tool_call_id,
                .tool_name = tool_name
            };

            if (ConversationHistory_push(history, msg) != 0) {
                free(role);
                free(content_copy);
                free(tool_call_id);
                free(tool_name);
                cleanup_conversation_history(history);
                free(history);
                document_store_free_results(results);
                return NULL;
            }
        } else {
            free(role);
            free(tool_call_id);
            free(tool_name);
        }
    }
    
    document_store_free_results(results);
    
    return history;
}

time_t conversation_tracker_last_message_time(void) {
    document_store_t* store = services_get_document_store(g_services);
    if (store == NULL) return 0;

    time_t now = time(NULL);
    document_search_results_t* results = document_store_search_by_time(
        store, CONVERSATION_INDEX, 0, now, 1, NULL);
    if (results == NULL) return 0;

    document_t* doc = results->results.count > 0 ? results->results.data[0].document : NULL;
    time_t latest = doc != NULL ? doc->timestamp : 0;

    document_store_free_results(results);
    return latest;
}
