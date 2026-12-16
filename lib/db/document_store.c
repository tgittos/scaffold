#define LOG_MODULE     LOG_MOD_DB
#define LOG_MODULE_STR "db"
#include "../util/log.h"
#include "document_store.h"
#include "sqlite_dal.h"
#include "vector_db_service.h"
#include "../util/app_home.h"
#include "../services/services.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <ctype.h>
#include <limits.h>
#include <cJSON.h>

PTRARRAY_DEFINE(DocumentArray, document_t)
DARRAY_DEFINE(DocumentResultArray, document_result_t)

struct document_store {
    sqlite_dal_t* dal;
    vector_db_t* vector_db;
};

static Services* g_services = NULL;

void document_store_set_services(Services* services) {
    g_services = services;
}

/* documents_fts is an external-content FTS5 table over documents.content;
 * the triggers are what keep it in sync. */
static const char* SCHEMA_SQL =
    "CREATE TABLE IF NOT EXISTS document_indexes ("
    "    name TEXT PRIMARY KEY,"
    "    next_id INTEGER NOT NULL,"
    "    created_at INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS documents ("
    "    rowid INTEGER PRIMARY KEY,"
    "    index_name TEXT NOT NULL,"
    "    id INTEGER NOT NULL,"
    "    content TEXT NOT NULL,"
    "    type TEXT,"
    "    source TEXT,"
    "    timestamp INTEGER NOT NULL,"
    "    session_id TEXT,"
    "    metadata_json TEXT,"
    "    has_vector INTEGER NOT NULL DEFAULT 0,"
    "    UNIQUE (index_name, id)"
    ");"
    "CREATE INDEX IF NOT EXISTS documents_by_time ON documents(index_name, timestamp);"
    "CREATE INDEX IF NOT EXISTS documents_by_session ON documents(index_name, session_id, timestamp);"
    "CREATE VIRTUAL TABLE IF NOT EXISTS documents_fts USING fts5("
    "    content, content='documents', content_rowid='rowid');"
    "CREATE TRIGGER IF NOT EXISTS documents_fts_insert AFTER INSERT ON documents BEGIN"
    "    INSERT INTO documents_fts(rowid, content) VALUES (new.rowid, new.content);"
    " END;"
    "CREATE TRIGGER IF NOT EXISTS documents_fts_delete AFTER DELETE ON documents BEGIN"
    "    INSERT INTO documents_fts(documents_fts, rowid, content)"
    "        VALUES ('delete', old.rowid, old.content);"
    " END;"
    "CREATE TRIGGER IF NOT EXISTS documents_fts_update AFTER UPDATE OF content ON documents BEGIN"
    "    INSERT INTO documents_fts(documents_fts, rowid, content)"
    "        VALUES ('delete', old.rowid, old.content);"
    "    INSERT INTO documents_fts(rowid, content) VALUES (new.rowid, new.content);"
    " END;";

#define DOCUMENT_COLUMNS "id, content, type, source, timestamp, metadata_json, session_id"

#define INSERT_DOCUMENT_SQL \
    "INTO documents (index_name, id, content, type, source, timestamp, metadata_json, has_vector, session_id) " \
    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);"

/* Binds parameter N to the session filter; NULL matches every row. */
#define SESSION_FILTER(n) \
    " AND (?" #n " IS NULL OR COALESCE(session_id, '" DOCUMENT_STORE_LEGACY_SESSION "') = ?" #n ")"

static bool session_matches(const document_t* doc, const char* session_id) {
    if (session_id == NULL) return true;
    const char* own = doc->session_id != NULL ? doc->session_id : DOCUMENT_STORE_LEGACY_SESSION;
    return strcmp(own, session_id) == 0;
}

typedef struct {
    const char* index_name;
    int64_t id;
} BindIndexId;

static int bind_index_id(sqlite3_stmt* stmt, void* data) {
    BindIndexId* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->id);
    return 0;
}

static void bind_optional_text(sqlite3_stmt* stmt, int col, const char* value) {
    if (value != NULL) sqlite3_bind_text(stmt, col, value, -1, SQLITE_STATIC);
    else sqlite3_bind_null(stmt, col);
}

static int column_strdup(sqlite3_stmt* stmt, int col, char** out) {
    const unsigned char* text = sqlite3_column_text(stmt, col);
    *out = text != NULL ? strdup((const char*)text) : NULL;
    return (text != NULL && *out == NULL) ? -1 : 0;
}

static void* map_document(sqlite3_stmt* stmt, void* user_data) {
    (void)user_data;
    document_t* doc = calloc(1, sizeof(document_t));
    if (doc == NULL) return NULL;

    doc->id = (size_t)sqlite3_column_int64(stmt, 0);
    doc->timestamp = (time_t)sqlite3_column_int64(stmt, 4);
    if (column_strdup(stmt, 1, &doc->content) != 0 || doc->content == NULL ||
        column_strdup(stmt, 2, &doc->type) != 0 ||
        column_strdup(stmt, 3, &doc->source) != 0 ||
        column_strdup(stmt, 5, &doc->metadata_json) != 0 ||
        column_strdup(stmt, 6, &doc->session_id) != 0) {
        document_store_free_document(doc);
        return NULL;
    }
    return doc;
}

static void free_document_item(void* item) {
    document_store_free_document(item);
}

static void* map_int64(sqlite3_stmt* stmt, void* user_data) {
    (void)user_data;
    int64_t* value = malloc(sizeof(int64_t));
    if (value != NULL) *value = sqlite3_column_int64(stmt, 0);
    return value;
}

/* Runs one statement on a handle whose dal lock the caller holds. */
static int step_done(sqlite3* db, const char* sql,
                     sqlite_param_binder_t binder, void* binder_data) {
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    if (binder != NULL) binder(stmt, binder_data);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

typedef struct {
    const char* index_name;
    int64_t next_id;
} BindNextId;

static int bind_next_id(sqlite3_stmt* stmt, void* data) {
    BindNextId* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->next_id);
    sqlite3_bind_int64(stmt, 3, (int64_t)time(NULL));
    return 0;
}

/* next_id only ever grows. */
static int raise_next_id(sqlite3* db, const char* index_name, int64_t next_id) {
    BindNextId b = {index_name, next_id};
    return step_done(db,
        "INSERT INTO document_indexes (name, next_id, created_at) VALUES (?1, ?2, ?3) "
        "ON CONFLICT(name) DO UPDATE SET next_id = MAX(next_id, excluded.next_id);",
        bind_next_id, &b);
}

static int64_t stored_next_id(sqlite3* db, const char* index_name) {
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT next_id FROM document_indexes WHERE name = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, index_name, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int64_t next_id = 0;
    if (rc == SQLITE_ROW) next_id = sqlite3_column_int64(stmt, 0);
    else if (rc != SQLITE_DONE) next_id = -1;
    sqlite3_finalize(stmt);
    return next_id;
}

typedef struct {
    const char* index_name;
    int64_t id;
    const char* content;
    const char* type;
    const char* source;
    int64_t timestamp;
    const char* metadata_json;
    int has_vector;
    const char* session_id;
} BindDocumentRow;

static int bind_document_row(sqlite3_stmt* stmt, void* data) {
    BindDocumentRow* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->id);
    sqlite3_bind_text(stmt, 3, b->content, -1, SQLITE_STATIC);
    bind_optional_text(stmt, 4, b->type);
    bind_optional_text(stmt, 5, b->source);
    sqlite3_bind_int64(stmt, 6, b->timestamp);
    bind_optional_text(stmt, 7, b->metadata_json);
    sqlite3_bind_int(stmt, 8, b->has_vector);
    bind_optional_text(stmt, 9, b->session_id);
    return 0;
}

static bool vector_present(document_store_t* store, const char* index_name, size_t id) {
    vector_t vec = {.data = NULL, .dimension = 0};
    bool present = vector_db_get_vector(store->vector_db, index_name, id, &vec) == VECTOR_DB_OK;
    free(vec.data);
    return present;
}

/* ---- Legacy JSON import ---- */

static char* read_text_file(const char* path) {
    FILE* file = fopen(path, "r");
    if (file == NULL) return NULL;

    char* buffer = NULL;
    long size = -1;
    if (fseek(file, 0, SEEK_END) == 0) size = ftell(file);
    if (size >= 0 && fseek(file, 0, SEEK_SET) == 0) {
        buffer = malloc((size_t)size + 1);
        if (buffer != NULL) {
            size_t n = fread(buffer, 1, (size_t)size, file);
            buffer[n] = '\0';
        }
    }
    fclose(file);
    return buffer;
}

static bool parse_doc_filename(const char* name, size_t* out_id) {
    int consumed = 0;
    if (sscanf(name, "doc_%zu.json%n", out_id, &consumed) != 1) return false;
    return consumed > 0 && name[consumed] == '\0';
}

static int collect_doc_ids(const char* dir_path, size_t** out_ids, size_t* out_count) {
    *out_ids = NULL;
    *out_count = 0;
    DIR* dir = opendir(dir_path);
    if (dir == NULL) return -1;

    size_t capacity = 0;
    struct dirent* entry;
    int rc = 0;
    while ((entry = readdir(dir)) != NULL) {
        size_t id;
        if (!parse_doc_filename(entry->d_name, &id)) continue;
        if (*out_count == capacity) {
            capacity = capacity == 0 ? 64 : capacity * 2;
            size_t* grown = realloc(*out_ids, capacity * sizeof(size_t));
            if (grown == NULL) { rc = -1; break; }
            *out_ids = grown;
        }
        (*out_ids)[(*out_count)++] = id;
    }
    closedir(dir);
    if (rc != 0) {
        free(*out_ids);
        *out_ids = NULL;
        *out_count = 0;
    }
    return rc;
}

static int import_doc_file(document_store_t* store, sqlite3* db, const char* index_name,
                           const char* path, size_t id) {
    char* text = read_text_file(path);
    cJSON* json = text != NULL ? cJSON_Parse(text) : NULL;
    free(text);
    if (json == NULL) return -1;

    cJSON* content = cJSON_GetObjectItem(json, "content");
    cJSON* timestamp = cJSON_GetObjectItem(json, "timestamp");
    if (!cJSON_IsString(content) || !cJSON_IsNumber(timestamp)) {
        cJSON_Delete(json);
        return -1;
    }

    cJSON* metadata = cJSON_GetObjectItem(json, "metadata");
    char* metadata_json = metadata != NULL ? cJSON_PrintUnformatted(metadata) : NULL;
    if (metadata != NULL && metadata_json == NULL) {
        cJSON_Delete(json);
        return -1;
    }

    BindDocumentRow row = {
        .index_name = index_name,
        .id = (int64_t)id,
        .content = cJSON_GetStringValue(content),
        .type = cJSON_GetStringValue(cJSON_GetObjectItem(json, "type")),
        .source = cJSON_GetStringValue(cJSON_GetObjectItem(json, "source")),
        .timestamp = (int64_t)timestamp->valuedouble,
        .metadata_json = metadata_json,
        .has_vector = vector_present(store, index_name, id) ? 1 : 0,
    };
    int rc = step_done(db, "INSERT OR IGNORE " INSERT_DOCUMENT_SQL, bind_document_row, &row);

    free(metadata_json);
    cJSON_Delete(json);
    return rc;
}

typedef struct {
    const char* index_name;
    const char* ids_json;
} BindImportedIds;

static int bind_imported_ids(sqlite3_stmt* stmt, void* data) {
    BindImportedIds* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, b->ids_json, -1, SQLITE_STATIC);
    return 0;
}

static int64_t count_present_ids(document_store_t* store, const char* index_name,
                                 const size_t* ids, size_t count) {
    cJSON* array = cJSON_CreateArray();
    if (array == NULL) return -1;
    for (size_t i = 0; i < count; i++) {
        cJSON_AddItemToArray(array, cJSON_CreateNumber((double)ids[i]));
    }
    char* ids_json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (ids_json == NULL) return -1;

    BindImportedIds b = {index_name, ids_json};
    int64_t* found = sqlite_dal_query_one_p(store->dal,
        "SELECT COUNT(*) FROM documents WHERE index_name = ?1 "
        "AND id IN (SELECT value FROM json_each(?2));",
        bind_imported_ids, &b, map_int64, NULL);
    free(ids_json);

    int64_t result = found != NULL ? *found : -1;
    free(found);
    return result;
}

/* All files of an index go in one transaction. The files are deleted only
 * once that transaction has committed and every parsed id is present. */
static void import_legacy_index(document_store_t* store, const char* index_name,
                                const char* dir_path) {
    size_t* ids = NULL;
    size_t count = 0;
    if (collect_doc_ids(dir_path, &ids, &count) != 0) {
        LOG_ERROR("Legacy import of %s: cannot list %s", index_name, dir_path);
        return;
    }

    size_t path_len = strlen(dir_path) + 64;
    char* path = malloc(path_len);
    if (path == NULL) {
        free(ids);
        return;
    }

    sqlite_dal_lock(store->dal);
    sqlite3* db = sqlite_dal_get_db(store->dal);
    int rc = sqlite_dal_exec_unlocked(store->dal, "BEGIN IMMEDIATE;");
    int64_t max_id = -1;
    for (size_t i = 0; rc == 0 && i < count; i++) {
        snprintf(path, path_len, "%s/doc_%zu.json", dir_path, ids[i]);
        rc = import_doc_file(store, db, index_name, path, ids[i]);
        if (rc != 0) LOG_ERROR("Legacy import of %s: cannot import %s", index_name, path);
        if ((int64_t)ids[i] > max_id) max_id = (int64_t)ids[i];
    }
    if (rc == 0) {
        int64_t hnsw_count = (int64_t)vector_db_get_index_size(store->vector_db, index_name);
        rc = raise_next_id(db, index_name, max_id + 1 > hnsw_count ? max_id + 1 : hnsw_count);
    }
    if (rc == 0) rc = sqlite_dal_commit_unlocked(store->dal);
    if (rc != 0) sqlite_dal_rollback_unlocked(store->dal);
    sqlite_dal_unlock(store->dal);

    if (rc == 0) {
        int64_t present = count_present_ids(store, index_name, ids, count);
        if (present != (int64_t)count) {
            LOG_ERROR("Legacy import of %s: %lld of %zu rows present; keeping %s",
                      index_name, (long long)present, count, dir_path);
            rc = -1;
        }
    } else {
        LOG_ERROR("Legacy import of %s failed; keeping %s", index_name, dir_path);
    }

    if (rc == 0) {
        for (size_t i = 0; i < count; i++) {
            snprintf(path, path_len, "%s/doc_%zu.json", dir_path, ids[i]);
            if (unlink(path) != 0) {
                LOG_WARN("Legacy import of %s: cannot delete %s", index_name, path);
            }
        }
        rmdir(dir_path);
    }

    free(path);
    free(ids);
}

/* rmdir only succeeds on empty directories, so a metadata file is never lost. */
static void remove_empty_legacy_metadata_dir(void) {
    char* root = app_home_path("metadata");
    if (root == NULL) return;

    DIR* dir = opendir(root);
    if (dir != NULL) {
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] == '.') continue;
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
            rmdir(path);
        }
        closedir(dir);
        rmdir(root);
    }
    free(root);
}

static void import_legacy_documents(document_store_t* store) {
    char* root = app_home_path("documents");
    if (root == NULL) return;

    DIR* dir = opendir(root);
    if (dir == NULL) {
        free(root);
        return;
    }

    size_t path_len = strlen(root) + 512;
    char* path = malloc(path_len);
    struct dirent* entry;
    while (path != NULL && (entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        snprintf(path, path_len, "%s/%s", root, entry->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            import_legacy_index(store, entry->d_name, path);
        }
    }
    closedir(dir);
    rmdir(root);
    free(path);
    free(root);
}

/* ---- Store lifecycle ---- */

document_store_t* document_store_create(sqlite_dal_t* dal) {
    if (dal == NULL) return NULL;
    if (sqlite_dal_apply_schema(dal, SCHEMA_SQL) != 0) {
        LOG_ERROR("Failed to apply document store schema");
        return NULL;
    }

    document_store_t* store = calloc(1, sizeof(document_store_t));
    if (store == NULL) return NULL;

    store->dal = sqlite_dal_retain(dal);
    store->vector_db = vector_db_service_get_database(services_get_vector_db(g_services));

    import_legacy_documents(store);
    remove_empty_legacy_metadata_dir();
    return store;
}

void document_store_destroy(document_store_t* store) {
    if (store == NULL) return;
    sqlite_dal_destroy(store->dal);
    free(store);
}

int document_store_delete_index(document_store_t* store, const char* index_name) {
    if (store == NULL || index_name == NULL) return -1;

    int rows = sqlite_dal_exec_p(store->dal, "DELETE FROM documents WHERE index_name = ?;",
                                 bind_text1, &(BindText1){index_name});
    int registered = sqlite_dal_exec_p(store->dal, "DELETE FROM document_indexes WHERE name = ?;",
                                       bind_text1, &(BindText1){index_name});
    int had_vectors = store->vector_db != NULL &&
                      vector_db_delete_index(store->vector_db, index_name) == VECTOR_DB_OK;

    return rows > 0 || registered > 0 || had_vectors ? 0 : -1;
}

/* ---- Documents ---- */

static int64_t insert_new_document(document_store_t* store, const char* index_name,
                                   const char* content, const char* type,
                                   const char* source, const char* metadata_json,
                                   const char* session_id) {
    sqlite_dal_lock(store->dal);
    sqlite3* db = sqlite_dal_get_db(store->dal);
    int64_t id = -1;

    if (sqlite_dal_exec_unlocked(store->dal, "BEGIN IMMEDIATE;") == 0) {
        /* The vector index can hold labels the table never saw (a vector index
         * loaded from disk next to a fresh table), so ids start past it too. */
        int64_t next_id = stored_next_id(db, index_name);
        int64_t hnsw_count = (int64_t)vector_db_get_index_size(store->vector_db, index_name);
        int64_t candidate = next_id > hnsw_count ? next_id : hnsw_count;

        BindDocumentRow row = {
            .index_name = index_name,
            .id = candidate,
            .content = content,
            .type = type != NULL ? type : "text",
            .source = source != NULL ? source : "api",
            .timestamp = (int64_t)time(NULL),
            .metadata_json = metadata_json,
            .has_vector = 0,
            .session_id = session_id,
        };
        if (next_id >= 0 &&
            raise_next_id(db, index_name, candidate + 1) == 0 &&
            step_done(db, "INSERT " INSERT_DOCUMENT_SQL, bind_document_row, &row) == 0 &&
            sqlite_dal_commit_unlocked(store->dal) == 0) {
            id = candidate;
        } else {
            sqlite_dal_rollback_unlocked(store->dal);
        }
    }

    sqlite_dal_unlock(store->dal);
    return id;
}

int64_t document_store_add(document_store_t* store, const char* index_name,
                           const char* content, const float* embedding,
                           size_t embedding_dim, const char* type,
                           const char* source, const char* metadata_json,
                           const char* session_id) {
    if (store == NULL || index_name == NULL || content == NULL) return -1;

    int64_t id = insert_new_document(store, index_name, content, type, source, metadata_json,
                                     session_id);
    if (id < 0 || embedding == NULL) return id;

    vector_t vec = {.data = (float*)embedding, .dimension = embedding_dim};
    vector_db_error_t err = vector_db_add_vector(store->vector_db, index_name, &vec, (size_t)id);
    if (err != VECTOR_DB_OK) {
        LOG_WARN("Document %s/%lld stored without a vector (error %d)",
                 index_name, (long long)id, (int)err);
        return id;
    }

    sqlite_dal_exec_p(store->dal,
                      "UPDATE documents SET has_vector = 1 WHERE index_name = ? AND id = ?;",
                      bind_index_id, &(BindIndexId){index_name, id});
    return id;
}

static document_t* load_document(document_store_t* store, const char* index_name, size_t id) {
    BindIndexId b = {index_name, (int64_t)id};
    return sqlite_dal_query_one_p(store->dal,
        "SELECT " DOCUMENT_COLUMNS " FROM documents WHERE index_name = ? AND id = ?;",
        bind_index_id, &b, map_document, NULL);
}

#define CANDIDATE_POOL_PER_RESULT 4
#define CANDIDATE_POOL_MIN 20

static size_t candidate_pool(size_t k) {
    size_t pool = k * CANDIDATE_POOL_PER_RESULT;
    return pool < CANDIDATE_POOL_MIN ? CANDIDATE_POOL_MIN : pool;
}

static void attach_embedding(document_store_t* store, const char* index_name, document_t* doc) {
    vector_t vec = {.data = NULL, .dimension = 0};
    if (vector_db_get_vector(store->vector_db, index_name, doc->id, &vec) == VECTOR_DB_OK) {
        doc->embedding = vec.data;
        doc->embedding_dim = vec.dimension;
    } else {
        free(vec.data);
    }
}

document_search_results_t* document_store_search(document_store_t* store,
                                                 const char* index_name,
                                                 const float* query_embedding,
                                                 size_t embedding_dim,
                                                 size_t k,
                                                 const char* session_id) {
    if (store == NULL || index_name == NULL || query_embedding == NULL) return NULL;

    /* ponytail: post-filtered pool; a session holding a small share of a large
     * index can return fewer than k. Filter inside hnswlib if that bites. */
    size_t neighbours = session_id != NULL ? candidate_pool(k) : k;
    vector_t query = {.data = (float*)query_embedding, .dimension = embedding_dim};
    search_results_t* vector_results = vector_db_search(store->vector_db, index_name, &query, neighbours);
    if (vector_results == NULL) return NULL;

    /* The floor is calibrated for cosine distances; only apply it to cosine
     * indexes. Other metrics (l2, ip) have their own scale. */
    const char* metric = vector_db_get_index_metric(store->vector_db, index_name);
    bool floor_applies = metric != NULL && strcmp(metric, "cosine") == 0;

    document_search_results_t* results = calloc(1, sizeof(document_search_results_t));
    if (results == NULL ||
        DocumentResultArray_init_capacity(&results->results, vector_results->count) != 0) {
        free(results);
        vector_db_free_search_results(vector_results);
        return NULL;
    }

    for (size_t i = 0; i < vector_results->count && results->results.count < k; i++) {
        float distance = vector_results->results[i].distance;
        /* Relevance floor: the vector leg returns neighbours best-first, but
         * drop anything above the floor rather than rely on that ordering. */
        if (floor_applies && distance > DOCUMENT_STORE_MAX_DISTANCE) continue;
        document_result_t result = {
            .document = load_document(store, index_name, vector_results->results[i].label),
            .distance = distance,
        };
        if (result.document != NULL && !session_matches(result.document, session_id)) {
            document_store_free_document(result.document);
            continue;
        }
        if (result.document != NULL) attach_embedding(store, index_name, result.document);
        if (DocumentResultArray_push(&results->results, result) != 0) {
            document_store_free_document(result.document);
        }
    }

    vector_db_free_search_results(vector_results);
    return results;
}

/* ---- Full-text and hybrid search ---- */

#define RRF_K 60

/* Each token becomes a quoted phrase (embedded quotes doubled) and the
 * phrases are OR-ed. Output is at most four bytes per input byte. */
static char* build_fts_query(const char* text) {
    char* out = malloc(strlen(text) * 4 + 1);
    if (out == NULL) return NULL;

    char* w = out;
    const char* p = text;
    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) p++;
        if (*p == '\0') break;
        if (w != out) {
            memcpy(w, " OR ", 4);
            w += 4;
        }
        *w++ = '"';
        for (; *p != '\0' && !isspace((unsigned char)*p); p++) {
            if (*p == '"') *w++ = '"';
            *w++ = *p;
        }
        *w++ = '"';
    }
    *w = '\0';
    return out;
}

typedef struct {
    const char* match;
    const char* index_name;
    int64_t limit;
    const char* session_id;
} BindFts;

static int bind_fts(sqlite3_stmt* stmt, void* data) {
    BindFts* b = data;
    sqlite3_bind_text(stmt, 1, b->match, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 3, b->limit);
    bind_optional_text(stmt, 4, b->session_id);
    return 0;
}

static void* map_fts_result(sqlite3_stmt* stmt, void* user_data) {
    document_result_t* result = calloc(1, sizeof(document_result_t));
    if (result == NULL) return NULL;
    result->document = map_document(stmt, user_data);
    if (result->document == NULL) {
        free(result);
        return NULL;
    }
    /* bm25() is lower for better matches. */
    result->score = -(float)sqlite3_column_double(stmt, 7);
    return result;
}

static void free_fts_result(void* item) {
    document_result_t* result = item;
    document_store_free_document(result->document);
    free(result);
}

document_search_results_t* document_store_search_fts(document_store_t* store,
                                                     const char* index_name,
                                                     const char* query_text,
                                                     size_t k,
                                                     const char* session_id) {
    if (store == NULL || index_name == NULL || query_text == NULL) return NULL;

    char* match = build_fts_query(query_text);
    if (match == NULL) return NULL;

    void** items = NULL;
    size_t count = 0;
    int rc = 0;
    if (match[0] != '\0' && k > 0) {
        BindFts b = {match, index_name, (int64_t)k, session_id};
        rc = sqlite_dal_query_list_p(store->dal,
            "SELECT d.id, d.content, d.type, d.source, d.timestamp, d.metadata_json,"
            " d.session_id, bm25(documents_fts)"
            " FROM documents_fts JOIN documents d ON d.rowid = documents_fts.rowid"
            " WHERE documents_fts MATCH ?1 AND d.index_name = ?2" SESSION_FILTER(4)
            " ORDER BY bm25(documents_fts) LIMIT ?3;",
            bind_fts, &b, map_fts_result, free_fts_result, NULL, &items, &count);
    }
    free(match);
    if (rc != 0) {
        free(items);
        return NULL;
    }

    document_search_results_t* results = calloc(1, sizeof(document_search_results_t));
    if (results == NULL || DocumentResultArray_init_capacity(&results->results, count) != 0) {
        free(results);
        for (size_t i = 0; i < count; i++) free_fts_result(items[i]);
        free(items);
        return NULL;
    }

    for (size_t i = 0; i < count; i++) {
        document_result_t* item = items[i];
        if (DocumentResultArray_push(&results->results, *item) != 0) {
            document_store_free_document(item->document);
        }
        free(item);
    }
    free(items);
    return results;
}

static float rrf_contribution(size_t zero_based_rank) {
    return 1.0f / (float)(RRF_K + zero_based_rank + 1);
}

static document_result_t* find_result(DocumentResultArray* results, size_t count, size_t id) {
    for (size_t i = 0; i < count; i++) {
        if (results->data[i].document->id == id) return &results->data[i];
    }
    return NULL;
}

static int compare_by_score_desc(const void* a, const void* b) {
    const document_result_t* ra = a;
    const document_result_t* rb = b;
    if (ra->score != rb->score) return ra->score < rb->score ? 1 : -1;
    return (ra->document->id > rb->document->id) - (ra->document->id < rb->document->id);
}

document_search_results_t* document_store_search_hybrid(document_store_t* store,
                                                        const char* index_name,
                                                        const char* query_text,
                                                        const float* query_embedding,
                                                        size_t embedding_dim,
                                                        size_t k,
                                                        const char* session_id) {
    if (store == NULL || index_name == NULL || query_text == NULL) return NULL;

    size_t pool = candidate_pool(k);

    document_search_results_t* fused = document_store_search_fts(store, index_name, query_text, pool, session_id);
    if (fused == NULL) return NULL;

    DocumentResultArray* items = &fused->results;
    size_t fts_count = items->count;
    for (size_t i = 0; i < fts_count; i++) items->data[i].score = rrf_contribution(i);

    document_search_results_t* nearest = query_embedding != NULL
        ? document_store_search(store, index_name, query_embedding, embedding_dim, pool, session_id)
        : NULL;
    for (size_t i = 0; nearest != NULL && i < nearest->results.count; i++) {
        document_result_t* hit = &nearest->results.data[i];
        if (hit->document == NULL) continue;

        document_result_t* both = find_result(items, fts_count, hit->document->id);
        if (both != NULL) {
            both->score += rrf_contribution(i);
            both->distance = hit->distance;
            continue;
        }
        document_result_t moved = {hit->document, hit->distance, rrf_contribution(i)};
        if (DocumentResultArray_push(items, moved) == 0) hit->document = NULL;
    }
    document_store_free_results(nearest);

    qsort(items->data, items->count, sizeof(document_result_t), compare_by_score_desc);
    while (items->count > k) {
        document_store_free_document(items->data[--items->count].document);
    }
    return fused;
}

document_t* document_store_get(document_store_t* store, const char* index_name, size_t id) {
    if (store == NULL || index_name == NULL) return NULL;

    document_t* doc = load_document(store, index_name, id);
    if (doc != NULL) attach_embedding(store, index_name, doc);
    return doc;
}

typedef struct {
    const char* index_name;
    int64_t id;
    const char* content;
    const char* metadata_json;
    int64_t timestamp;
    int vector_updated;
} BindUpdate;

static int bind_update(sqlite3_stmt* stmt, void* data) {
    BindUpdate* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->id);
    bind_optional_text(stmt, 3, b->content);
    bind_optional_text(stmt, 4, b->metadata_json);
    sqlite3_bind_int64(stmt, 5, b->timestamp);
    sqlite3_bind_int(stmt, 6, b->vector_updated);
    return 0;
}

int document_store_update(document_store_t* store, const char* index_name,
                          size_t id, const char* content, const float* embedding,
                          size_t embedding_dim, const char* metadata_json) {
    if (store == NULL || index_name == NULL) return -1;

    BindIndexId key = {index_name, (int64_t)id};
    if (sqlite_dal_exists_p(store->dal,
            "SELECT 1 FROM documents WHERE index_name = ? AND id = ?;",
            bind_index_id, &key) != 1) {
        return -1;
    }

    if (embedding != NULL) {
        vector_t vec = {.data = (float*)embedding, .dimension = embedding_dim};
        if (vector_db_update_vector(store->vector_db, index_name, &vec, id) != VECTOR_DB_OK) {
            return -1;
        }
    }

    BindUpdate b = {index_name, (int64_t)id, content, metadata_json,
                    (int64_t)time(NULL), embedding != NULL ? 1 : 0};
    int changed = sqlite_dal_exec_p(store->dal,
        "UPDATE documents SET content = COALESCE(?3, content),"
        " metadata_json = COALESCE(?4, metadata_json), timestamp = ?5,"
        " has_vector = MAX(has_vector, ?6)"
        " WHERE index_name = ?1 AND id = ?2;",
        bind_update, &b);
    return changed > 0 ? 0 : -1;
}

int document_store_delete(document_store_t* store, const char* index_name, size_t id) {
    if (store == NULL || index_name == NULL) return -1;

    int deleted = sqlite_dal_exec_p(store->dal,
        "DELETE FROM documents WHERE index_name = ? AND id = ?;",
        bind_index_id, &(BindIndexId){index_name, (int64_t)id});
    if (deleted <= 0) return -1;

    /* Rows stored without a vector have no label to remove. */
    vector_db_delete_vector(store->vector_db, index_name, id);
    return 0;
}

#define SESSION_ROWS_SQL \
    " FROM documents WHERE index_name = ?1 AND COALESCE(session_id, '" \
    DOCUMENT_STORE_LEGACY_SESSION "') = ?2"

static sqlite3_stmt* prepare_session_rows(sqlite3* db, const char* verb,
                                          const char* index_name, const char* session_id) {
    char sql[256];
    snprintf(sql, sizeof(sql), "%s" SESSION_ROWS_SQL ";", verb);
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return NULL;
    sqlite3_bind_text(stmt, 1, index_name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, session_id, -1, SQLITE_STATIC);
    return stmt;
}

int document_store_delete_session(document_store_t* store, const char* index_name,
                                  const char* session_id) {
    if (store == NULL || index_name == NULL || session_id == NULL) return -1;

    sqlite_dal_lock(store->dal);
    sqlite3* db = sqlite_dal_get_db(store->dal);
    int deleted = -1;
    int64_t* ids = NULL;
    size_t id_count = 0;

    if (sqlite_dal_exec_unlocked(store->dal, "BEGIN IMMEDIATE;") == 0) {
        sqlite3_stmt* select = prepare_session_rows(db, "SELECT id", index_name, session_id);
        bool ok = select != NULL;
        size_t capacity = 0;
        while (ok && sqlite3_step(select) == SQLITE_ROW) {
            if (id_count == capacity) {
                capacity = capacity ? capacity * 2 : 64;
                int64_t* grown = realloc(ids, capacity * sizeof(*ids));
                if (grown == NULL) { ok = false; break; }
                ids = grown;
            }
            ids[id_count++] = sqlite3_column_int64(select, 0);
        }
        sqlite3_finalize(select);

        sqlite3_stmt* del = ok ? prepare_session_rows(db, "DELETE", index_name, session_id) : NULL;
        if (del != NULL && sqlite3_step(del) == SQLITE_DONE) {
            deleted = sqlite3_changes(db);
        }
        sqlite3_finalize(del);

        if (deleted >= 0 && sqlite_dal_commit_unlocked(store->dal) == 0) {
            for (size_t i = 0; i < id_count; i++) {
                vector_db_delete_vector(store->vector_db, index_name, (size_t)ids[i]);
            }
        } else {
            sqlite_dal_rollback_unlocked(store->dal);
            deleted = -1;
        }
    }

    sqlite_dal_unlock(store->dal);
    free(ids);
    return deleted;
}

typedef struct {
    const char* index_name;
    int64_t start_time;
    int64_t end_time;
    int64_t limit;
    const char* session_id;
} BindTimeRange;

static int bind_time_range(sqlite3_stmt* stmt, void* data) {
    BindTimeRange* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->start_time);
    sqlite3_bind_int64(stmt, 3, b->end_time);
    sqlite3_bind_int64(stmt, 4, b->limit);
    bind_optional_text(stmt, 5, b->session_id);
    return 0;
}

document_search_results_t* document_store_search_by_time(document_store_t* store,
                                                         const char* index_name,
                                                         time_t start_time,
                                                         time_t end_time,
                                                         size_t limit,
                                                         const char* session_id) {
    if (store == NULL || index_name == NULL) return NULL;

    /* SQLite treats a negative LIMIT as no limit. */
    BindTimeRange b = {index_name, (int64_t)start_time, (int64_t)end_time,
                       limit > 0 ? (int64_t)limit : -1, session_id};
    void** items = NULL;
    size_t count = 0;
    if (sqlite_dal_query_list_p(store->dal,
            "SELECT " DOCUMENT_COLUMNS " FROM documents"
            " WHERE index_name = ?1 AND timestamp BETWEEN ?2 AND ?3" SESSION_FILTER(5)
            " ORDER BY timestamp DESC, id DESC LIMIT ?4;",
            bind_time_range, &b, map_document, free_document_item, NULL,
            &items, &count) != 0 || count == 0) {
        free(items);
        return NULL;
    }

    document_search_results_t* results = calloc(1, sizeof(document_search_results_t));
    if (results == NULL || DocumentResultArray_init_capacity(&results->results, count) != 0) {
        free(results);
        for (size_t i = 0; i < count; i++) document_store_free_document(items[i]);
        free(items);
        return NULL;
    }

    for (size_t i = 0; i < count; i++) {
        /* Distance is meaningless for time-based searches, so zero is used as a sentinel. */
        document_result_t result = {.document = items[i], .distance = 0.0f};
        if (DocumentResultArray_push(&results->results, result) != 0) {
            document_store_free_document(items[i]);
        }
    }
    free(items);
    return results;
}

void document_store_free_document(document_t* doc) {
    if (doc == NULL) return;

    free(doc->content);
    free(doc->embedding);
    free(doc->type);
    free(doc->source);
    free(doc->metadata_json);
    free(doc->session_id);
    free(doc);
}

void document_store_free_results(document_search_results_t* results) {
    if (results == NULL) return;

    for (size_t i = 0; i < results->results.count; i++) {
        document_store_free_document(results->results.data[i].document);
    }

    DocumentResultArray_destroy(&results->results);
    free(results);
}

int document_store_ensure_index(document_store_t* store, const char* index_name,
                                size_t dimension, size_t max_elements) {
    if (store == NULL || index_name == NULL) return -1;

    index_config_t config = {
        .dimension = dimension,
        .max_elements = max_elements > 0 ? max_elements : 10000,
        .M = 16,
        .ef_construction = 200,
        .random_seed = 42,
        .metric = "cosine"
    };

    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    return vector_db_service_ensure_index(vdb_service, index_name, &config);
}

/* ---- Discovery ---- */

static void* map_index_info(sqlite3_stmt* stmt, void* user_data) {
    (void)user_data;
    document_index_info_t* info = calloc(1, sizeof(document_index_info_t));
    if (info == NULL) return NULL;
    if (column_strdup(stmt, 0, &info->name) != 0 || info->name == NULL) {
        free(info);
        return NULL;
    }
    info->count = (size_t)sqlite3_column_int64(stmt, 1);
    info->with_vectors = (size_t)sqlite3_column_int64(stmt, 2);
    info->first_timestamp = (time_t)sqlite3_column_int64(stmt, 3);
    info->last_timestamp = (time_t)sqlite3_column_int64(stmt, 4);
    return info;
}

static void free_index_info_item(void* item) {
    document_index_info_t* info = item;
    free(info->name);
    free(info);
}

static bool has_index_named(const document_index_info_t* infos, size_t count, const char* name) {
    for (size_t i = 0; i < count; i++) {
        if (strcmp(infos[i].name, name) == 0) return true;
    }
    return false;
}

static int compare_index_info_by_name(const void* a, const void* b) {
    return strcmp(((const document_index_info_t*)a)->name, ((const document_index_info_t*)b)->name);
}

document_index_info_t* document_store_list_indices(document_store_t* store, size_t* count) {
    if (count == NULL) return NULL;
    *count = 0;
    if (store == NULL) return NULL;

    void** items = NULL;
    size_t row_count = 0;
    if (sqlite_dal_query_list_p(store->dal,
            "SELECT i.name, COUNT(d.rowid), COALESCE(SUM(d.has_vector), 0),"
            " COALESCE(MIN(d.timestamp), 0), COALESCE(MAX(d.timestamp), 0)"
            " FROM document_indexes i LEFT JOIN documents d ON d.index_name = i.name"
            " GROUP BY i.name;",
            NULL, NULL, map_index_info, free_index_info_item, NULL, &items, &row_count) != 0) {
        return NULL;
    }

    size_t vector_count = 0;
    char** vector_names = vector_db_list_indices(store->vector_db, &vector_count);
    document_index_info_t* infos = calloc(row_count + vector_count + 1, sizeof(document_index_info_t));
    size_t n = 0;
    for (size_t i = 0; i < row_count; i++) {
        document_index_info_t* item = items[i];
        if (infos != NULL) infos[n++] = *item;
        else free(item->name);
        free(item);
    }
    free(items);

    for (size_t i = 0; i < vector_count; i++) {
        if (infos != NULL && !has_index_named(infos, n, vector_names[i])) {
            infos[n++].name = vector_names[i];
        } else {
            free(vector_names[i]);
        }
    }
    free(vector_names);
    if (infos == NULL) return NULL;

    qsort(infos, n, sizeof(document_index_info_t), compare_index_info_by_name);
    *count = n;
    return infos;
}

void document_store_free_index_info(document_index_info_t* infos, size_t count) {
    if (infos == NULL) return;
    for (size_t i = 0; i < count; i++) free(infos[i].name);
    free(infos);
}

static bool has_prefix(const char* s, const char* prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

const char* document_index_kind(const char* index_name) {
    if (index_name == NULL) return "other";
    if (has_prefix(index_name, "memory_")) return "memory";
    if (has_prefix(index_name, "conversations")) return "conversation";
    if (has_prefix(index_name, "long_term_memory")) return "legacy_memory";
    if (has_prefix(index_name, "documents")) return "documents";
    return "other";
}

#define SESSION_PREVIEW_CHARS "200"

typedef struct {
    const char* index_name;
    int64_t limit;
} BindSessions;

static int bind_sessions(sqlite3_stmt* stmt, void* data) {
    BindSessions* b = data;
    sqlite3_bind_text(stmt, 1, b->index_name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, b->limit);
    return 0;
}

static void* map_session(sqlite3_stmt* stmt, void* user_data) {
    (void)user_data;
    document_session_t* session = calloc(1, sizeof(document_session_t));
    if (session == NULL) return NULL;
    if (column_strdup(stmt, 0, &session->session_id) != 0 || session->session_id == NULL ||
        column_strdup(stmt, 4, &session->preview) != 0) {
        free(session->session_id);
        free(session);
        return NULL;
    }
    session->first_timestamp = (time_t)sqlite3_column_int64(stmt, 1);
    session->last_timestamp = (time_t)sqlite3_column_int64(stmt, 2);
    session->message_count = (size_t)sqlite3_column_int64(stmt, 3);
    session->content_bytes = (size_t)sqlite3_column_int64(stmt, 5);
    session->with_vectors = (size_t)sqlite3_column_int64(stmt, 6);
    return session;
}

static void free_session_item(void* item) {
    document_session_t* session = item;
    free(session->session_id);
    free(session->preview);
    free(session);
}

document_session_t* document_store_list_sessions(document_store_t* store, const char* index_name,
                                                 size_t limit, size_t* count) {
    if (count == NULL) return NULL;
    *count = 0;
    if (store == NULL || index_name == NULL) return NULL;

    /* substr() counts characters, not bytes, so the preview never ends
     * inside a UTF-8 sequence. GROUP BY puts all NULL session ids in one group. */
    BindSessions b = {index_name, limit > 0 ? (int64_t)limit : -1};
    void** items = NULL;
    size_t n = 0;
    if (sqlite_dal_query_list_p(store->dal,
            "SELECT COALESCE(s.session_id, '" DOCUMENT_STORE_LEGACY_SESSION "'),"
            " MIN(s.timestamp), MAX(s.timestamp), COUNT(*),"
            " (SELECT substr(f.content, 1, " SESSION_PREVIEW_CHARS ") FROM documents f"
            "  WHERE f.index_name = ?1 AND f.session_id IS s.session_id AND f.source = 'user'"
            "  ORDER BY f.timestamp, f.id LIMIT 1)"
            ", SUM(LENGTH(CAST(s.content AS BLOB))), SUM(s.has_vector)"
            " FROM documents s WHERE s.index_name = ?1"
            " GROUP BY s.session_id ORDER BY MAX(s.timestamp) DESC, MAX(s.id) DESC LIMIT ?2;",
            bind_sessions, &b, map_session, free_session_item, NULL, &items, &n) != 0 || n == 0) {
        free(items);
        return NULL;
    }

    document_session_t* sessions = calloc(n, sizeof(document_session_t));
    for (size_t i = 0; i < n; i++) {
        document_session_t* item = items[i];
        if (sessions != NULL) {
            sessions[i] = *item;
            free(item);
        } else {
            free_session_item(item);
        }
    }
    free(items);
    if (sessions != NULL) *count = n;
    return sessions;
}

void document_store_free_sessions(document_session_t* sessions, size_t count) {
    if (sessions == NULL) return;
    for (size_t i = 0; i < count; i++) {
        free(sessions[i].session_id);
        free(sessions[i].preview);
    }
    free(sessions);
}
