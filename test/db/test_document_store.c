#include "../unity/unity.h"
#include "db/document_store.h"
#include "db/vector_db_service.h"
#include "db/sqlite_dal.h"
#include "services/services.h"
#include "util/app_home.h"

extern void hnswlib_clear_all(void);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../test_fs_utils.h"

#define DIM 128

static char g_test_home[256];
static Services* g_test_services = NULL;
static sqlite_dal_t* g_dal = NULL;
static document_store_t* g_store = NULL;

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_doc_store_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);
    hnswlib_clear_all();

    g_test_services = services_create_empty();
    TEST_ASSERT_NOT_NULL(g_test_services);
    g_test_services->vector_db = vector_db_service_create();
    document_store_set_services(g_test_services);

    sqlite_dal_config_t cfg = SQLITE_DAL_CONFIG_DEFAULT;
    cfg.default_name = "scaffold.db";
    g_dal = sqlite_dal_create(&cfg);
    TEST_ASSERT_NOT_NULL(g_dal);
    g_store = document_store_create(g_dal);
    TEST_ASSERT_NOT_NULL(g_store);
}

void tearDown(void) {
    document_store_destroy(g_store);
    g_store = NULL;
    sqlite_dal_destroy(g_dal);
    g_dal = NULL;
    document_store_set_services(NULL);
    if (g_test_services) {
        services_destroy(g_test_services);
        g_test_services = NULL;
    }
    /* After services_destroy: the vector DB's flush thread reads hnswlib's indexes. */
    hnswlib_clear_all();
    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

static void fill_embedding(float* embedding, size_t dim, int seed) {
    for (size_t j = 0; j < dim; j++) {
        embedding[j] = (float)((size_t)seed + j) / (float)dim;
    }
}

static int64_t add_doc(const char* index_name, const char* content, int seed) {
    float embedding[DIM];
    fill_embedding(embedding, DIM, seed);
    return document_store_add(g_store, index_name, content, embedding, DIM,
                              "test", "unit_test", NULL, NULL);
}

static int64_t add_doc_with_embedding(const char* index_name, const char* content,
                                      const float* embedding) {
    return document_store_add(g_store, index_name, content, embedding, DIM,
                              "test", "unit_test", NULL, NULL);
}

static int64_t query_int(const char* sql, const char* text, int64_t param) {
    sqlite3* db = sqlite_dal_get_db(g_dal);
    sqlite3_stmt* stmt = NULL;
    TEST_ASSERT_EQUAL_INT(SQLITE_OK, sqlite3_prepare_v2(db, sql, -1, &stmt, NULL));
    sqlite3_bind_text(stmt, 1, text, -1, SQLITE_STATIC);
    if (sqlite3_bind_parameter_count(stmt) >= 2) sqlite3_bind_int64(stmt, 2, param);
    int64_t value = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

static int64_t has_vector(const char* index_name, int64_t id) {
    return query_int("SELECT has_vector FROM documents WHERE index_name = ? AND id = ?",
                     index_name, id);
}

static int64_t fts_match_count(const char* query) {
    return query_int("SELECT COUNT(*) FROM documents_fts WHERE documents_fts MATCH ?", query, 0);
}

static void set_timestamp(const char* index_name, int64_t id, int64_t timestamp) {
    char sql[160];
    snprintf(sql, sizeof(sql),
             "UPDATE documents SET timestamp = %lld WHERE index_name = '%s' AND id = %lld",
             (long long)timestamp, index_name, (long long)id);
    TEST_ASSERT_EQUAL_INT(0, sqlite_dal_exec(g_dal, sql));
}

void test_document_store_create_requires_dal(void) {
    TEST_ASSERT_NULL(document_store_create(NULL));
}

void test_document_store_services_accessor(void) {
    g_test_services->document_store = g_store;
    TEST_ASSERT_EQUAL_PTR(g_store, services_get_document_store(g_test_services));
    TEST_ASSERT_NULL(services_get_document_store(NULL));
    g_test_services->document_store = NULL;
}

void test_document_store_add_and_get(void) {
    const char* index_name = "test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    float embedding[DIM];
    fill_embedding(embedding, DIM, 0);
    int64_t id = document_store_add(g_store, index_name, "This is test content", embedding, DIM,
                                    "test", "unit_test", "{\"test\": true}", NULL);
    TEST_ASSERT_EQUAL_INT64(0, id);
    TEST_ASSERT_EQUAL_INT64(1, has_vector(index_name, id));

    document_t* doc = document_store_get(g_store, index_name, (size_t)id);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("This is test content", doc->content);
    TEST_ASSERT_EQUAL_STRING("test", doc->type);
    TEST_ASSERT_EQUAL_STRING("unit_test", doc->source);
    TEST_ASSERT_NOT_NULL(doc->metadata_json);
    TEST_ASSERT_NOT_NULL(doc->embedding);
    TEST_ASSERT_EQUAL_UINT(DIM, doc->embedding_dim);
    document_store_free_document(doc);
}

void test_document_store_search(void) {
    const char* index_name = "search_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    for (int i = 0; i < 3; i++) {
        char content[100];
        snprintf(content, sizeof(content), "Document %d content", i);
        TEST_ASSERT_EQUAL_INT64(i, add_doc(index_name, content, i));
    }

    float query_embedding[DIM];
    fill_embedding(query_embedding, DIM, 0);
    document_search_results_t* results = document_store_search(g_store, index_name,
                                                               query_embedding, DIM, 2, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_TRUE(results->results.count > 0);
    TEST_ASSERT_TRUE(results->results.count <= 2);
    for (size_t i = 0; i < results->results.count; i++) {
        TEST_ASSERT_NOT_NULL(results->results.data[i].document);
        TEST_ASSERT_NOT_NULL(strstr(results->results.data[i].document->content, "Document"));
    }
    document_store_free_results(results);
}

/* Orthogonal query: [1,0,0,...]. Three documents at known cosine distances. */
void test_search_drops_hits_beyond_the_relevance_floor(void) {
    const char* index_name = "floor_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    float query[DIM] = {0};
    query[0] = 1.0f;

    float near[DIM] = {0}, medium[DIM] = {0}, far[DIM] = {0};
    near[0] = 1.0f;
    medium[0] = 0.7f;
    medium[1] = 0.714f;
    far[1] = 1.0f;

    TEST_ASSERT_EQUAL_INT64(0, add_doc_with_embedding(index_name, "near document", near));
    TEST_ASSERT_EQUAL_INT64(1, add_doc_with_embedding(index_name, "medium document", medium));
    TEST_ASSERT_EQUAL_INT64(2, add_doc_with_embedding(index_name, "far document", far));

    document_search_results_t* results = document_store_search(g_store, index_name,
                                                              query, DIM, 10, NULL);
    TEST_ASSERT_NOT_NULL(results);
    /* Only the near (distance 0) and medium (~0.3) documents survive the floor. */
    TEST_ASSERT_EQUAL_UINT(2, results->results.count);
    TEST_ASSERT_EQUAL_INT64(0, (int64_t)results->results.data[0].document->id);
    TEST_ASSERT_EQUAL_STRING("near document", results->results.data[0].document->content);
    TEST_ASSERT_EQUAL_INT64(1, (int64_t)results->results.data[1].document->id);
    TEST_ASSERT_EQUAL_STRING("medium document", results->results.data[1].document->content);
    document_store_free_results(results);
}

/* The floor keeps a hit just inside it and drops one just outside: the check
 * is strictly greater-than, so a hit at or below 0.5 survives. */
void test_search_drops_only_hits_strictly_above_the_floor(void) {
    const char* index_name = "floor_boundary_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    float query[DIM] = {0};
    query[0] = 1.0f;

    float inside[DIM] = {0}, outside[DIM] = {0};
    inside[0] = 0.51f;
    inside[1] = 0.860174f;   /* distance ~0.49 */
    outside[0] = 0.49f;
    outside[1] = 0.871722f;  /* distance ~0.51 */

    TEST_ASSERT_EQUAL_INT64(0, add_doc_with_embedding(index_name, "just inside the floor", inside));
    TEST_ASSERT_EQUAL_INT64(1, add_doc_with_embedding(index_name, "just outside the floor", outside));

    document_search_results_t* results = document_store_search(g_store, index_name,
                                                              query, DIM, 10, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(1, results->results.count);
    TEST_ASSERT_EQUAL_STRING("just inside the floor", results->results.data[0].document->content);
    document_store_free_results(results);
}

/* Nothing within the floor: an empty result set, not an error. */
void test_search_returns_empty_when_nothing_is_within_the_floor(void) {
    const char* index_name = "floor_empty_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    float doc[DIM] = {0};
    doc[0] = 1.0f;
    TEST_ASSERT_EQUAL_INT64(0, add_doc_with_embedding(index_name, "document", doc));

    float query[DIM] = {0};
    query[1] = 1.0f;  /* orthogonal to the document: distance 1.0 */

    document_search_results_t* results = document_store_search(g_store, index_name,
                                                              query, DIM, 10, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(0, results->results.count);
    document_store_free_results(results);
}

void test_search_by_time_returns_newest_first_within_range_and_limit(void) {
    const char* index_name = "time_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT64(i, add_doc(index_name, "time document", i));
    }
    /* Timestamps out of id order, so ordering cannot come from insertion order. */
    set_timestamp(index_name, 0, 300);
    set_timestamp(index_name, 1, 100);
    set_timestamp(index_name, 2, 200);
    set_timestamp(index_name, 3, 50);

    document_search_results_t* results = document_store_search_by_time(g_store, index_name,
                                                                       75, 1000, 2, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(2, results->results.count);
    TEST_ASSERT_EQUAL_UINT(0, results->results.data[0].document->id);
    TEST_ASSERT_EQUAL_INT64(300, results->results.data[0].document->timestamp);
    TEST_ASSERT_EQUAL_UINT(2, results->results.data[1].document->id);
    document_store_free_results(results);

    results = document_store_search_by_time(g_store, index_name, 75, 1000, 0, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(3, results->results.count);
    TEST_ASSERT_EQUAL_UINT(1, results->results.data[2].document->id);
    document_store_free_results(results);

    TEST_ASSERT_NULL(document_store_search_by_time(g_store, index_name, 1001, 2000, 10, NULL));
}

void test_document_store_update(void) {
    const char* index_name = "update_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT64(0, add_doc(index_name, "Original content", 0));

    float embedding[DIM];
    fill_embedding(embedding, DIM, 1);
    TEST_ASSERT_EQUAL_INT(0, document_store_update(g_store, index_name, 0, "Updated content",
                                                   embedding, DIM, "{\"updated\": true}"));

    document_t* doc = document_store_get(g_store, index_name, 0);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("Updated content", doc->content);
    TEST_ASSERT_NOT_NULL(strstr(doc->metadata_json, "updated"));
    document_store_free_document(doc);
}

void test_document_store_delete(void) {
    const char* index_name = "delete_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT64(0, add_doc(index_name, "Document to delete", 0));

    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, index_name, 0));
    TEST_ASSERT_NULL(document_store_get(g_store, index_name, 0));
    TEST_ASSERT_EQUAL_INT(-1, document_store_delete(g_store, index_name, 0));
}

void test_ids_never_repeat_after_delete_or_lost_vector_index(void) {
    const char* index_name = "id_test_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT64(0, add_doc(index_name, "first", 0));
    TEST_ASSERT_EQUAL_INT64(1, add_doc(index_name, "second", 1));
    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, index_name, 1));
    TEST_ASSERT_EQUAL_INT64(2, add_doc(index_name, "third", 2));

    /* An index that failed to load comes back empty; ids must not restart at 0. */
    vector_db_t* db = vector_db_service_get_database(services_get_vector_db(g_test_services));
    TEST_ASSERT_EQUAL_INT(VECTOR_DB_OK, vector_db_delete_index(db, index_name));
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT64(3, add_doc(index_name, "fourth", 3));

    document_t* doc = document_store_get(g_store, index_name, 0);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("first", doc->content);
    document_store_free_document(doc);
}

void test_dimension_mismatch_keeps_row_without_vector(void) {
    const char* index_name = "mismatch_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    float small[DIM / 2];
    fill_embedding(small, DIM / 2, 0);
    int64_t id = document_store_add(g_store, index_name, "wrong dimension", small, DIM / 2,
                                    "test", "unit_test", NULL, NULL);
    TEST_ASSERT_EQUAL_INT64(0, id);
    TEST_ASSERT_EQUAL_INT64(0, has_vector(index_name, id));

    id = document_store_add(g_store, index_name, "no embedding", NULL, 0, "test", "unit_test", NULL, NULL);
    TEST_ASSERT_EQUAL_INT64(1, id);
    TEST_ASSERT_EQUAL_INT64(0, has_vector(index_name, id));

    document_t* doc = document_store_get(g_store, index_name, 0);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("wrong dimension", doc->content);
    TEST_ASSERT_NULL(doc->embedding);
    document_store_free_document(doc);

    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, index_name, 0));
    TEST_ASSERT_NULL(document_store_get(g_store, index_name, 0));
}

void test_add_text_without_embeddings_stores_row_and_no_vector(void) {
    const char* index_name = "no_embeddings_index";
    g_test_services->document_store = g_store;
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));

    TEST_ASSERT_EQUAL_INT64(0, vector_db_service_add_text(g_test_services, index_name,
                                                          "stored without vectors", "text", "api", NULL, NULL));
    TEST_ASSERT_EQUAL_INT64(0, has_vector(index_name, 0));
    TEST_ASSERT_EQUAL_UINT(0, vector_db_service_get_index_size(services_get_vector_db(g_test_services),
                                                               index_name));
    g_test_services->document_store = NULL;
}

void test_fts_stays_in_sync_on_insert_update_delete(void) {
    const char* index_name = "fts_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT64(0, add_doc(index_name, "read failed with EAGAIN", 0));
    TEST_ASSERT_EQUAL_INT64(1, add_doc(index_name, "call vector_db_get_vector here", 1));

    TEST_ASSERT_EQUAL_INT64(1, fts_match_count("EAGAIN"));
    TEST_ASSERT_EQUAL_INT64(1, fts_match_count("\"vector_db_get_vector\""));

    TEST_ASSERT_EQUAL_INT(0, document_store_update(g_store, index_name, 0, "read failed with EINTR",
                                                   NULL, 0, NULL));
    TEST_ASSERT_EQUAL_INT64(0, fts_match_count("EAGAIN"));
    TEST_ASSERT_EQUAL_INT64(1, fts_match_count("EINTR"));

    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, index_name, 0));
    TEST_ASSERT_EQUAL_INT64(0, fts_match_count("EINTR"));
    TEST_ASSERT_EQUAL_INT64(1, fts_match_count("\"vector_db_get_vector\""));
}

static void doc_json_path(char* out, size_t len, const char* index_name, int id) {
    snprintf(out, len, "%s/documents/%s/doc_%d.json", g_test_home, index_name, id);
}

static void write_file(const char* path, const char* body) {
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(body, f);
    fclose(f);
}

static void write_fixture(const char* index_name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/documents", g_test_home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/documents/%s", g_test_home, index_name);
    mkdir(path, 0755);

    doc_json_path(path, sizeof(path), index_name, 0);
    write_file(path, "{\"id\": 0, \"content\": \"legacy zero\", \"type\": \"conversation\","
                     " \"source\": \"user\", \"timestamp\": 1700000000,"
                     " \"metadata\": {\"role\": \"user\"}}");
    doc_json_path(path, sizeof(path), index_name, 3);
    write_file(path, "{\"id\": 3, \"content\": \"legacy three\", \"type\": \"conversation\","
                     " \"source\": \"assistant\", \"timestamp\": 1700000100}");
}

static bool path_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void recreate_store(void) {
    document_store_destroy(g_store);
    g_store = document_store_create(g_dal);
    TEST_ASSERT_NOT_NULL(g_store);
}

static void assert_legacy_rows(const char* index_name) {
    TEST_ASSERT_EQUAL_INT64(2, query_int("SELECT COUNT(*) FROM documents WHERE index_name = ?",
                                         index_name, 0));
    document_t* doc = document_store_get(g_store, index_name, 0);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("legacy zero", doc->content);
    TEST_ASSERT_EQUAL_INT64(1700000000, doc->timestamp);
    TEST_ASSERT_EQUAL_STRING("user", doc->source);
    TEST_ASSERT_NOT_NULL(strstr(doc->metadata_json, "\"role\""));
    document_store_free_document(doc);

    doc = document_store_get(g_store, index_name, 3);
    TEST_ASSERT_NOT_NULL(doc);
    TEST_ASSERT_EQUAL_STRING("legacy three", doc->content);
    TEST_ASSERT_EQUAL_INT64(1700000100, doc->timestamp);
    document_store_free_document(doc);

    TEST_ASSERT_EQUAL_INT64(1, has_vector(index_name, 0));
    TEST_ASSERT_EQUAL_INT64(0, has_vector(index_name, 3));
}

static bool results_contain(const document_search_results_t* results, int64_t id) {
    for (size_t i = 0; i < results->results.count; i++) {
        if ((int64_t)results->results.data[i].document->id == id) return true;
    }
    return false;
}

void test_fts_matches_exact_identifiers_within_index(void) {
    const char* index_name = "fts_search_index";
    int64_t ident = add_doc(index_name, "call vector_db_get_vector to read a label", 0);
    add_doc(index_name, "the vector db can get a vector", 1);
    int64_t eagain = add_doc(index_name, "read failed with EAGAIN", 2);
    add_doc(index_name, "eagerly trying again", 3);
    add_doc("other_index", "EAGAIN in another index", 4);

    document_search_results_t* r = document_store_search_fts(g_store, index_name,
                                                             "vector_db_get_vector", 10, NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(1, r->results.count);
    TEST_ASSERT_EQUAL_INT64(ident, (int64_t)r->results.data[0].document->id);
    document_store_free_results(r);

    r = document_store_search_fts(g_store, index_name, "EAGAIN", 10, NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(1, r->results.count);
    TEST_ASSERT_EQUAL_INT64(eagain, (int64_t)r->results.data[0].document->id);
    TEST_ASSERT_EQUAL_STRING("read failed with EAGAIN", r->results.data[0].document->content);
    document_store_free_results(r);
}

void test_fts_query_syntax_never_errors(void) {
    const char* index_name = "fts_syntax_index";
    int64_t id = add_doc(index_name, "foo bar", 0);

    const char* queries[] = {"\"foo AND (", "foo*", "NEAR(foo", "col:foo", "^foo", "", "   ", "(", "\"\""};
    for (size_t i = 0; i < sizeof(queries) / sizeof(queries[0]); i++) {
        document_search_results_t* r = document_store_search_fts(g_store, index_name, queries[i], 5, NULL);
        TEST_ASSERT_NOT_NULL_MESSAGE(r, queries[i]);
        document_store_free_results(r);
    }

    document_search_results_t* r = document_store_search_fts(g_store, index_name, "\"foo AND (", 5, NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_TRUE(results_contain(r, id));
    document_store_free_results(r);
}

/* "both" is second in the FTS leg and third in the vector leg; "keyword" tops
 * the FTS leg and "nearest" tops the vector leg. "keyword"'s vector is far
 * enough away that more than a full candidate pool of filler documents sits
 * between it and the query. */
void test_hybrid_ranks_document_found_by_both_legs_first(void) {
    const char* index_name = "hybrid_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    int64_t keyword = add_doc(index_name, "alpha alpha alpha", 1000);
    int64_t nearest = add_doc(index_name, "nearest neighbour", 0);
    add_doc(index_name, "filler one", 1);
    int64_t both = add_doc(index_name, "alpha appears once in this longer sentence", 2);
    for (int i = 3; i < 30; i++) add_doc(index_name, "filler", i);

    float query[DIM];
    fill_embedding(query, DIM, 0);
    document_search_results_t* r = document_store_search_hybrid(g_store, index_name, "alpha",
                                                                query, DIM, 3, NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(3, r->results.count);
    TEST_ASSERT_EQUAL_INT64(both, (int64_t)r->results.data[0].document->id);
    TEST_ASSERT_TRUE(results_contain(r, keyword));
    TEST_ASSERT_TRUE(results_contain(r, nearest));
    TEST_ASSERT_TRUE(r->results.data[0].score > r->results.data[1].score);
    document_store_free_results(r);
}

void test_hybrid_without_query_embedding_runs_fts_leg_only(void) {
    const char* index_name = "hybrid_fts_only_index";
    add_doc(index_name, "nothing relevant", 0);
    int64_t match = add_doc(index_name, "the EAGAIN retry loop", 1);

    document_search_results_t* r = document_store_search_hybrid(g_store, index_name, "EAGAIN",
                                                                NULL, 0, 5, NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(1, r->results.count);
    TEST_ASSERT_EQUAL_INT64(match, (int64_t)r->results.data[0].document->id);
    document_store_free_results(r);
}

void test_json_import_preserves_ids_and_deletes_files_only_on_success(void) {
    const char* index_name = "legacy_index";
    char index_dir[512];
    snprintf(index_dir, sizeof(index_dir), "%s/documents/%s", g_test_home, index_name);

    /* HNSW holds labels 0..4 with only label 0 still live. */
    vector_db_t* db = vector_db_service_get_database(services_get_vector_db(g_test_services));
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    for (size_t label = 0; label < 5; label++) {
        float embedding[DIM];
        fill_embedding(embedding, DIM, (int)label);
        vector_t vec = {.data = embedding, .dimension = DIM};
        TEST_ASSERT_EQUAL_INT(VECTOR_DB_OK, vector_db_add_vector(db, index_name, &vec, label));
        if (label > 0) {
            TEST_ASSERT_EQUAL_INT(VECTOR_DB_OK, vector_db_delete_vector(db, index_name, label));
        }
    }

    write_fixture(index_name);
    char bad_path[512];
    doc_json_path(bad_path, sizeof(bad_path), index_name, 7);
    write_file(bad_path, "{\"id\": 7, \"content\": ");

    recreate_store();
    TEST_ASSERT_NULL(document_store_get(g_store, index_name, 0));
    TEST_ASSERT_TRUE(path_exists(bad_path));
    char good_path[512];
    doc_json_path(good_path, sizeof(good_path), index_name, 0);
    TEST_ASSERT_TRUE(path_exists(good_path));

    TEST_ASSERT_EQUAL_INT(0, unlink(bad_path));
    recreate_store();
    assert_legacy_rows(index_name);
    TEST_ASSERT_FALSE(path_exists(good_path));
    TEST_ASSERT_FALSE(path_exists(index_dir));

    /* A second import of the same files changes nothing. */
    write_fixture(index_name);
    recreate_store();
    assert_legacy_rows(index_name);
    TEST_ASSERT_FALSE(path_exists(index_dir));

    TEST_ASSERT_EQUAL_INT64(5, add_doc(index_name, "after import", 5));
}

static const document_index_info_t* find_index_info(const document_index_info_t* infos, size_t count,
                                                    const char* name) {
    for (size_t i = 0; i < count; i++) {
        if (strcmp(infos[i].name, name) == 0) return &infos[i];
    }
    return NULL;
}

void test_document_store_list_indices(void) {
    const char* indices[] = {"index1", "index2", "index3"};
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, indices[i], DIM, 1000));
    }

    size_t count = 0;
    document_index_info_t* index_list = document_store_list_indices(g_store, &count);
    TEST_ASSERT_NOT_NULL(index_list);
    TEST_ASSERT_TRUE(count >= 3);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_NOT_NULL(find_index_info(index_list, count, indices[i]));
    }
    document_store_free_index_info(index_list, count);
}

void test_list_indices_reports_counts_and_ranges_after_deletes(void) {
    const char* memory = "memory_proj";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, memory, DIM, 1000));
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT64(i, add_doc(memory, "memory row", i));
    }
    TEST_ASSERT_EQUAL_INT64(3, document_store_add(g_store, memory, "no vector", NULL, 0,
                                                  "test", "unit_test", NULL, NULL));
    set_timestamp(memory, 0, 100);
    set_timestamp(memory, 1, 200);
    set_timestamp(memory, 2, 300);
    set_timestamp(memory, 3, 400);
    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, memory, 0));
    TEST_ASSERT_EQUAL_INT(0, document_store_delete(g_store, memory, 3));

    /* Rows written with embeddings off leave no vector index behind. */
    const char* rows_only = "conversations_rows_only";
    TEST_ASSERT_EQUAL_INT64(0, document_store_add(g_store, rows_only, "hello", NULL, 0,
                                                  "conversation", "user", NULL, NULL));
    set_timestamp(rows_only, 0, 50);

    const char* vectors_only = "vectors_only";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, vectors_only, DIM, 1000));

    size_t count = 0;
    document_index_info_t* infos = document_store_list_indices(g_store, &count);
    TEST_ASSERT_NOT_NULL(infos);
    TEST_ASSERT_EQUAL_UINT(3, count);

    const document_index_info_t* m = find_index_info(infos, count, memory);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT(2, m->count);
    TEST_ASSERT_EQUAL_UINT(2, m->with_vectors);
    TEST_ASSERT_EQUAL_INT64(200, m->first_timestamp);
    TEST_ASSERT_EQUAL_INT64(300, m->last_timestamp);

    const document_index_info_t* r = find_index_info(infos, count, rows_only);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(1, r->count);
    TEST_ASSERT_EQUAL_UINT(0, r->with_vectors);
    TEST_ASSERT_EQUAL_INT64(50, r->first_timestamp);
    TEST_ASSERT_EQUAL_INT64(50, r->last_timestamp);

    const document_index_info_t* v = find_index_info(infos, count, vectors_only);
    TEST_ASSERT_NOT_NULL(v);
    TEST_ASSERT_EQUAL_UINT(0, v->count);
    TEST_ASSERT_EQUAL_INT64(0, v->first_timestamp);

    document_store_free_index_info(infos, count);
}

void test_index_kind_comes_from_name_prefix(void) {
    TEST_ASSERT_EQUAL_STRING("memory", document_index_kind("memory_scaffold_abc"));
    TEST_ASSERT_EQUAL_STRING("memory", document_index_kind("memory_user"));
    TEST_ASSERT_EQUAL_STRING("conversation", document_index_kind("conversations_scaffold_abc"));
    TEST_ASSERT_EQUAL_STRING("conversation", document_index_kind("conversations_unscoped"));
    TEST_ASSERT_EQUAL_STRING("legacy_memory", document_index_kind("long_term_memory"));
    TEST_ASSERT_EQUAL_STRING("documents", document_index_kind("documents"));
    TEST_ASSERT_EQUAL_STRING("other", document_index_kind("my_notes"));
    TEST_ASSERT_EQUAL_STRING("other", document_index_kind("memory"));
}

static int64_t add_message(const char* index_name, const char* role, const char* content,
                           const char* session_id, int64_t timestamp) {
    int64_t id = document_store_add(g_store, index_name, content, NULL, 0,
                                    "conversation", role, NULL, session_id);
    TEST_ASSERT_TRUE(id >= 0);
    set_timestamp(index_name, id, timestamp);
    return id;
}

void test_list_sessions_groups_two_sessions_and_legacy_rows(void) {
    const char* index_name = "conversations_sessions";
    add_message(index_name, "user", "legacy question", NULL, 10);
    add_message(index_name, "assistant", "legacy answer", NULL, 20);
    add_message(index_name, "assistant", "greeting before any user message", "sess-a", 100);
    add_message(index_name, "user", "first question in a", "sess-a", 110);
    add_message(index_name, "user", "second question in a", "sess-a", 120);
    add_message(index_name, "user", "only question in b", "sess-b", 200);
    add_message(index_name, "assistant", "answer in b", "sess-b", 210);
    add_message("conversations_other", "user", "other index", "sess-a", 500);

    size_t count = 0;
    document_session_t* sessions = document_store_list_sessions(g_store, index_name, 0, &count);
    TEST_ASSERT_NOT_NULL(sessions);
    TEST_ASSERT_EQUAL_UINT(3, count);

    TEST_ASSERT_EQUAL_STRING("sess-b", sessions[0].session_id);
    TEST_ASSERT_EQUAL_UINT(2, sessions[0].message_count);
    TEST_ASSERT_EQUAL_INT64(200, sessions[0].first_timestamp);
    TEST_ASSERT_EQUAL_INT64(210, sessions[0].last_timestamp);
    TEST_ASSERT_EQUAL_STRING("only question in b", sessions[0].preview);

    TEST_ASSERT_EQUAL_STRING("sess-a", sessions[1].session_id);
    TEST_ASSERT_EQUAL_UINT(3, sessions[1].message_count);
    TEST_ASSERT_EQUAL_INT64(100, sessions[1].first_timestamp);
    TEST_ASSERT_EQUAL_INT64(120, sessions[1].last_timestamp);
    TEST_ASSERT_EQUAL_STRING("first question in a", sessions[1].preview);

    TEST_ASSERT_EQUAL_STRING(DOCUMENT_STORE_LEGACY_SESSION, sessions[2].session_id);
    TEST_ASSERT_EQUAL_UINT(2, sessions[2].message_count);
    TEST_ASSERT_EQUAL_INT64(10, sessions[2].first_timestamp);
    TEST_ASSERT_EQUAL_INT64(20, sessions[2].last_timestamp);
    TEST_ASSERT_EQUAL_STRING("legacy question", sessions[2].preview);
    document_store_free_sessions(sessions, count);

    sessions = document_store_list_sessions(g_store, index_name, 1, &count);
    TEST_ASSERT_EQUAL_UINT(1, count);
    TEST_ASSERT_EQUAL_STRING("sess-b", sessions[0].session_id);
    document_store_free_sessions(sessions, count);
}

static size_t utf8_codepoints(const char* s) {
    size_t n = 0;
    for (; *s != '\0'; s++) {
        if (((unsigned char)*s & 0xC0) != 0x80) n++;
    }
    return n;
}

void test_session_preview_is_200_characters_cut_on_utf8_boundary(void) {
    const char* index_name = "conversations_preview";
    /* 199 ASCII bytes then 3-byte characters: a byte cut at 200 would split one. */
    char message[512];
    memset(message, 'a', 199);
    message[199] = '\0';
    strcat(message, "\xe2\x82\xac\xe2\x82\xac\xe2\x82\xac");
    add_message(index_name, "user", message, "sess-utf8", 100);

    size_t count = 0;
    document_session_t* sessions = document_store_list_sessions(g_store, index_name, 0, &count);
    TEST_ASSERT_EQUAL_UINT(1, count);
    TEST_ASSERT_EQUAL_UINT(200, utf8_codepoints(sessions[0].preview));
    TEST_ASSERT_EQUAL_UINT(202, strlen(sessions[0].preview));
    TEST_ASSERT_EQUAL_STRING("\xe2\x82\xac", sessions[0].preview + 199);
    document_store_free_sessions(sessions, count);
}

void test_list_sessions_reports_content_bytes_and_vectors(void) {
    const char* index_name = "conversations_sizes";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    add_message(index_name, "user", "12345", "sess-a", 100);
    TEST_ASSERT_TRUE(add_doc(index_name, "1234567890", 1) >= 0);
    sqlite_dal_exec(g_dal, "UPDATE documents SET session_id = 'sess-a'"
                           " WHERE index_name = 'conversations_sizes' AND has_vector = 1;");

    size_t count = 0;
    document_session_t* sessions = document_store_list_sessions(g_store, index_name, 0, &count);
    TEST_ASSERT_EQUAL_UINT(1, count);
    TEST_ASSERT_EQUAL_UINT(2, sessions[0].message_count);
    TEST_ASSERT_EQUAL_UINT(15, sessions[0].content_bytes);
    TEST_ASSERT_EQUAL_UINT(1, sessions[0].with_vectors);
    document_store_free_sessions(sessions, count);
}

static bool file_exists(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_test_home, name);
    return access(path, F_OK) == 0;
}

void test_delete_session_removes_only_that_session(void) {
    const char* index_name = "conversations_delete_session";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    int64_t vec_id = add_doc(index_name, "vectored in a", 0);
    TEST_ASSERT_TRUE(vec_id >= 0);
    sqlite_dal_exec(g_dal, "UPDATE documents SET session_id = 'sess-a'"
                           " WHERE index_name = 'conversations_delete_session';");
    add_message(index_name, "user", "plain in a", "sess-a", 100);
    add_message(index_name, "user", "kept in b", "sess-b", 200);
    add_message(index_name, "user", "legacy row", NULL, 10);

    TEST_ASSERT_EQUAL_INT(2, document_store_delete_session(g_store, index_name, "sess-a"));
    vector_db_t* db = vector_db_service_get_database(services_get_vector_db(g_test_services));
    TEST_ASSERT_NOT_EQUAL(VECTOR_DB_OK, vector_db_delete_vector(db, index_name, (size_t)vec_id));
    TEST_ASSERT_EQUAL_INT64(0, fts_match_count("vectored"));
    TEST_ASSERT_EQUAL_INT(0, document_store_delete_session(g_store, index_name, "sess-a"));

    TEST_ASSERT_EQUAL_INT(1, document_store_delete_session(g_store, index_name, DOCUMENT_STORE_LEGACY_SESSION));
    TEST_ASSERT_EQUAL_INT64(1, query_int("SELECT COUNT(*) FROM documents WHERE index_name = ?", index_name, 0));
}

void test_delete_index_removes_rows_fts_and_files(void) {
    const char* index_name = "doomed_index";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, "kept_index", DIM, 1000));
    TEST_ASSERT_TRUE(add_doc(index_name, "zebracorn content", 0) >= 0);
    TEST_ASSERT_TRUE(add_doc("kept_index", "zebracorn kept", 1) >= 0);
    vector_db_t* db = vector_db_service_get_database(services_get_vector_db(g_test_services));
    TEST_ASSERT_EQUAL_INT(VECTOR_DB_OK, vector_db_save_all(db, g_test_home));
    TEST_ASSERT_TRUE(file_exists("doomed_index.index"));
    TEST_ASSERT_TRUE(file_exists("doomed_index.index.meta"));

    TEST_ASSERT_EQUAL_INT(0, document_store_delete_index(g_store, index_name));

    TEST_ASSERT_EQUAL_INT64(0, query_int("SELECT COUNT(*) FROM documents WHERE index_name = ?", index_name, 0));
    TEST_ASSERT_EQUAL_INT64(0, query_int("SELECT COUNT(*) FROM document_indexes WHERE name = ?", index_name, 0));
    TEST_ASSERT_EQUAL_INT64(1, fts_match_count("zebracorn"));
    TEST_ASSERT_FALSE(vector_db_has_index(db, index_name));
    TEST_ASSERT_FALSE(file_exists("doomed_index.index"));
    TEST_ASSERT_FALSE(file_exists("doomed_index.index.meta"));
    TEST_ASSERT_TRUE(file_exists("kept_index.index"));
    TEST_ASSERT_EQUAL_INT(-1, document_store_delete_index(g_store, index_name));
}

static bool all_in_session(document_search_results_t* r, const char* session_id) {
    for (size_t i = 0; i < r->results.count; i++) {
        const char* sid = r->results.data[i].document->session_id;
        if (session_id == NULL ? sid != NULL : (sid == NULL || strcmp(sid, session_id) != 0)) {
            return false;
        }
    }
    return true;
}

void test_session_filter_on_time_fts_and_hybrid_search(void) {
    const char* index_name = "conversations_filter";
    TEST_ASSERT_EQUAL_INT(0, document_store_ensure_index(g_store, index_name, DIM, 1000));
    float embedding[DIM];
    const char* sessions[] = {"sess-a", "sess-b", NULL};
    for (int i = 0; i < 6; i++) {
        fill_embedding(embedding, DIM, i);
        int64_t id = document_store_add(g_store, index_name, "deploy failed with EAGAIN",
                                        embedding, DIM, "conversation", "user", NULL,
                                        sessions[i % 3]);
        TEST_ASSERT_EQUAL_INT64(i, id);
        set_timestamp(index_name, id, 100 + i);
    }

    document_search_results_t* r = document_store_search_by_time(g_store, index_name, 0, 1000, 0, "sess-a");
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(2, r->results.count);
    TEST_ASSERT_EQUAL_UINT(3, r->results.data[0].document->id);
    TEST_ASSERT_EQUAL_UINT(0, r->results.data[1].document->id);
    TEST_ASSERT_TRUE(all_in_session(r, "sess-a"));
    document_store_free_results(r);

    r = document_store_search_by_time(g_store, index_name, 0, 1000, 0, DOCUMENT_STORE_LEGACY_SESSION);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(2, r->results.count);
    TEST_ASSERT_TRUE(all_in_session(r, NULL));
    document_store_free_results(r);

    TEST_ASSERT_NULL(document_store_search_by_time(g_store, index_name, 0, 1000, 0, "sess-none"));

    r = document_store_search_fts(g_store, index_name, "EAGAIN", 10, "sess-b");
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(2, r->results.count);
    TEST_ASSERT_TRUE(all_in_session(r, "sess-b"));
    document_store_free_results(r);

    fill_embedding(embedding, DIM, 0);
    r = document_store_search_hybrid(g_store, index_name, "EAGAIN", embedding, DIM, 10, "sess-b");
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(2, r->results.count);
    TEST_ASSERT_TRUE(all_in_session(r, "sess-b"));
    document_store_free_results(r);

    r = document_store_search(g_store, index_name, embedding, DIM, 1, "sess-b");
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT(1, r->results.count);
    TEST_ASSERT_TRUE(all_in_session(r, "sess-b"));
    document_store_free_results(r);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_document_store_create_requires_dal);
    RUN_TEST(test_document_store_services_accessor);
    RUN_TEST(test_document_store_add_and_get);
    RUN_TEST(test_document_store_search);
    RUN_TEST(test_search_drops_hits_beyond_the_relevance_floor);
    RUN_TEST(test_search_drops_only_hits_strictly_above_the_floor);
    RUN_TEST(test_search_returns_empty_when_nothing_is_within_the_floor);
    RUN_TEST(test_search_by_time_returns_newest_first_within_range_and_limit);
    RUN_TEST(test_document_store_update);
    RUN_TEST(test_document_store_delete);
    RUN_TEST(test_ids_never_repeat_after_delete_or_lost_vector_index);
    RUN_TEST(test_dimension_mismatch_keeps_row_without_vector);
    RUN_TEST(test_add_text_without_embeddings_stores_row_and_no_vector);
    RUN_TEST(test_fts_stays_in_sync_on_insert_update_delete);
    RUN_TEST(test_fts_matches_exact_identifiers_within_index);
    RUN_TEST(test_fts_query_syntax_never_errors);
    RUN_TEST(test_hybrid_ranks_document_found_by_both_legs_first);
    RUN_TEST(test_hybrid_without_query_embedding_runs_fts_leg_only);
    RUN_TEST(test_json_import_preserves_ids_and_deletes_files_only_on_success);
    RUN_TEST(test_document_store_list_indices);
    RUN_TEST(test_list_indices_reports_counts_and_ranges_after_deletes);
    RUN_TEST(test_index_kind_comes_from_name_prefix);
    RUN_TEST(test_list_sessions_groups_two_sessions_and_legacy_rows);
    RUN_TEST(test_session_preview_is_200_characters_cut_on_utf8_boundary);
    RUN_TEST(test_list_sessions_reports_content_bytes_and_vectors);
    RUN_TEST(test_delete_session_removes_only_that_session);
    RUN_TEST(test_delete_index_removes_rows_fts_and_files);
    RUN_TEST(test_session_filter_on_time_fts_and_hybrid_search);

    return UNITY_END();
}
