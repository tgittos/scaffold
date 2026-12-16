#include "memory_commands.h"
#include "tui/text/text_c.h"
#include "../agent/session.h"
#include "db/vector_db_service.h"
#include "llm/embeddings_service.h"
#include "services/services.h"
#include "tools/memory_tool.h"
#include "tools/vector_db_tool.h"
#include "db/document_store.h"
#include "terminal.h"
#include "tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <cJSON.h>

static void print_help(void) {
    ui_printf(UI_OUT, "\n" TERM_BOLD "Memory Management Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory list [index]" TERM_RESET " - List all memories (optionally from specific index)\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory search <query>" TERM_RESET " - Search memories by content\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory show <id>" TERM_RESET " - Show details of a specific memory\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory edit <id> <field> <value>" TERM_RESET " - Edit memory metadata\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory indices" TERM_RESET " - List all available indices\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory sessions" TERM_RESET " - List this project's conversation sessions with sizes\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory sessions delete <id> [--confirm]" TERM_RESET " - Delete a session (--confirm for the current one)\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory sessions prune <days> [--include-legacy] [--confirm]" TERM_RESET " - Preview, then delete, sessions older than <days>\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory stats [index]" TERM_RESET " - Show statistics for an index\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory help" TERM_RESET " - Show this help message\n\n");
}

static char* format_timestamp(time_t timestamp) {
    struct tm* tm_info = localtime(&timestamp);
    if (tm_info == NULL) return NULL;

    char* buffer = malloc(64);
    if (buffer == NULL) return NULL;

    strftime(buffer, 64, "%Y-%m-%d %H:%M:%S", tm_info);
    return buffer;
}

/* Reads a string key from a document's metadata_json. Writes into buf and
 * returns it, or NULL when the key is missing/null. */
static const char* metadata_str(const document_t* doc, const char* key, char* buf, size_t bufsize) {
    if (doc == NULL || doc->metadata_json == NULL || doc->metadata_json[0] == '\0') {
        return NULL;
    }
    cJSON* obj = cJSON_Parse(doc->metadata_json);
    if (obj == NULL) return NULL;
    const char* v = cJSON_GetStringValue(cJSON_GetObjectItem(obj, key));
    if (v == NULL || v[0] == '\0') {
        cJSON_Delete(obj);
        return NULL;
    }
    snprintf(buf, bufsize, "%s", v);
    cJSON_Delete(obj);
    return buf;
}

/* One row per memory: the ID, a Details cell with the type, importance,
 * timestamp and source on their own lines, and the content. */
static void print_memory_table(document_search_results_t* results) {
    size_t count = results->results.count;
    static const char* headers[] = {"ID", "Details", "Content"};
    enum { COLS = 3, DETAILS_LEN = 512, CONTENT_LEN = 100 * 4 + 1 };
    const char** cells = calloc(count * COLS, sizeof(*cells));
    char (*ids)[24] = calloc(count, sizeof(*ids));
    char (*details)[DETAILS_LEN] = calloc(count, sizeof(*details));
    char (*contents)[CONTENT_LEN] = calloc(count, sizeof(*contents));
    if (!cells || !ids || !details || !contents) {
        ui_printf(UI_OUT, "❌ Memory allocation failed\n");
    } else {
        for (size_t i = 0; i < count; i++) {
            const document_t* d = results->results.data[i].document;
            snprintf(ids[i], sizeof(ids[i]), "%zu", d->id);

            char type[256] = {0}, imp[256] = {0}, source[256] = {0};
            metadata_str(d, "memory_type", type, sizeof(type));
            metadata_str(d, "importance", imp, sizeof(imp));
            metadata_str(d, "source", source, sizeof(source));
            const char* type_s = type[0] != '\0' ? type : NULL;
            const char* imp_s = imp[0] != '\0' ? imp : NULL;
            const char* source_s = source[0] != '\0' ? source : NULL;
            const bool shown = imp_s != NULL && strcmp(imp_s, "normal") != 0;
            const bool urgent = shown && (strcmp(imp_s, "high") == 0 || strcmp(imp_s, "critical") == 0);
            char when[32] = "";
            struct tm tm_info;
            if (localtime_r(&d->timestamp, &tm_info)) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm_info);
            snprintf(details[i], sizeof(details[i]), "%s%s%s%s%s\n%s%s%s",
                     type_s ? type_s : "general",
                     shown ? " " : "", urgent ? TERM_RED : "", shown ? imp_s : "", urgent ? TERM_RESET : "",
                     when,
                     source_s ? "\n" : "", source_s ? source_s : "");

            if (d->content) ui_text_truncate(contents[i], sizeof(contents[i]), d->content, 100, "...");
            const char* row[COLS] = {ids[i], details[i], contents[i]};
            memcpy(&cells[i * COLS], row, sizeof(row));
        }
        ui_table(headers, COLS, cells, (int)count);
    }
    free(cells);
    free(ids);
    free(details);
    free(contents);
}

static void print_memory_details(const document_t* doc) {
    if (doc == NULL) return;

    char* timestamp = format_timestamp(doc->timestamp);
    char type[256] = {0}, source[256] = {0}, importance[256] = {0};
    metadata_str(doc, "memory_type", type, sizeof(type));
    metadata_str(doc, "source", source, sizeof(source));
    metadata_str(doc, "importance", importance, sizeof(importance));
    const char* type_s = type[0] != '\0' ? type : NULL;
    const char* source_s = source[0] != '\0' ? source : NULL;
    const char* importance_s = importance[0] != '\0' ? importance : NULL;

    ui_printf(UI_OUT, "\n" TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "Memory Details" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "ID:" TERM_RESET "          %zu\n", doc->id);
    ui_printf(UI_OUT, TERM_BOLD "Type:" TERM_RESET "        %s\n", type_s ? type_s : "general");
    ui_printf(UI_OUT, TERM_BOLD "Source:" TERM_RESET "      %s\n", source_s ? source_s : "unknown");
    ui_printf(UI_OUT, TERM_BOLD "Importance:" TERM_RESET "  %s\n", importance_s ? importance_s : "normal");
    if (doc->session_id != NULL) {
        ui_printf(UI_OUT, TERM_BOLD "Session:" TERM_RESET "     %s\n", doc->session_id);
    }

    if (timestamp) {
        ui_printf(UI_OUT, TERM_BOLD "Timestamp:" TERM_RESET "   %s\n", timestamp);
        free(timestamp);
    }

    if (doc->metadata_json != NULL && doc->metadata_json[0] != '\0') {
        ui_printf(UI_OUT, TERM_BOLD "Metadata:" TERM_RESET "    %s\n", doc->metadata_json);
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Content:" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    if (doc->content) {
        ui_printf(UI_OUT, "%s\n", doc->content);
    } else {
        ui_printf(UI_OUT, "(no content)\n");
    }
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n\n");
}

/* IDs are unique only within an index: the project's memories are tried before the user's. */
static document_t* find_document(document_store_t* store, size_t id, const char** out_index) {
    const char* project = memory_tool_project_index();
    const char* try[2] = {project[0] != '\0' ? project : NULL, memory_tool_user_index()};

    for (size_t i = 0; i < 2; i++) {
        if (try[i] == NULL) continue;
        document_t* doc = document_store_get(store, try[i], id);
        if (doc != NULL) {
            if (out_index != NULL) *out_index = try[i];
            return doc;
        }
    }
    if (out_index != NULL) *out_index = NULL;
    return NULL;
}

static int cmd_list(const char* args, Services* svc) {
    const char* index_name = memory_tool_project_index();
    if (args && strlen(args) > 0) {
        index_name = args;
    }
    if (index_name[0] == '\0') {
        ui_printf(UI_OUT, "❌ No project index resolved\n");
        return -1;
    }

    document_store_t* store = services_get_document_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access document store\n");
        return -1;
    }

    document_search_results_t* results = document_store_search_by_time(store, index_name, 0, time(NULL), 0, NULL);
    if (results == NULL || results->results.count == 0) {
        document_store_free_results(results);
        ui_printf(UI_OUT, "📭 No memories found in index '%s'\n", index_name);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Memories in '%s' (%zu total)" TERM_RESET "\n", index_name, results->results.count);
    print_memory_table(results);
    document_store_free_results(results);
    return 0;
}

static int cmd_search(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Please provide a search query\n");
        ui_printf(UI_OUT, "Usage: /memory search <query>\n");
        return -1;
    }

    document_store_t* store = services_get_document_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access document store\n");
        return -1;
    }

    const char* index_name = memory_tool_project_index();
    if (index_name[0] == '\0') {
        ui_printf(UI_OUT, "❌ No project index resolved\n");
        return -1;
    }

    document_search_results_t* results = vector_db_service_search_text(svc, index_name, args, 20, SEARCH_MODE_HYBRID, NULL);
    if (results == NULL || results->results.count == 0) {
        document_store_free_results(results);
        ui_printf(UI_OUT, "🔍 No memories found matching '%s'\n", args);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Search Results for '%s' (%zu matches)" TERM_RESET "\n", args, results->results.count);
    print_memory_table(results);
    document_store_free_results(results);
    return 0;
}

static int cmd_show(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Please provide a memory ID\n");
        ui_printf(UI_OUT, "Usage: /memory show <id>\n");
        return -1;
    }

    char* endptr = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(args, &endptr, 10);
    if (errno == ERANGE || endptr == args || (endptr != NULL && *endptr != '\0' && !isspace(*endptr))) {
        ui_printf(UI_OUT, "❌ Invalid memory ID: %s\n", args);
        return -1;
    }
    size_t id = (size_t)parsed;

    document_store_t* store = services_get_document_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access document store\n");
        return -1;
    }

    document_t* doc = find_document(store, id, NULL);
    if (doc == NULL) {
        ui_printf(UI_OUT, "❌ Memory #%zu not found\n", id);
        return -1;
    }

    print_memory_details(doc);
    document_store_free_document(doc);
    return 0;
}

static int cmd_edit(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Invalid syntax\n");
        ui_printf(UI_OUT, "Usage: /memory edit <id> <field> <value>\n");
        ui_printf(UI_OUT, "Fields: type, source, importance, content\n");
        return -1;
    }

    char* args_copy = strdup(args);
    if (args_copy == NULL) return -1;

    char* id_str = strtok(args_copy, " ");
    char* field = strtok(NULL, " ");
    char* value = strtok(NULL, "");

    if (id_str == NULL || field == NULL || value == NULL) {
        ui_printf(UI_OUT, "❌ Invalid syntax\n");
        ui_printf(UI_OUT, "Usage: /memory edit <id> <field> <value>\n");
        free(args_copy);
        return -1;
    }

    while (*value && isspace(*value)) value++;

    char* endptr = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(id_str, &endptr, 10);
    if (errno == ERANGE || endptr == id_str || (endptr != NULL && *endptr != '\0')) {
        ui_printf(UI_OUT, "❌ Invalid memory ID: %s\n", id_str);
        free(args_copy);
        return -1;
    }
    size_t id = (size_t)parsed;

    document_store_t* store = services_get_document_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access document store\n");
        free(args_copy);
        return -1;
    }

    const char* index_name = NULL;
    document_t* doc = find_document(store, id, &index_name);
    if (doc == NULL) {
        ui_printf(UI_OUT, "❌ Memory #%zu not found\n", id);
        free(args_copy);
        return -1;
    }

    bool valid_field = true;
    bool content_changed = false;

    if (strcmp(field, "type") == 0 || strcmp(field, "source") == 0 || strcmp(field, "importance") == 0) {
        cJSON* obj = doc->metadata_json != NULL ? cJSON_Parse(doc->metadata_json) : NULL;
        if (obj == NULL) obj = cJSON_CreateObject();
        const char* meta_key = strcmp(field, "type") == 0 ? "memory_type" : field;
        cJSON_DeleteItemFromObject(obj, meta_key);
        cJSON_AddStringToObject(obj, meta_key, value);
        char* new_metadata = cJSON_PrintUnformatted(obj);
        cJSON_Delete(obj);

        if (new_metadata == NULL) {
            ui_printf(UI_OUT, "❌ Memory allocation failed\n");
            valid_field = false;
        } else {
            if (document_store_update(store, index_name, id, NULL, NULL, 0, new_metadata) != 0) {
                ui_printf(UI_OUT, "❌ Failed to update memory\n");
                valid_field = false;
            }
            free(new_metadata);
        }
    } else if (strcmp(field, "content") == 0) {
        content_changed = true;
    } else {
        valid_field = false;
        ui_printf(UI_OUT, "❌ Invalid field '%s'\n", field);
        ui_printf(UI_OUT, "Valid fields: type, source, importance, content\n");
    }

    if (valid_field && content_changed) {
        embeddings_service_t* embeddings = services_get_embeddings(svc);
        vector_t* new_vector = NULL;
        if (embeddings_service_is_configured(embeddings)) {
            new_vector = embeddings_service_text_to_vector(embeddings, value);
            if (new_vector == NULL) {
                ui_printf(UI_OUT, "❌ Failed to create embedding for updated content; memory unchanged\n");
                valid_field = false;
            }
        }

        const float* vec_data = new_vector != NULL ? new_vector->data : NULL;
        size_t vec_dim = new_vector != NULL ? new_vector->dimension : 0;
        if (valid_field && document_store_update(store, index_name, id, value, vec_data, vec_dim, NULL) != 0) {
            ui_printf(UI_OUT, "❌ Failed to update memory\n");
            valid_field = false;
        }
        embeddings_service_free_vector(new_vector);
    }

    if (valid_field) {
        ui_printf(UI_OUT, "✅ Successfully updated memory #%zu\n", id);
        ui_printf(UI_OUT, "   %s = %s\n", field, value);
    }

    document_store_free_document(doc);
    free(args_copy);
    return valid_field ? 0 : -1;
}

static int cmd_indices(const char* args, Services* svc) {
    (void)args;

    document_store_t* doc_store = services_get_document_store(svc);
    if (doc_store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access document store\n");
        return -1;
    }

    size_t count = 0;
    document_index_info_t* infos = document_store_list_indices(doc_store, &count);
    if (infos == NULL || count == 0) {
        document_store_free_index_info(infos, count);
        ui_printf(UI_OUT, "📭 No indices found\n");
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Available Indices (%zu total)" TERM_RESET "\n", count);
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");

    for (size_t i = 0; i < count; i++) {
        const document_index_info_t* info = &infos[i];
        ui_printf(UI_OUT, TERM_BOLD "%s" TERM_RESET " (%s%s)\n", info->name,
                  document_index_kind(info->name),
                  vector_db_is_current_project_index(info->name) ? ", current project" : "");
        ui_printf(UI_OUT, "   Documents: %zu (%zu with vectors)\n", info->count, info->with_vectors);
        if (info->count > 0) {
            char* first = format_timestamp(info->first_timestamp);
            char* last = format_timestamp(info->last_timestamp);
            ui_printf(UI_OUT, "   Range: %s to %s\n", first ? first : "?", last ? last : "?");
            free(first);
            free(last);
        }
        ui_printf(UI_OUT, "\n");
    }
    document_store_free_index_info(infos, count);

    return 0;
}

/* Runs a vector_db session operation, so the command enforces the tool's gates. */
static cJSON* run_session_operation(int (*execute)(const ToolCall*, ToolResult*), cJSON* args) {
    char* arguments = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    if (arguments == NULL) return NULL;
    ToolCall call = {.id = "memory_sessions", .name = "vector_db", .arguments = arguments};
    ToolResult result = {0};
    execute(&call, &result);
    cJSON* json = result.result != NULL ? cJSON_Parse(result.result) : NULL;
    free(result.tool_call_id);
    free(result.result);
    free(arguments);
    return json;
}

static double json_number(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(obj, key);
    return cJSON_IsNumber(item) ? item->valuedouble : 0;
}

static void print_session(const cJSON* s, bool details) {
    char* last = format_timestamp((time_t)json_number(s, "last_timestamp"));
    ui_printf(UI_OUT, TERM_BOLD "%s" TERM_RESET "%s\n", cJSON_GetStringValue(cJSON_GetObjectItem(s, "session_id")),
              cJSON_IsTrue(cJSON_GetObjectItem(s, "current")) ? " (current)" : "");
    const double bytes = json_number(s, "content_bytes");
    if (bytes < 1024) ui_printf(UI_OUT, "   Messages: %.0f, %.0f B", json_number(s, "message_count"), bytes);
    else ui_printf(UI_OUT, "   Messages: %.0f, %.1f KB", json_number(s, "message_count"), bytes / 1024.0);
    if (details) ui_printf(UI_OUT, " (%.0f with vectors)", json_number(s, "with_vectors"));
    ui_printf(UI_OUT, "\n   Last active: %s\n", last ? last : "?");
    free(last);
    const char* preview = cJSON_GetStringValue(cJSON_GetObjectItem(s, "preview"));
    if (details && preview != NULL) {
        char shown[256];
        ui_text_truncate(shown, sizeof(shown), preview, 72, "...");
        for (char* c = shown; *c; c++) if (*c == '\n') *c = ' ';
        ui_printf(UI_OUT, "   %s\n", shown);
    }
}

static bool print_failure(const cJSON* json) {
    if (json != NULL && cJSON_IsTrue(cJSON_GetObjectItem(json, "success"))) return false;
    const char* error = cJSON_GetStringValue(cJSON_GetObjectItem(json, "error"));
    ui_printf(UI_OUT, "❌ %s\n", error ? error : "Session operation failed");
    return true;
}

static int cmd_sessions(const char* args, Services* svc) {
    (void)svc;
    char verb[16] = {0};
    char target[128] = {0};
    if (args != NULL) sscanf(args, "%15s %127s", verb, target);
    const bool confirm = args != NULL && strstr(args, "--confirm") != NULL;

    if (verb[0] == '\0') {
        cJSON* json = run_session_operation(execute_vector_db_list_sessions_tool_call, cJSON_CreateObject());
        if (print_failure(json)) { cJSON_Delete(json); return -1; }
        const cJSON* sessions = cJSON_GetObjectItem(json, "sessions");
        ui_printf(UI_OUT, "\n" TERM_BOLD "Sessions (%d most recent)" TERM_RESET "\n", cJSON_GetArraySize(sessions));
        ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");
        const cJSON* s = NULL;
        cJSON_ArrayForEach(s, sessions) { print_session(s, true); ui_printf(UI_OUT, "\n"); }
        cJSON_Delete(json);
        return 0;
    }

    if (strcmp(verb, "delete") == 0 && target[0] != '\0' && target[0] != '-') {
        cJSON* req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "session_id", target);
        if (confirm) cJSON_AddBoolToObject(req, "confirm", 1);
        cJSON* json = run_session_operation(execute_vector_db_delete_session_tool_call, req);
        if (print_failure(json)) { cJSON_Delete(json); return -1; }
        ui_printf(UI_OUT, "🗑️  Deleted %.0f messages from session %s\n", json_number(json, "deleted"), target);
        const char* warning = cJSON_GetStringValue(cJSON_GetObjectItem(json, "warning"));
        if (warning) ui_printf(UI_OUT, "⚠️  %s\n", warning);
        cJSON_Delete(json);
        return 0;
    }

    char* end = NULL;
    double days = strcmp(verb, "prune") == 0 ? strtod(target, &end) : 0;
    if (days > 0 && end != NULL && *end == '\0') {
        cJSON* req = cJSON_CreateObject();
        cJSON_AddNumberToObject(req, "older_than_days", days);
        if (strstr(args, "--include-legacy") != NULL) cJSON_AddBoolToObject(req, "include_legacy", 1);
        if (confirm) cJSON_AddBoolToObject(req, "confirm", 1);
        cJSON* json = run_session_operation(execute_vector_db_prune_sessions_tool_call, req);
        if (print_failure(json)) { cJSON_Delete(json); return -1; }
        const cJSON* sessions = cJSON_GetObjectItem(json, "sessions");
        const int n = cJSON_GetArraySize(sessions);
        if (confirm) {
            ui_printf(UI_OUT, "🗑️  Deleted %d sessions (%.0f messages)\n", n, json_number(json, "deleted_messages"));
        } else if (n == 0) {
            ui_printf(UI_OUT, "📭 No sessions older than %g days\n", days);
        } else {
            ui_printf(UI_OUT, "\n" TERM_BOLD "Would delete %d sessions" TERM_RESET "\n", n);
            const cJSON* s = NULL;
            cJSON_ArrayForEach(s, sessions) print_session(s, false);
            ui_printf(UI_OUT, "\nRun again with --confirm to delete them.\n");
        }
        cJSON_Delete(json);
        return 0;
    }

    ui_printf(UI_OUT, "Usage: /memory sessions [delete <id> [--confirm] | prune <days> [--include-legacy] [--confirm]]\n");
    return -1;
}

static int cmd_stats(const char* args, Services* svc) {
    const char* index_name = memory_tool_project_index();
    if (args && strlen(args) > 0) {
        index_name = args;
    }
    if (index_name[0] == '\0') {
        ui_printf(UI_OUT, "❌ No project index resolved\n");
        return -1;
    }

    vector_db_service_t* vdb_service = services_get_vector_db(svc);
    if (vdb_service == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access vector database\n");
        return -1;
    }

    if (!vector_db_service_has_index(vdb_service, index_name)) {
        ui_printf(UI_OUT, "❌ Index '%s' not found\n", index_name);
        return -1;
    }

    size_t size = vector_db_service_get_index_size(vdb_service, index_name);
    size_t capacity = vector_db_service_get_index_capacity(vdb_service, index_name);

    document_store_t* doc_store = services_get_document_store(svc);
    size_t doc_count = 0;
    size_t with_vectors = 0;
    if (doc_store != NULL) {
        size_t n = 0;
        document_index_info_t* infos = document_store_list_indices(doc_store, &n);
        for (size_t i = 0; i < n; i++) {
            if (strcmp(infos[i].name, index_name) == 0) {
                doc_count = infos[i].count;
                with_vectors = infos[i].with_vectors;
                break;
            }
        }
        document_store_free_index_info(infos, n);
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Statistics for '%s'" TERM_RESET "\n", index_name);
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, "📈 Vectors:      %zu / %zu", size, capacity);
    if (capacity > 0) {
        float usage = (float)size / capacity * 100;
        ui_printf(UI_OUT, " (%.1f%% used)", usage);
    }
    ui_printf(UI_OUT, "\n");
    ui_printf(UI_OUT, "📄 Documents:    %zu (%zu with vectors)\n", doc_count, with_vectors);

    ui_printf(UI_OUT, "\n");
    return 0;
}

int process_memory_command(const char *args, AgentSession *session) {
    if (args == NULL || session == NULL) return -1;

    Services* svc = session->services;

    if (strlen(args) == 0 || strcmp(args, "help") == 0) {
        print_help();
        return 0;
    }

    char subcommand[32] = {0};
    const char* subargs = NULL;

    const char* space = strchr(args, ' ');
    if (space != NULL) {
        size_t len = space - args;
        if (len >= sizeof(subcommand)) len = sizeof(subcommand) - 1;
        strncpy(subcommand, args, len);
        subargs = space + 1;
        while (*subargs && isspace(*subargs)) subargs++;
    } else {
        strncpy(subcommand, args, sizeof(subcommand) - 1);
    }

    if (strcmp(subcommand, "list") == 0) {
        return cmd_list(subargs, svc);
    } else if (strcmp(subcommand, "search") == 0) {
        return cmd_search(subargs, svc);
    } else if (strcmp(subcommand, "show") == 0) {
        return cmd_show(subargs, svc);
    } else if (strcmp(subcommand, "edit") == 0) {
        return cmd_edit(subargs, svc);
    } else if (strcmp(subcommand, "indices") == 0) {
        return cmd_indices(subargs, svc);
    } else if (strcmp(subcommand, "stats") == 0) {
        return cmd_stats(subargs, svc);
    } else if (strcmp(subcommand, "sessions") == 0) {
        return cmd_sessions(subargs, svc);
    } else {
        ui_printf(UI_OUT, "❌ Unknown subcommand: %s\n", subcommand);
        print_help();
        return -1;
    }
}
