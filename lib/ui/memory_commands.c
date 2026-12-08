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

static void print_help(void) {
    ui_printf(UI_OUT, "\n" TERM_BOLD "Memory Management Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory list [index]" TERM_RESET " - List all chunks (optionally from specific index)\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory search <query>" TERM_RESET " - Search chunks by content or metadata\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory show <chunk_id>" TERM_RESET " - Show details of a specific chunk\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory edit <chunk_id> <field> <value>" TERM_RESET " - Edit chunk metadata\n");
    ui_printf(UI_OUT, TERM_BOLD "/memory indices" TERM_RESET " - List all available indices\n");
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

/* One row per chunk: the ID, a Details cell with the type, importance,
 * timestamp and source on their own lines, and the content. Few columns
 * leave the content most of the width. */
static void print_chunk_table(ChunkMetadata** chunks, size_t count) {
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
            const ChunkMetadata* c = chunks[i];
            snprintf(ids[i], sizeof(ids[i]), "%zu", c->chunk_id);

            const char* imp = c->importance;
            const int shown = imp && strcmp(imp, "normal") != 0;
            const int urgent = shown && (strcmp(imp, "high") == 0 || strcmp(imp, "critical") == 0);
            char when[32] = "";
            struct tm tm_info;
            if (localtime_r(&c->timestamp, &tm_info)) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm_info);
            snprintf(details[i], sizeof(details[i]), "%s%s%s%s%s\n%s%s%s", c->type ? c->type : "general",
                     shown ? " " : "", urgent ? TERM_RED : "", shown ? imp : "", urgent ? TERM_RESET : "", when,
                     c->source ? "\n" : "", c->source ? c->source : "");

            if (c->content) ui_text_truncate(contents[i], sizeof(contents[i]), c->content, 100, "...");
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

static void print_chunk_details(const ChunkMetadata* chunk) {
    if (chunk == NULL) return;

    char* timestamp = format_timestamp(chunk->timestamp);

    ui_printf(UI_OUT, "\n" TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "Chunk Details" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, TERM_BOLD "ID:" TERM_RESET "          %zu\n", chunk->chunk_id);
    ui_printf(UI_OUT, TERM_BOLD "Index:" TERM_RESET "       %s\n", chunk->index_name ? chunk->index_name : "unknown");
    ui_printf(UI_OUT, TERM_BOLD "Type:" TERM_RESET "        %s\n", chunk->type ? chunk->type : "general");
    ui_printf(UI_OUT, TERM_BOLD "Source:" TERM_RESET "      %s\n", chunk->source ? chunk->source : "unknown");
    ui_printf(UI_OUT, TERM_BOLD "Importance:" TERM_RESET "  %s\n", chunk->importance ? chunk->importance : "normal");

    if (timestamp) {
        ui_printf(UI_OUT, TERM_BOLD "Timestamp:" TERM_RESET "   %s\n", timestamp);
        free(timestamp);
    }

    if (chunk->custom_metadata) {
        ui_printf(UI_OUT, TERM_BOLD "Metadata:" TERM_RESET "    %s\n", chunk->custom_metadata);
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Content:" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    if (chunk->content) {
        ui_printf(UI_OUT, "%s\n", chunk->content);
    } else {
        ui_printf(UI_OUT, "(no content)\n");
    }
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n\n");
}

static int cmd_list(const char* args, Services* svc) {
    const char* index_name = memory_tool_project_index();

    if (args && strlen(args) > 0) {
        index_name = args;
    }

    metadata_store_t* store = services_get_metadata_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access metadata store\n");
        return -1;
    }

    size_t count = 0;
    ChunkMetadata** chunks = metadata_store_list(store, index_name, &count);

    if (chunks == NULL || count == 0) {
        ui_printf(UI_OUT, "📭 No memories found in index '%s'\n", index_name);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Memories in '%s' (%zu total)" TERM_RESET "\n", index_name, count);
    print_chunk_table(chunks, count);

    metadata_store_free_chunks(chunks, count);
    return 0;
}

static int cmd_search(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Please provide a search query\n");
        ui_printf(UI_OUT, "Usage: /memory search <query>\n");
        return -1;
    }

    metadata_store_t* store = services_get_metadata_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access metadata store\n");
        return -1;
    }

    const char* index_name = memory_tool_project_index();
    size_t count = 0;
    ChunkMetadata** chunks = metadata_store_search(store, index_name, args, &count);

    if (chunks == NULL || count == 0) {
        ui_printf(UI_OUT, "🔍 No memories found matching '%s'\n", args);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Search Results for '%s' (%zu matches)" TERM_RESET "\n", args, count);
    print_chunk_table(chunks, count);

    metadata_store_free_chunks(chunks, count);
    return 0;
}

static int cmd_show(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Please provide a chunk ID\n");
        ui_printf(UI_OUT, "Usage: /memory show <chunk_id>\n");
        return -1;
    }

    char* endptr = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(args, &endptr, 10);
    if (errno == ERANGE || endptr == args || (endptr != NULL && *endptr != '\0' && !isspace(*endptr))) {
        ui_printf(UI_OUT, "❌ Invalid chunk ID: %s\n", args);
        return -1;
    }
    size_t chunk_id = (size_t)parsed;

    metadata_store_t* store = services_get_metadata_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access metadata store\n");
        return -1;
    }

    //Fall through known indices since chunk IDs aren't globally unique
    const char* index_name = memory_tool_project_index();
    ChunkMetadata* chunk = metadata_store_get(store, index_name, chunk_id);

    if (chunk == NULL) {
        index_name = memory_tool_user_index();
        chunk = metadata_store_get(store, index_name, chunk_id);
    }

    if (chunk == NULL) {
        index_name = "conversation_history";
        chunk = metadata_store_get(store, index_name, chunk_id);
    }

    if (chunk == NULL) {
        ui_printf(UI_OUT, "❌ Chunk #%zu not found\n", chunk_id);
        return -1;
    }

    print_chunk_details(chunk);
    metadata_store_free_chunk(chunk);
    return 0;
}


static int cmd_edit(const char* args, Services* svc) {
    if (args == NULL || strlen(args) == 0) {
        ui_printf(UI_OUT, "❌ Invalid syntax\n");
        ui_printf(UI_OUT, "Usage: /memory edit <chunk_id> <field> <value>\n");
        ui_printf(UI_OUT, "Fields: type, source, importance, content\n");
        return -1;
    }

    char* args_copy = strdup(args);
    if (args_copy == NULL) return -1;

    char* chunk_id_str = strtok(args_copy, " ");
    char* field = strtok(NULL, " ");
    char* value = strtok(NULL, "");

    if (chunk_id_str == NULL || field == NULL || value == NULL) {
        ui_printf(UI_OUT, "❌ Invalid syntax\n");
        ui_printf(UI_OUT, "Usage: /memory edit <chunk_id> <field> <value>\n");
        free(args_copy);
        return -1;
    }

    while (*value && isspace(*value)) value++;

    char* endptr = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(chunk_id_str, &endptr, 10);
    if (errno == ERANGE || endptr == chunk_id_str || (endptr != NULL && *endptr != '\0')) {
        ui_printf(UI_OUT, "❌ Invalid chunk ID: %s\n", chunk_id_str);
        free(args_copy);
        return -1;
    }
    size_t chunk_id = (size_t)parsed;

    metadata_store_t* store = services_get_metadata_store(svc);
    if (store == NULL) {
        ui_printf(UI_OUT, "❌ Failed to access metadata store\n");
        free(args_copy);
        return -1;
    }

    // Fall through known indices since chunk IDs aren't globally unique
    const char* index_name = memory_tool_project_index();
    ChunkMetadata* chunk = metadata_store_get(store, index_name, chunk_id);

    if (chunk == NULL) {
        index_name = memory_tool_user_index();
        chunk = metadata_store_get(store, index_name, chunk_id);
    }

    if (chunk == NULL) {
        index_name = "conversation_history";
        chunk = metadata_store_get(store, index_name, chunk_id);
    }

    if (chunk == NULL) {
        ui_printf(UI_OUT, "❌ Chunk #%zu not found\n", chunk_id);
        free(args_copy);
        return -1;
    }

    bool valid_field = true;
    char* new_value = NULL;
    if (strcmp(field, "type") == 0) {
        new_value = strdup(value);
        if (new_value == NULL) {
            ui_printf(UI_OUT, "❌ Memory allocation failed\n");
            metadata_store_free_chunk(chunk);
            free(args_copy);
            return -1;
        }
        free(chunk->type);
        chunk->type = new_value;
    } else if (strcmp(field, "source") == 0) {
        new_value = strdup(value);
        if (new_value == NULL) {
            ui_printf(UI_OUT, "❌ Memory allocation failed\n");
            metadata_store_free_chunk(chunk);
            free(args_copy);
            return -1;
        }
        free(chunk->source);
        chunk->source = new_value;
    } else if (strcmp(field, "importance") == 0) {
        new_value = strdup(value);
        if (new_value == NULL) {
            ui_printf(UI_OUT, "❌ Memory allocation failed\n");
            metadata_store_free_chunk(chunk);
            free(args_copy);
            return -1;
        }
        free(chunk->importance);
        chunk->importance = new_value;
    } else if (strcmp(field, "content") == 0) {
        new_value = strdup(value);
        if (new_value == NULL) {
            ui_printf(UI_OUT, "❌ Memory allocation failed\n");
            metadata_store_free_chunk(chunk);
            free(args_copy);
            return -1;
        }
        free(chunk->content);
        chunk->content = new_value;

        // Content changes require re-embedding to keep vector search consistent
        embeddings_service_t* embeddings = services_get_embeddings(svc);
        if (embeddings_service_is_configured(embeddings)) {
            vector_t* new_vector = embeddings_service_text_to_vector(embeddings, value);
            if (new_vector == NULL) {
                ui_printf(UI_OUT, "⚠️  Warning: Failed to create embedding for updated content\n");
            } else {
                vector_db_service_t* vdb_service = services_get_vector_db(svc);
                if (vdb_service == NULL || vector_db_service_update_vector(vdb_service, index_name, new_vector, chunk_id) != 0) {
                    ui_printf(UI_OUT, "⚠️  Warning: Failed to update vector embedding\n");
                }
                embeddings_service_free_vector(new_vector);
            }
        }
    } else {
        valid_field = false;
        ui_printf(UI_OUT, "❌ Invalid field '%s'\n", field);
        ui_printf(UI_OUT, "Valid fields: type, source, importance, content\n");
    }

    if (valid_field) {
        if (metadata_store_update(store, chunk) != 0) {
            ui_printf(UI_OUT, "❌ Failed to update metadata\n");
        } else {
            ui_printf(UI_OUT, "✅ Successfully updated chunk #%zu\n", chunk_id);
            ui_printf(UI_OUT, "   %s = %s\n", field, value);
        }
    }

    metadata_store_free_chunk(chunk);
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

static int cmd_stats(const char* args, Services* svc) {
    const char* index_name = memory_tool_project_index();

    if (args && strlen(args) > 0) {
        index_name = args;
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

    metadata_store_t* store = services_get_metadata_store(svc);
    size_t metadata_count = 0;
    if (store != NULL) {
        ChunkMetadata** chunks = metadata_store_list(store, index_name, &metadata_count);
        if (chunks != NULL) {
            metadata_store_free_chunks(chunks, metadata_count);
        }
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Statistics for '%s'" TERM_RESET "\n", index_name);
    ui_printf(UI_OUT, TERM_SEP_HEAVY_40 "\n");
    ui_printf(UI_OUT, "📈 Vectors:      %zu / %zu", size, capacity);
    if (capacity > 0) {
        float usage = (float)size / capacity * 100;
        ui_printf(UI_OUT, " (%.1f%% used)", usage);
    }
    ui_printf(UI_OUT, "\n");
    ui_printf(UI_OUT, "📄 Metadata:     %zu chunks\n", metadata_count);

    if (size != metadata_count) {
        ui_printf(UI_OUT, "⚠️  Warning:     Vector count doesn't match metadata count\n");
    }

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
    } else {
        ui_printf(UI_OUT, "❌ Unknown subcommand: %s\n", subcommand);
        print_help();
        return -1;
    }
}
