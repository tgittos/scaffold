#ifndef VECTOR_DB_SERVICE_H
#define VECTOR_DB_SERVICE_H

#include "vector_db.h"
#include "document_store.h"

typedef struct Services Services;

// Centralizes vector database access so all modules share a single instance.
typedef struct vector_db_service vector_db_service_t;

vector_db_service_t* vector_db_service_create(void);
void vector_db_service_destroy(vector_db_service_t* service);
vector_db_t* vector_db_service_get_database(vector_db_service_t* service);

// Creates the index if it does not already exist.
vector_db_error_t vector_db_service_ensure_index(vector_db_service_t* service, const char* name, const index_config_t* config);

/**
 * Add text to the document store, with its embedding when one can be computed.
 * The document is stored without a vector when embeddings are unavailable.
 * session_id may be NULL. Returns the new document id, or -1 on failure.
 */
int64_t vector_db_service_add_text(Services* services, const char* index_name,
                               const char* text, const char* type,
                               const char* source, const char* metadata_json,
                               const char* session_id);

typedef enum {
    SEARCH_MODE_HYBRID,
    SEARCH_MODE_FTS,
    SEARCH_MODE_VECTOR,
} search_mode_t;

/**
 * Search the document store by text query. Hybrid mode runs only the
 * full-text leg when no query embedding can be computed; vector mode returns
 * NULL in that case. session_id filters as in document_store_search().
 */
document_search_results_t* vector_db_service_search_text(Services* services,
                                                         const char* index_name,
                                                         const char* query_text,
                                                         size_t k,
                                                         search_mode_t mode,
                                                         const char* session_id);

size_t vector_db_service_get_index_size(vector_db_service_t* service, const char* index_name);
size_t vector_db_service_get_index_capacity(vector_db_service_t* service, const char* index_name);
bool vector_db_service_has_index(vector_db_service_t* service, const char* index_name);
vector_db_error_t vector_db_service_update_vector(vector_db_service_t* service, const char* index_name,
                                                   const vector_t* vector, size_t label);

#endif // VECTOR_DB_SERVICE_H
