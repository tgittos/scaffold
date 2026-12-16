#include "context_retriever.h"
#include "../db/vector_db_service.h"
#include "../db/document_store.h"
#include "../llm/embeddings_service.h"
#include "../services/services.h"
#include "common_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Services* g_services = NULL;

void context_retriever_set_services(Services* services) {
    g_services = services;
}

DARRAY_DEFINE(ContextItemArray, context_item_t)


static context_result_t* create_error_result(const char *error_msg) {
    context_result_t *result = malloc(sizeof(context_result_t));
    if (!result) return NULL;

    ContextItemArray_init(&result->items);
    result->error = safe_strdup(error_msg);

    return result;
}


static context_result_t* create_empty_result(void) {
    context_result_t *result = malloc(sizeof(context_result_t));
    if (!result) return create_error_result("Memory allocation failed");

    ContextItemArray_init(&result->items);
    result->error = NULL;
    return result;
}

context_result_t* retrieve_relevant_context(const char *user_message, size_t max_results) {
    if (!user_message || max_results == 0 || strlen(user_message) == 0) {
        return create_empty_result();
    }

    vector_db_service_t* vdb_service = services_get_vector_db(g_services);
    vector_db_t *vector_db = vector_db_service_get_database(vdb_service);
    if (!vector_db) {
        return create_error_result("Vector database not available");
    }

    if (!vector_db_has_index(vector_db, "documents")) {
        return create_empty_result();
    }

    embeddings_service_t* embeddings = services_get_embeddings(g_services);
    if (!embeddings_service_is_configured(embeddings)) {
        return create_error_result("Embeddings not configured");
    }

    vector_t *query_vector = embeddings_service_text_to_vector(embeddings, user_message);
    if (!query_vector) {
        return create_error_result("Failed to generate embedding for query");
    }

    search_results_t *search_results = vector_db_search(vector_db, "documents", query_vector, max_results);

    /* The floor is calibrated for cosine distances; only apply it to cosine
     * indexes. Other metrics (l2, ip) have their own scale. No test
     * exercises this cut-off (the function needs a live embeddings
     * service); the cut-off is shared with document_store_search(), which
     * is covered by test_document_store.c. */
    const char* metric = vector_db_get_index_metric(vector_db, "documents");
    bool floor_applies = metric != NULL && strcmp(metric, "cosine") == 0;

    if (!search_results) {
        embeddings_service_free_vector(query_vector);
        return create_error_result("Vector search failed");
    }

    context_result_t *result = malloc(sizeof(context_result_t));
    if (!result) {
        vector_db_free_search_results(search_results);
        embeddings_service_free_vector(query_vector);
        return create_error_result("Memory allocation failed");
    }

    ContextItemArray_init_capacity(&result->items, search_results->count);
    result->error = NULL;

    if (search_results->count == 0) {
        vector_db_free_search_results(search_results);
        embeddings_service_free_vector(query_vector);
        return result;
    }

    // The vector index stores only embeddings; the text lives in the document store
    document_store_t *doc_store = services_get_document_store(g_services);

    for (size_t i = 0; i < search_results->count; i++) {
        search_result_t *search_item = &search_results->results[i];

        /* Relevance floor: same cut-off as document_store_search. */
        if (floor_applies && search_item->distance > DOCUMENT_STORE_MAX_DISTANCE) continue;

        document_t *doc = NULL;
        if (doc_store) {
            doc = document_store_get(doc_store, "documents", search_item->label);
        }

        if (!doc || !doc->content || strlen(doc->content) == 0) {
            if (doc) {
                document_store_free_document(doc);
            }
            continue;
        }

        context_item_t item;
        item.content = safe_strdup(doc->content);
        item.relevance_score = 1.0 - search_item->distance;
        item.source = safe_strdup(doc->source ? doc->source : "Vector database");

        document_store_free_document(doc);

        if (!item.content) {
            free(item.source);
            continue;
        }

        if (ContextItemArray_push(&result->items, item) != 0) {
            free(item.content);
            free(item.source);
            for (size_t j = 0; j < result->items.count; j++) {
                free(result->items.data[j].content);
                free(result->items.data[j].source);
            }
            ContextItemArray_destroy(&result->items);
            vector_db_free_search_results(search_results);
            embeddings_service_free_vector(query_vector);
            free(result);
            return create_error_result("Memory allocation failed");
        }
    }

    vector_db_free_search_results(search_results);
    embeddings_service_free_vector(query_vector);
    return result;
}

char* format_context_for_prompt(const context_result_t *context_result) {
    if (!context_result || context_result->items.count == 0) {
        return NULL;
    }

    static const char *header ="\n\n## Relevant Context\n\nThe following information may be relevant to your response:\n\n";
    static const char *footer = "\nPlease use this context to inform your response when relevant.\n";

    size_t total_size = strlen(header) + strlen(footer) + 1;
    for (size_t i = 0; i < context_result->items.count; i++) {
        if (context_result->items.data[i].content) {
            total_size += strlen(context_result->items.data[i].content) + 32;
        }
    }

    char *formatted = malloc(total_size);
    if (!formatted) return NULL;

    strcpy(formatted, header);
    size_t current_len = strlen(formatted);

    for (size_t i = 0; i < context_result->items.count; i++) {
        context_item_t *item = &context_result->items.data[i];
        if (item->content) {
            int written = snprintf(formatted + current_len, total_size - current_len,
                                   "- %s (relevance: %.2f)\n",
                                   item->content, item->relevance_score);
            if (written > 0) {
                current_len += (size_t)written;
            }
        }
    }

    if (current_len + strlen(footer) < total_size) {
        strcpy(formatted + current_len, footer);
    }

    return formatted;
}

void free_context_result(context_result_t *result) {
    if (!result) return;

    for (size_t i = 0; i < result->items.count; i++) {
        free(result->items.data[i].content);
        free(result->items.data[i].source);
    }
    ContextItemArray_destroy(&result->items);

    free(result->error);
    free(result);
}
