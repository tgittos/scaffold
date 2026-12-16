#include "vector_db_tool.h"
#include "tool_param_dsl.h"
#include "db/vector_db_service.h"
#include "db/document_store.h"
#include "services/services.h"
#include "session/conversation_tracker.h"
#include "memory_tool.h"
#include <cJSON.h>
#include "../util/document_chunker.h"
#include "../pdf/pdf_extractor.h"
#include "../util/common_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

static Services* g_services = NULL;

/* Index dimension follows the configured embedding model (probed on
 * first use); falls back to the default when the feature is disabled. */
static size_t implicit_index_dimension(void) {
    return embeddings_service_get_dimension(services_get_embeddings(g_services));
}

vector_db_t *get_global_vector_db(void) {
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    return vector_db_service_get_database(vdb_service);
}

static cJSON *document_to_json(const document_t *doc) {
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;

    cJSON_AddNumberToObject(item, "id", doc->id);
    cJSON_AddStringToObject(item, "content", doc->content ? doc->content : "");
    cJSON_AddStringToObject(item, "type", doc->type ? doc->type : "text");
    cJSON_AddStringToObject(item, "source", doc->source ? doc->source : "unknown");
    cJSON_AddNumberToObject(item, "timestamp", doc->timestamp);
    if (doc->session_id) {
        cJSON_AddStringToObject(item, "session_id", doc->session_id);
    }
    if (doc->metadata_json) {
        cJSON *metadata = cJSON_Parse(doc->metadata_json);
        if (metadata) cJSON_AddItemToObject(item, "metadata", metadata);
    }
    return item;
}

static char *document_results_to_json(document_search_results_t *search_results) {
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;

    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddNumberToObject(json, "count", search_results->results.count);

    cJSON *results_array = cJSON_CreateArray();
    if (results_array) {
        for (size_t i = 0; i < search_results->results.count; i++) {
            document_result_t *res = &search_results->results.data[i];
            if (!res->document) continue;

            cJSON *item = document_to_json(res->document);
            if (!item) continue;
            if (res->distance > 0) {
                cJSON_AddNumberToObject(item, "distance", res->distance);
            }
            if (res->score != 0) {
                cJSON_AddNumberToObject(item, "score", res->score);
            }
            cJSON_AddItemToArray(results_array, item);
        }
        cJSON_AddItemToObject(json, "results", results_array);
    }

    char *result = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    return result;
}

static const char *VECTOR_DB_OPERATIONS[] = {
    "create_index", "delete_index", "list_indices",
    "add_vector", "update_vector", "delete_vector", "get_vector",
    "search", "add_text", "add_chunked_text", "add_pdf_document",
    "search_text", "search_by_time", "list_sessions", "delete_session", "prune_sessions",
    "get_documents", NULL
};

static const char *SEARCH_TEXT_MODES[] = {"hybrid", "fts", "vector", NULL};

static const ParamDef VECTOR_DB_DISPATCH_PARAMS[] = {
    {"operation", "string", "Operation to perform: create_index, delete_index, list_indices, add_vector, update_vector, delete_vector, get_vector, search, add_text, add_chunked_text, add_pdf_document, search_text, search_by_time, list_sessions, delete_session, prune_sessions, get_documents", VECTOR_DB_OPERATIONS, 1},
    {"index_name", "string", "Name of the index (search_text, search_by_time, get_documents, list_sessions default: this project's conversation index)", NULL, 0},
    {"dimension", "number", "Dimension of vectors (create_index)", NULL, 0},
    {"max_elements", "number", "Maximum number of elements (create_index, default: 10000)", NULL, 0},
    {"M", "number", "M parameter for HNSW algorithm (create_index, default: 16)", NULL, 0},
    {"ef_construction", "number", "Construction parameter (create_index, default: 200)", NULL, 0},
    {"metric", "string", "Distance metric: 'l2', 'cosine', or 'ip' (create_index, default: 'l2')", NULL, 0},
    {"vector", "array", "Vector data as array of numbers (add_vector, update_vector)", NULL, 0},
    {"metadata", "object", "Metadata to store (add_vector, add_text, add_chunked_text)", NULL, 0},
    {"ids", "array", "Document ids as integers (get_documents)", NULL, 0},
    {"label", "number", "Label/ID of the vector (update_vector, delete_vector, get_vector)", NULL, 0},
    {"query_vector", "array", "Query vector data (search). Raw nearest-neighbour: no relevance floor is applied; every hit is returned with its distance", NULL, 0},
    {"k", "number", "Number of results to return (search, search_text)", NULL, 0},
    {"text", "string", "Text content (add_text, add_chunked_text)", NULL, 0},
    {"query", "string", "Query text (search_text)", NULL, 0},
    {"mode", "string", "Search mode (search_text): 'hybrid' (default) fuses keyword and semantic ranking, 'fts' is keyword-only, 'vector' is semantic-only and needs embeddings. In hybrid and vector modes, the semantic leg drops hits with cosine distance above 0.5 (cosine indexes only), so an unrelated query may return nothing", SEARCH_TEXT_MODES, 0},
    {"pdf_path", "string", "Path to PDF file (add_pdf_document)", NULL, 0},
    {"max_chunk_size", "number", "Maximum chunk size (add_chunked_text, add_pdf_document)", NULL, 0},
    {"overlap_size", "number", "Overlap between chunks (add_chunked_text, add_pdf_document)", NULL, 0},
    {"start_time", "number", "Unix start timestamp (search_by_time, optional, default: no lower bound). search_by_time returns documents newest first: use it, not search_text, for what was said recently or last time", NULL, 0},
    {"end_time", "number", "Unix end timestamp (search_by_time, optional, default: now)", NULL, 0},
    {"limit", "number", "Maximum results (search_by_time, default: 100; list_sessions, default: 20)", NULL, 0},
    {"session_id", "string", "A session as reported by list_sessions; 'legacy' selects documents with no session (search_by_time, search_text: filter; delete_session: the session to delete from this project's conversations)", NULL, 0},
    {"older_than_days", "number", "Sessions last active more than this many days ago (prune_sessions)", NULL, 0},
    {"include_legacy", "boolean", "Also prune the legacy session (prune_sessions, default: false)", NULL, 0},
    {"confirm", "boolean", "delete_session: required to delete the current session. prune_sessions: without it, only lists what would be deleted", NULL, 0},
};

/* Tool definitions table */
static const ToolDef VECTOR_DB_TOOLS[] = {
    {"vector_db", "Vector database operations: create/delete indices, add/update/delete/get vectors, search by vector/text/time, fetch documents by id, add text/chunked text/PDF documents. Use the 'operation' parameter to select the action.",
     VECTOR_DB_DISPATCH_PARAMS, sizeof(VECTOR_DB_DISPATCH_PARAMS) / sizeof(VECTOR_DB_DISPATCH_PARAMS[0]), execute_vector_db_dispatch},
};

#define VECTOR_DB_TOOL_COUNT (sizeof(VECTOR_DB_TOOLS) / sizeof(VECTOR_DB_TOOLS[0]))

static const OperationDispatchEntry VECTOR_DB_DISPATCH[] = {
    {"create_index",    execute_vector_db_create_index_tool_call},
    {"delete_index",    execute_vector_db_delete_index_tool_call},
    {"list_indices",    execute_vector_db_list_indices_tool_call},
    {"add_vector",      execute_vector_db_add_vector_tool_call},
    {"update_vector",   execute_vector_db_update_vector_tool_call},
    {"delete_vector",   execute_vector_db_delete_vector_tool_call},
    {"get_vector",      execute_vector_db_get_vector_tool_call},
    {"search",          execute_vector_db_search_tool_call},
    {"add_text",        execute_vector_db_add_text_tool_call},
    {"add_chunked_text", execute_vector_db_add_chunked_text_tool_call},
    {"add_pdf_document", execute_vector_db_add_pdf_document_tool_call},
    {"search_text",     execute_vector_db_search_text_tool_call},
    {"search_by_time",  execute_vector_db_search_by_time_tool_call},
    {"list_sessions",   execute_vector_db_list_sessions_tool_call},
    {"delete_session",  execute_vector_db_delete_session_tool_call},
    {"prune_sessions",  execute_vector_db_prune_sessions_tool_call},
    {"get_documents",   execute_vector_db_get_documents_tool_call},
};

int execute_vector_db_dispatch(const ToolCall *tool_call, ToolResult *result) {
    return dispatch_by_operation(tool_call, result, VECTOR_DB_DISPATCH,
        sizeof(VECTOR_DB_DISPATCH) / sizeof(VECTOR_DB_DISPATCH[0]));
}

int register_vector_db_tool(ToolRegistry *registry) {
    if (registry == NULL) {
        return -1;
    }
    g_services = registry->services;
    int registered = register_tools_from_defs(registry, VECTOR_DB_TOOLS, VECTOR_DB_TOOL_COUNT);
    return (registered == VECTOR_DB_TOOL_COUNT) ? 0 : -1;
}

int execute_vector_db_create_index_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    double dimension = extract_number_param(tool_call->arguments, "dimension", 0);
    double max_elements = extract_number_param(tool_call->arguments, "max_elements", 10000);
    double M = extract_number_param(tool_call->arguments, "M", 16);
    double ef_construction = extract_number_param(tool_call->arguments, "ef_construction", 200);
    char *metric = extract_string_param(tool_call->arguments, "metric");
    
    if (index_name == NULL || dimension <= 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        free(metric);
        return 0;
    }
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    if (db == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Failed to create vector database\"}");
        result->success = 0;
        free(index_name);
        free(metric);
        return 0;
    }
    
    index_config_t config = {
        .dimension = (size_t)dimension,
        .max_elements = (size_t)max_elements,
        .M = (size_t)M,
        .ef_construction = (size_t)ef_construction,
        .random_seed = 42,
        .metric = metric ? metric : "l2"
    };
    
    vector_db_error_t err = vector_db_create_index(db, index_name, &config);
    
    char response[512] = {0};
    if (err == VECTOR_DB_OK) {
        snprintf(response, sizeof(response), 
                "{\"success\": true, \"message\": \"Index '%s' created successfully\"}", 
                index_name);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"%s\"}", 
                vector_db_error_string(err));
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    free(index_name);
    free(metric);
    return 0;
}

int execute_vector_db_delete_index_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    if (index_name == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing index_name\"}");
        result->success = 0;
        return 0;
    }
    
    const char *conversation_index = conversation_tracker_index_name();
    char response[512] = {0};
    if (conversation_index != NULL && strcmp(index_name, conversation_index) == 0) {
        snprintf(response, sizeof(response),
                "{\"success\": false, \"error\": \"Refusing to delete this project's conversation index\"}");
        result->success = 0;
    } else if (document_store_delete_index(services_get_document_store(g_services), index_name) == 0) {
        snprintf(response, sizeof(response),
                "{\"success\": true, \"message\": \"Index '%s' deleted successfully\"}",
                index_name);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response),
                "{\"success\": false, \"error\": \"%s\"}",
                vector_db_error_string(VECTOR_DB_ERROR_INDEX_NOT_FOUND));
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    free(index_name);
    return 0;
}

bool vector_db_is_current_project_index(const char *name) {
    const char *memory_index = memory_tool_project_index();
    return strcmp(name, conversation_tracker_index_name()) == 0 ||
           (memory_index != NULL && memory_index[0] != '\0' && strcmp(name, memory_index) == 0);
}

static void add_timestamp_or_null(cJSON *item, const char *key, bool present, time_t value) {
    if (present) cJSON_AddNumberToObject(item, key, (double)value);
    else cJSON_AddNullToObject(item, key);
}

int execute_vector_db_list_indices_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;

    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;

    size_t count = 0;
    document_index_info_t *infos =
        document_store_list_indices(services_get_document_store(g_services), &count);

    cJSON *json = cJSON_CreateObject();
    cJSON *indices = cJSON_AddArrayToObject(json, "indices");
    if (json == NULL || indices == NULL) {
        cJSON_Delete(json);
        document_store_free_index_info(infos, count);
        result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        result->success = 0;
        return 0;
    }
    cJSON_AddBoolToObject(json, "success", cJSON_True);

    for (size_t i = 0; i < count; i++) {
        const document_index_info_t *info = &infos[i];
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) continue;
        cJSON_AddStringToObject(item, "name", info->name);
        cJSON_AddStringToObject(item, "kind", document_index_kind(info->name));
        cJSON_AddBoolToObject(item, "current_project", vector_db_is_current_project_index(info->name));
        cJSON_AddNumberToObject(item, "count", (double)info->count);
        cJSON_AddNumberToObject(item, "with_vectors", (double)info->with_vectors);
        add_timestamp_or_null(item, "first_timestamp", info->count > 0, info->first_timestamp);
        add_timestamp_or_null(item, "last_timestamp", info->count > 0, info->last_timestamp);
        cJSON_AddItemToArray(indices, item);
    }
    document_store_free_index_info(infos, count);

    result->result = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    result->success = result->result != NULL;
    return 0;
}

int execute_vector_db_add_vector_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    float *vector_data = NULL;
    size_t dimension = 0;
    
    if (index_name == NULL || extract_array_numbers(tool_call->arguments, "vector", &vector_data, &dimension) != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_t vec = {
        .data = vector_data,
        .dimension = dimension
    };
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    
    size_t label = vector_db_get_index_size(db, index_name);
    
    vector_db_error_t err = vector_db_add_vector(db, index_name, &vec, label);
    
    char response[512] = {0};
    if (err == VECTOR_DB_OK) {
        snprintf(response, sizeof(response), 
                "{\"success\": true, \"label\": %zu, \"message\": \"Vector added successfully\"}", 
                label);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"%s\"}", 
                vector_db_error_string(err));
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    free(vec.data);
    free(index_name);
    return 0;
}

int execute_vector_db_update_vector_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    double label = extract_number_param(tool_call->arguments, "label", -1);
    float *vector_data = NULL;
    size_t dimension = 0;
    
    if (index_name == NULL || label < 0 || extract_array_numbers(tool_call->arguments, "vector", &vector_data, &dimension) != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_t vec = {
        .data = vector_data,
        .dimension = dimension
    };
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    vector_db_error_t err = vector_db_update_vector(db, index_name, &vec, (size_t)label);
    
    char response[512] = {0};
    if (err == VECTOR_DB_OK) {
        snprintf(response, sizeof(response), 
                "{\"success\": true, \"message\": \"Vector updated successfully\"}");
        result->success = 1;
    } else {
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"%s\"}", 
                vector_db_error_string(err));
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    free(vec.data);
    free(index_name);
    return 0;
}

int execute_vector_db_delete_vector_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    double label = extract_number_param(tool_call->arguments, "label", -1);
    
    if (index_name == NULL || label < 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    vector_db_error_t err = vector_db_delete_vector(db, index_name, (size_t)label);
    
    char response[512] = {0};
    if (err == VECTOR_DB_OK) {
        snprintf(response, sizeof(response), 
                "{\"success\": true, \"message\": \"Vector deleted successfully\"}");
        result->success = 1;
    } else {
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"%s\"}", 
                vector_db_error_string(err));
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    free(index_name);
    return 0;
}

int execute_vector_db_get_vector_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    double label = extract_number_param(tool_call->arguments, "label", -1);
    
    if (index_name == NULL || label < 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    
    // Pre-allocate at a default dimension; vector_db_get_vector will update if needed
    size_t dimension = 512;
    vector_t vec = {
        .data = malloc(dimension * sizeof(float)),
        .dimension = dimension
    };
    
    if (vec.data == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_db_error_t err = vector_db_get_vector(db, index_name, (size_t)label, &vec);
    
    if (err == VECTOR_DB_OK) {
        cJSON* json = cJSON_CreateObject();
        if (json) {
            cJSON_AddBoolToObject(json, "success", cJSON_True);
            cJSON_AddNumberToObject(json, "label", (double)label);
            
            cJSON* vector_array = cJSON_CreateArray();
            if (vector_array) {
                for (size_t i = 0; i < vec.dimension; i++) {
                    cJSON* val = cJSON_CreateNumber((double)vec.data[i]);
                    if (val) {
                        cJSON_AddItemToArray(vector_array, val);
                    }
                }
                cJSON_AddItemToObject(json, "vector", vector_array);
            }
            
            result->result = cJSON_PrintUnformatted(json);
            cJSON_Delete(json);
            result->success = 1;
        } else {
            result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
            result->success = 0;
        }
    } else {
        char response[512] = {0};
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"%s\"}", 
                vector_db_error_string(err));
        result->result = safe_strdup(response);
        result->success = 0;
    }
    
    free(vec.data);
    free(index_name);
    return 0;
}

int execute_vector_db_search_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    float *query_data = NULL;
    size_t dimension = 0;
    double k = extract_number_param(tool_call->arguments, "k", 0);
    
    if (index_name == NULL || extract_array_numbers(tool_call->arguments, "query_vector", &query_data, &dimension) != 0 || k <= 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        return 0;
    }
    
    vector_t query = {
        .data = query_data,
        .dimension = dimension
    };
    
    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *db = vector_db_service_get_database(vdb_service);
    search_results_t *results = vector_db_search(db, index_name, &query, (size_t)k);
    
    if (results != NULL) {
        cJSON* json = cJSON_CreateObject();
        if (json) {
            cJSON_AddBoolToObject(json, "success", cJSON_True);
            
            cJSON* results_array = cJSON_CreateArray();
            if (results_array) {
                for (size_t i = 0; i < results->count; i++) {
                    cJSON* result_item = cJSON_CreateObject();
                    if (result_item) {
                        cJSON_AddNumberToObject(result_item, "label", (double)results->results[i].label);
                        cJSON_AddNumberToObject(result_item, "distance", results->results[i].distance);
                        cJSON_AddItemToArray(results_array, result_item);
                    }
                }
                cJSON_AddItemToObject(json, "results", results_array);
            }
            
            result->result = cJSON_PrintUnformatted(json);
            cJSON_Delete(json);
            result->success = 1;
        } else {
            result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
            result->success = 0;
        }
        
        vector_db_free_search_results(results);
    } else {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Search failed\"}");
        result->success = 0;
    }
    
    free(query.data);
    free(index_name);
    return 0;
}

int execute_vector_db_add_text_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    char *text = extract_string_param(tool_call->arguments, "text");
    char *metadata = extract_string_param(tool_call->arguments, "metadata");
    
    if (index_name == NULL || text == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        free(text);
        free(metadata);
        return 0;
    }
    
    document_store_t *doc_store = services_get_document_store(g_services);

    if (document_store_ensure_index(doc_store, index_name, implicit_index_dimension(), 10000) != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Failed to ensure index exists\"}");
        result->success = 0;
        free(index_name);
        free(text);
        free(metadata);
        return 0;
    }
    
    int64_t id = vector_db_service_add_text(g_services, index_name, text, "text", "api", metadata, NULL);

    char response[1024] = {0};
    if (id >= 0) {
        snprintf(response, sizeof(response), 
                "{\"success\": true, \"id\": %lld, \"message\": \"Text embedded and stored successfully\", \"text_preview\": \"%.50s...\"}", 
                (long long)id, text);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response), 
                "{\"success\": false, \"error\": \"Failed to store document\"}");
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    
    free(index_name);
    free(text);
    free(metadata);
    
    return 0;
}

int execute_vector_db_add_chunked_text_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    char *text = extract_string_param(tool_call->arguments, "text");
    double max_chunk_size = extract_number_param(tool_call->arguments, "max_chunk_size", 1000);
    double overlap_size = extract_number_param(tool_call->arguments, "overlap_size", 200);
    char *metadata = extract_string_param(tool_call->arguments, "metadata");
    
    if (index_name == NULL || text == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        free(text);
        free(metadata);
        return 0;
    }
    
    chunking_config_t config = chunker_get_default_config();
    config.max_chunk_size = (size_t)max_chunk_size;
    config.overlap_size = (size_t)overlap_size;
    
    chunking_result_t *chunks = chunk_document(text, &config);
    if (!chunks || chunks->error) {
        char error_response[512];
        snprintf(error_response, sizeof(error_response),
                "{\"success\": false, \"error\": \"Chunking failed: %s\"}", 
                chunks ? chunks->error : "Unknown error");
        result->result = safe_strdup(error_response);
        result->success = 0;
        free_chunking_result(chunks);
        free(index_name);
        free(text);
        free(metadata);
        return 0;
    }
    
    document_store_t *doc_store = services_get_document_store(g_services);

    if (document_store_ensure_index(doc_store, index_name, implicit_index_dimension(), 10000) != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Failed to ensure index exists\"}");
        result->success = 0;
        free_chunking_result(chunks);
        free(index_name);
        free(text);
        free(metadata);
        return 0;
    }

    size_t successful_chunks = 0;
    size_t failed_chunks = 0;

    for (size_t i = 0; i < chunks->chunks.count; i++) {
        int64_t add_result = vector_db_service_add_text(g_services, index_name,
                                                    chunks->chunks.data[i].text,
                                                    "chunk", "api", metadata, NULL);

        if (add_result >= 0) {
            successful_chunks++;
        } else {
            failed_chunks++;
        }
    }
    
    char response[1024] = {0};
    if (successful_chunks > 0) {
        snprintf(response, sizeof(response),
                "{\"success\": true, \"message\": \"Added %zu chunks successfully\", \"successful_chunks\": %zu, \"failed_chunks\": %zu, \"total_chunks\": %zu}",
                successful_chunks, successful_chunks, failed_chunks, chunks->chunks.count);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response),
                "{\"success\": false, \"error\": \"No chunks were successfully added\", \"failed_chunks\": %zu, \"total_chunks\": %zu}",
                failed_chunks, chunks->chunks.count);
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    
    free_chunking_result(chunks);
    free(index_name);
    free(text);
    free(metadata);
    
    return 0;
}

int execute_vector_db_add_pdf_document_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_string_param(tool_call->arguments, "index_name");
    char *pdf_path = extract_string_param(tool_call->arguments, "pdf_path");
    double max_chunk_size = extract_number_param(tool_call->arguments, "max_chunk_size", 1500);
    double overlap_size = extract_number_param(tool_call->arguments, "overlap_size", 300);
    
    if (index_name == NULL || pdf_path == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Missing required parameters\"}");
        result->success = 0;
        free(index_name);
        free(pdf_path);
        return 0;
    }
    
    if (pdf_extractor_init() != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Failed to initialize PDF extractor\"}");
        result->success = 0;
        free(index_name);
        free(pdf_path);
        return 0;
    }
    
    pdf_extraction_result_t *pdf_result = pdf_extract_text(pdf_path);
    if (!pdf_result || pdf_result->error) {
        char error_response[512];
        snprintf(error_response, sizeof(error_response),
                "{\"success\": false, \"error\": \"PDF extraction failed: %s\"}", 
                pdf_result ? pdf_result->error : "Unknown error");
        result->result = safe_strdup(error_response);
        result->success = 0;
        pdf_free_extraction_result(pdf_result);
        free(index_name);
        free(pdf_path);
        return 0;
    }
    
    chunking_config_t config = chunker_get_pdf_config();
    config.max_chunk_size = (size_t)max_chunk_size;
    config.overlap_size = (size_t)overlap_size;
    
    chunking_result_t *chunks = chunk_document(pdf_result->text, &config);
    if (!chunks || chunks->error) {
        char error_response[512];
        snprintf(error_response, sizeof(error_response),
                "{\"success\": false, \"error\": \"Chunking failed: %s\"}", 
                chunks ? chunks->error : "Unknown error");
        result->result = safe_strdup(error_response);
        result->success = 0;
        free_chunking_result(chunks);
        pdf_free_extraction_result(pdf_result);
        free(index_name);
        free(pdf_path);
        return 0;
    }
    
    document_store_t *doc_store = services_get_document_store(g_services);

    if (document_store_ensure_index(doc_store, index_name, implicit_index_dimension(), 10000) != 0) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Failed to ensure index exists\"}");
        result->success = 0;
        free_chunking_result(chunks);
        pdf_free_extraction_result(pdf_result);
        free(index_name);
        free(pdf_path);
        return 0;
    }
    
    size_t successful_chunks = 0;
    size_t failed_chunks = 0;
    
    for (size_t i = 0; i < chunks->chunks.count; i++) {
        char metadata_json[512];
        snprintf(metadata_json, sizeof(metadata_json),
                "{\"source\": \"pdf\", \"file\": \"%s\", \"page_count\": %d}",
                pdf_path, pdf_result->page_count);

        int64_t add_result = vector_db_service_add_text(g_services, index_name,
                                                    chunks->chunks.data[i].text,
                                                    "pdf_chunk", "pdf", metadata_json, NULL);

        if (add_result >= 0) {
            successful_chunks++;
        } else {
            failed_chunks++;
        }
    }

    char response[1024] = {0};
    if (successful_chunks > 0) {
        snprintf(response, sizeof(response),
                "{\"success\": true, \"message\": \"Processed PDF and added %zu chunks successfully\", \"successful_chunks\": %zu, \"failed_chunks\": %zu, \"total_chunks\": %zu, \"pdf_pages\": %d}",
                successful_chunks, successful_chunks, failed_chunks, chunks->chunks.count, pdf_result->page_count);
        result->success = 1;
    } else {
        snprintf(response, sizeof(response),
                "{\"success\": false, \"error\": \"No chunks were successfully added from PDF\", \"failed_chunks\": %zu, \"total_chunks\": %zu, \"pdf_pages\": %d}",
                failed_chunks, chunks->chunks.count, pdf_result->page_count);
        result->success = 0;
    }
    
    result->result = safe_strdup(response);
    
    free_chunking_result(chunks);
    pdf_free_extraction_result(pdf_result);
    free(index_name);
    free(pdf_path);
    
    return 0;
}

static int parse_search_mode(const char *mode, search_mode_t *out) {
    if (mode == NULL || strcmp(mode, "hybrid") == 0) *out = SEARCH_MODE_HYBRID;
    else if (strcmp(mode, "fts") == 0) *out = SEARCH_MODE_FTS;
    else if (strcmp(mode, "vector") == 0) *out = SEARCH_MODE_VECTOR;
    else return -1;
    return 0;
}

static char *extract_conversation_index_param(const char *arguments) {
    char *index_name = extract_string_param(arguments, "index_name");
    return index_name != NULL ? index_name : safe_strdup(conversation_tracker_index_name());
}

int execute_vector_db_search_text_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    
    char *index_name = extract_conversation_index_param(tool_call->arguments);
    char *query_text = extract_string_param(tool_call->arguments, "query");
    char *mode_name = extract_string_param(tool_call->arguments, "mode");
    char *session_id = extract_string_param(tool_call->arguments, "session_id");
    double k = extract_number_param(tool_call->arguments, "k", 5);
    search_mode_t mode = SEARCH_MODE_HYBRID;
    const char *error = NULL;

    if (index_name == NULL || query_text == NULL) {
        error = "{\"success\": false, \"error\": \"Missing required query\"}";
    } else if (parse_search_mode(mode_name, &mode) != 0) {
        error = "{\"success\": false, \"error\": \"Invalid mode: use 'hybrid', 'fts' or 'vector'\"}";
    } else if (mode == SEARCH_MODE_VECTOR &&
               !embeddings_service_is_configured(services_get_embeddings(g_services))) {
        error = "{\"success\": false, \"error\": \"Embeddings service not configured: mode 'vector' is unavailable; use 'hybrid' or 'fts'\"}";
    }

    if (error != NULL) {
        result->result = safe_strdup(error);
        result->success = 0;
        free(index_name);
        free(query_text);
        free(mode_name);
        free(session_id);
        return 0;
    }
    
    document_search_results_t *search_results =
        vector_db_service_search_text(g_services, index_name, query_text, (size_t)k, mode, session_id);
    
    if (search_results != NULL) {
        result->result = document_results_to_json(search_results);
        result->success = result->result ? 1 : 0;
        if (!result->result) {
            result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        }
        document_store_free_results(search_results);
    } else {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Search failed or no results found\"}");
        result->success = 0;
    }

    free(index_name);
    free(query_text);
    free(mode_name);
    free(session_id);
    return 0;
}

int execute_vector_db_search_by_time_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;

    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;

    char *index_name = extract_conversation_index_param(tool_call->arguments);
    double start_time = extract_number_param(tool_call->arguments, "start_time", 0);
    double end_time = extract_number_param(tool_call->arguments, "end_time", time(NULL));
    double limit = extract_number_param(tool_call->arguments, "limit", 100);
    char *session_id = extract_string_param(tool_call->arguments, "session_id");

    if (index_name == NULL) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        result->success = 0;
        free(session_id);
        return 0;
    }

    document_store_t *doc_store = services_get_document_store(g_services);
    document_search_results_t *search_results = document_store_search_by_time(doc_store, index_name,
                                                                             (time_t)start_time, (time_t)end_time, (size_t)limit, session_id);

    if (search_results != NULL) {
        result->result = document_results_to_json(search_results);
        result->success = result->result ? 1 : 0;
        if (!result->result) {
            result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        }
        document_store_free_results(search_results);
    } else {
        result->result = safe_strdup("{\"success\": false, \"error\": \"No documents found in time range\"}");
        result->success = 0;
    }

    free(index_name);
    free(session_id);
    return 0;
}
#define LIST_SESSIONS_DEFAULT_LIMIT 20

int execute_vector_db_list_sessions_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;

    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;

    char *requested = extract_string_param(tool_call->arguments, "index_name");
    double limit = extract_number_param(tool_call->arguments, "limit", LIST_SESSIONS_DEFAULT_LIMIT);
    const char *index_name = requested != NULL ? requested : conversation_tracker_index_name();

    size_t count = 0;
    document_session_t *sessions = document_store_list_sessions(
        services_get_document_store(g_services), index_name, limit > 0 ? (size_t)limit : 0, &count);

    cJSON *json = cJSON_CreateObject();
    cJSON *array = cJSON_AddArrayToObject(json, "sessions");
    if (json == NULL || array == NULL) {
        cJSON_Delete(json);
        document_store_free_sessions(sessions, count);
        free(requested);
        result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        result->success = 0;
        return 0;
    }
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "index_name", index_name);

    const char *current = conversation_tracker_session_id();
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) continue;
        cJSON_AddStringToObject(item, "session_id", sessions[i].session_id);
        cJSON_AddNumberToObject(item, "first_timestamp", (double)sessions[i].first_timestamp);
        cJSON_AddNumberToObject(item, "last_timestamp", (double)sessions[i].last_timestamp);
        cJSON_AddNumberToObject(item, "message_count", (double)sessions[i].message_count);
        cJSON_AddNumberToObject(item, "content_bytes", (double)sessions[i].content_bytes);
        cJSON_AddNumberToObject(item, "with_vectors", (double)sessions[i].with_vectors);
        cJSON_AddBoolToObject(item, "current", current != NULL && strcmp(current, sessions[i].session_id) == 0);
        if (sessions[i].preview != NULL) cJSON_AddStringToObject(item, "preview", sessions[i].preview);
        else cJSON_AddNullToObject(item, "preview");
        cJSON_AddItemToArray(array, item);
    }
    document_store_free_sessions(sessions, count);
    free(requested);

    result->result = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    result->success = result->result != NULL;
    return 0;
}

static bool bool_param(const char *arguments, const char *name) {
    cJSON *args = cJSON_Parse(arguments);
    bool value = cJSON_IsTrue(cJSON_GetObjectItem(args, name));
    cJSON_Delete(args);
    return value;
}

static void finish_json(ToolResult *result, cJSON *json, bool success) {
    cJSON_AddBoolToObject(json, "success", success);
    result->result = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    result->success = success && result->result != NULL;
}

static void fail_with(ToolResult *result, const char *error) {
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "error", error);
    finish_json(result, json, false);
}

/* Session deletion is limited to this project's conversation index. */
int execute_vector_db_delete_session_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;

    const char *index_name = conversation_tracker_index_name();
    char *session_id = extract_string_param(tool_call->arguments, "session_id");
    if (session_id == NULL) {
        fail_with(result, "Missing session_id");
        return 0;
    }
    const char *current = conversation_tracker_session_id();
    bool is_current = current != NULL && strcmp(current, session_id) == 0;
    if (is_current && !bool_param(tool_call->arguments, "confirm")) {
        fail_with(result, "This is the current session; pass confirm: true to delete it");
        free(session_id);
        return 0;
    }

    int deleted = document_store_delete_session(services_get_document_store(g_services),
                                                index_name, session_id);
    if (deleted <= 0) {
        fail_with(result, deleted < 0 ? "Failed to delete session" : "No messages in that session");
        free(session_id);
        return 0;
    }

    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "index_name", index_name);
    cJSON_AddStringToObject(json, "session_id", session_id);
    cJSON_AddNumberToObject(json, "deleted", deleted);
    if (is_current) {
        cJSON_AddStringToObject(json, "warning", "Deleted the current session's stored messages");
    }
    finish_json(result, json, true);
    free(session_id);
    return 0;
}

/* Never prunes the current session; legacy only on request, since its rows predate session ids. */
int execute_vector_db_prune_sessions_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;
    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;

    double days = extract_number_param(tool_call->arguments, "older_than_days", 0);
    if (!(days > 0)) {
        fail_with(result, "older_than_days must be greater than 0");
        return 0;
    }
    bool include_legacy = bool_param(tool_call->arguments, "include_legacy");
    bool confirm = bool_param(tool_call->arguments, "confirm");
    const char *index_name = conversation_tracker_index_name();
    const char *current = conversation_tracker_session_id();
    time_t cutoff = time(NULL) - (time_t)(days * 86400);

    document_store_t *store = services_get_document_store(g_services);
    size_t count = 0;
    document_session_t *sessions = document_store_list_sessions(store, index_name, 0, &count);

    cJSON *json = cJSON_CreateObject();
    cJSON *array = cJSON_AddArrayToObject(json, "sessions");
    cJSON_AddStringToObject(json, "index_name", index_name);
    double deleted_messages = 0;
    for (size_t i = 0; i < count; i++) {
        const document_session_t *s = &sessions[i];
        bool legacy = strcmp(s->session_id, DOCUMENT_STORE_LEGACY_SESSION) == 0;
        if (s->last_timestamp >= cutoff || (legacy && !include_legacy) ||
            (current != NULL && strcmp(current, s->session_id) == 0)) {
            continue;
        }
        if (confirm) {
            int deleted = document_store_delete_session(store, index_name, s->session_id);
            if (deleted <= 0) continue;
            deleted_messages += deleted;
        }
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "session_id", s->session_id);
        cJSON_AddNumberToObject(item, "message_count", (double)s->message_count);
        cJSON_AddNumberToObject(item, "content_bytes", (double)s->content_bytes);
        cJSON_AddNumberToObject(item, "last_timestamp", (double)s->last_timestamp);
        cJSON_AddItemToArray(array, item);
    }
    document_store_free_sessions(sessions, count);

    if (confirm) {
        cJSON_AddNumberToObject(json, "deleted_messages", deleted_messages);
    } else {
        cJSON_AddBoolToObject(json, "preview", 1);
        cJSON_AddStringToObject(json, "message", "Nothing deleted; pass confirm: true to delete these sessions");
    }
    finish_json(result, json, true);
    return 0;
}


/* cJSON numbers are doubles, so only ids that round-trip exactly are accepted. */
static bool parse_document_id(const cJSON *item, size_t *out) {
    if (!cJSON_IsNumber(item) || item->valuedouble < 0) return false;
    size_t id = (size_t)item->valuedouble;
    if ((double)id != item->valuedouble) return false;
    *out = id;
    return true;
}

int execute_vector_db_get_documents_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) return -1;

    result->tool_call_id = safe_strdup(tool_call->id);
    if (result->tool_call_id == NULL) return -1;
    result->success = 0;

    cJSON *args = cJSON_Parse(tool_call->arguments);
    const char *requested = cJSON_GetStringValue(cJSON_GetObjectItem(args, "index_name"));
    const char *index_name = requested != NULL ? requested : conversation_tracker_index_name();
    const cJSON *ids = cJSON_GetObjectItem(args, "ids");
    const cJSON *item = NULL;
    bool ids_valid = cJSON_IsArray(ids);
    cJSON_ArrayForEach(item, ids) {
        size_t id = 0;
        if (!parse_document_id(item, &id)) ids_valid = false;
    }
    if (!ids_valid) {
        result->result = safe_strdup("{\"success\": false, \"error\": \"get_documents needs ids, an array of non-negative integer ids\"}");
        cJSON_Delete(args);
        return 0;
    }

    cJSON *json = cJSON_CreateObject();
    cJSON *documents = cJSON_AddArrayToObject(json, "documents");
    cJSON *missing = cJSON_AddArrayToObject(json, "missing");
    if (json == NULL || documents == NULL || missing == NULL) {
        cJSON_Delete(json);
        cJSON_Delete(args);
        result->result = safe_strdup("{\"success\": false, \"error\": \"Memory allocation failed\"}");
        return 0;
    }
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "index_name", index_name);

    document_store_t *store = services_get_document_store(g_services);
    cJSON_ArrayForEach(item, ids) {
        size_t id = 0;
        parse_document_id(item, &id);
        document_t *doc = document_store_get(store, index_name, id);
        cJSON *target = doc != NULL ? documents : missing;
        cJSON *entry = doc != NULL ? document_to_json(doc) : cJSON_CreateNumber((double)id);
        document_store_free_document(doc);
        if (entry != NULL) cJSON_AddItemToArray(target, entry);
    }
    cJSON_Delete(args);

    result->result = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    result->success = result->result != NULL;
    return 0;
}
