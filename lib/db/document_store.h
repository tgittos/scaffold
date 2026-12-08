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
 * be added to the vector index (e.g. dimension mismatch).
 */
int64_t document_store_add(document_store_t* store, const char* index_name,
                       const char* content, const float* embedding,
                       size_t embedding_dim, const char* type,
                       const char* source, const char* metadata_json);

document_search_results_t* document_store_search(document_store_t* store,
                                                const char* index_name,
                                                const float* query_embedding,
                                                size_t embedding_dim,
                                                size_t k);

/**
 * Full-text search ranked by bm25(). Each whitespace-separated token of
 * query_text is matched as a quoted FTS5 phrase and the phrases are OR-ed, so
 * no input is an FTS5 syntax error. Returns an empty result set when nothing
 * matches and NULL only on failure.
 */
document_search_results_t* document_store_search_fts(document_store_t* store,
                                                     const char* index_name,
                                                     const char* query_text,
                                                     size_t k);

/**
 * Reciprocal rank fusion of the full-text leg and, when query_embedding is
 * non-NULL, the vector leg. Each leg contributes 1/(60 + rank) per document
 * (rank from 1) over a pool of max(4k, 20) candidates. Results are ordered by
 * fused score. Returns an empty result set when nothing matches and NULL only
 * on failure.
 */
document_search_results_t* document_store_search_hybrid(document_store_t* store,
                                                        const char* index_name,
                                                        const char* query_text,
                                                        const float* query_embedding,
                                                        size_t embedding_dim,
                                                        size_t k);

document_t* document_store_get(document_store_t* store, const char* index_name, size_t id);

int document_store_update(document_store_t* store, const char* index_name,
                         size_t id, const char* content, const float* embedding,
                         size_t embedding_dim, const char* metadata_json);

int document_store_delete(document_store_t* store, const char* index_name, size_t id);

/** Newest first, ties broken by id; limit 0 means unlimited. NULL when empty. */
document_search_results_t* document_store_search_by_time(document_store_t* store,
                                                        const char* index_name,
                                                        time_t start_time,
                                                        time_t end_time,
                                                        size_t limit);

void document_store_free_document(document_t* doc);
void document_store_free_results(document_search_results_t* results);

int document_store_ensure_index(document_store_t* store, const char* index_name,
                               size_t dimension, size_t max_elements);

char** document_store_list_indices(document_store_t* store, size_t* count);

#endif