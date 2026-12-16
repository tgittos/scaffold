#ifndef DOCUMENT_STORE_H
#define DOCUMENT_STORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include "vector_db.h"
#include "util/ptrarray.h"
#include "util/darray.h"

typedef struct Services Services;
typedef struct sqlite_dal sqlite_dal_t;

typedef struct {
    size_t id;
    char* content;
    float* embedding;
    size_t embedding_dim;
    time_t timestamp;
    char* type;
    char* source;
    char* metadata_json;
    /* NULL for rows written outside a session. */
    char* session_id;
} document_t;

PTRARRAY_DECLARE(DocumentArray, document_t)

typedef struct {
    document_t* document;
    /* Vector distance; 0 when the result did not come from the vector index. */
    float distance;
    /* Higher is better: -bm25() for full-text results, the fused score for
     * hybrid results, 0 otherwise. */
    float score;
} document_result_t;

DARRAY_DECLARE(DocumentResultArray, document_result_t)

typedef struct {
    DocumentResultArray results;
} document_search_results_t;

typedef struct document_store document_store_t;

/* Session filter value that selects, and list_sessions name for, rows with
 * no session id. */
#define DOCUMENT_STORE_LEGACY_SESSION "legacy"

/* Maximum cosine distance for a vector-leg hit in document search. Hits
 * farther than this are dropped. Tuned on qwen3-embedding-8b against the
 * memory index (distance = 1 - cosine similarity): clearly-relevant queries
 * sit at ~0.40-0.46, tangential or unrelated single-word queries at >= 0.59.
 * 0.5 keeps the relevant band and drops the noise; it is a coarse floor, not
 * a sharp separator. Applied to cosine indexes only. */
#define DOCUMENT_STORE_MAX_DISTANCE 0.5f

typedef struct {
    char* name;
    size_t count;
    size_t with_vectors;
    /* 0 when the index has no rows. */
    time_t first_timestamp;
    time_t last_timestamp;
} document_index_info_t;

typedef struct {
    char* session_id;
    time_t first_timestamp;
    time_t last_timestamp;
    size_t message_count;
    /* Bytes of stored content, and rows with a vector. */
    size_t content_bytes;
    size_t with_vectors;
    /* First 200 characters of the session's first user message; NULL when
     * the session has none. */
    char* preview;
} document_session_t;

/** Set the Services container for document store operations. */
void document_store_set_services(Services* services);

/**
 * Open the document store on a shared SQLite handle (retained, not owned).
 * Indexes still stored as legacy <home>/documents/<index>/doc_N.json files
 * are imported first; a fully imported index directory is then removed.
 */
document_store_t* document_store_create(sqlite_dal_t* dal);
void document_store_destroy(document_store_t* store);

/**
 * Store a document and return its id, or -1 on failure. Ids are never reused
 * within an index. The row is kept even when the embedding is NULL or cannot
 * be added to the vector index (e.g. dimension mismatch). session_id may be
 * NULL.
 */
int64_t document_store_add(document_store_t* store, const char* index_name,
                       const char* content, const float* embedding,
                       size_t embedding_dim, const char* type,
                       const char* source, const char* metadata_json,
                       const char* session_id);

/*
 * The search functions below take an optional session_id filter (NULL for
 * none); DOCUMENT_STORE_LEGACY_SESSION selects rows without a session id.
 * Vector results are filtered after the nearest-neighbour search, so a
 * filtered vector search draws from a pool of max(4k, 20) neighbours. Hits
 * farther than DOCUMENT_STORE_MAX_DISTANCE are dropped (cosine indexes
 * only; other metrics have their own scale and are not floored).
 */
document_search_results_t* document_store_search(document_store_t* store,
                                                const char* index_name,
                                                const float* query_embedding,
                                                size_t embedding_dim,
                                                size_t k,
                                                const char* session_id);

/**
 * Full-text search ranked by bm25(). Each whitespace-separated token of
 * query_text is matched as a quoted FTS5 phrase and the phrases are OR-ed, so
 * no input is an FTS5 syntax error. Returns an empty result set when nothing
 * matches and NULL only on failure.
 */
document_search_results_t* document_store_search_fts(document_store_t* store,
                                                     const char* index_name,
                                                     const char* query_text,
                                                     size_t k,
                                                     const char* session_id);

/**
 * Reciprocal rank fusion of the full-text leg and, when query_embedding is
 * non-NULL, the vector leg. Each leg contributes 1/(60 + rank) per document
 * (rank from 1) over a pool of max(4k, 20) candidates. Results are ordered by
 * fused score. After the vector leg is floored, its ranks are re-indexed
 * over the surviving hits (the best surviving hit is rank 0). Returns an
 * empty result set when nothing matches and NULL only on failure.
 */
document_search_results_t* document_store_search_hybrid(document_store_t* store,
                                                        const char* index_name,
                                                        const char* query_text,
                                                        const float* query_embedding,
                                                        size_t embedding_dim,
                                                        size_t k,
                                                        const char* session_id);

document_t* document_store_get(document_store_t* store, const char* index_name, size_t id);

int document_store_update(document_store_t* store, const char* index_name,
                         size_t id, const char* content, const float* embedding,
                         size_t embedding_dim, const char* metadata_json);

int document_store_delete(document_store_t* store, const char* index_name, size_t id);

/**
 * Delete an index: its rows (and their FTS entries), its document_indexes row,
 * its in-memory vector index and its .index/.index.meta files. A recreated
 * index starts its ids at 0. Returns 0, or -1 when no such index exists.
 */
int document_store_delete_index(document_store_t* store, const char* index_name);

/**
 * Delete every row of one session in an index, with its vector labels, in one
 * transaction. "legacy" selects rows with no session id. Returns the number
 * of rows deleted, or -1 on error.
 */
int document_store_delete_session(document_store_t* store, const char* index_name,
                                  const char* session_id);

/** Newest first, ties broken by id; limit 0 means unlimited. NULL when empty. */
document_search_results_t* document_store_search_by_time(document_store_t* store,
                                                        const char* index_name,
                                                        time_t start_time,
                                                        time_t end_time,
                                                        size_t limit,
                                                        const char* session_id);

void document_store_free_document(document_t* doc);
void document_store_free_results(document_search_results_t* results);

int document_store_ensure_index(document_store_t* store, const char* index_name,
                               size_t dimension, size_t max_elements);

/**
 * One entry per index, sorted by name: every index with a document_indexes
 * row (with live-row aggregates) plus vector indexes that have no rows.
 * Free with document_store_free_index_info().
 */
document_index_info_t* document_store_list_indices(document_store_t* store, size_t* count);
void document_store_free_index_info(document_index_info_t* infos, size_t count);

/** "memory", "conversation", "legacy_memory", "documents" or "other", by name prefix. */
const char* document_index_kind(const char* index_name);

/**
 * Sessions of an index, most recently active first; rows without a session id
 * form one DOCUMENT_STORE_LEGACY_SESSION entry. limit 0 means unlimited.
 * Returns NULL with *count 0 when there are none or on failure.
 * Free with document_store_free_sessions().
 */
document_session_t* document_store_list_sessions(document_store_t* store, const char* index_name,
                                                 size_t limit, size_t* count);
void document_store_free_sessions(document_session_t* sessions, size_t count);

#endif