#include "unity.h"
#include "util/prompt_loader.h"
#include "util/config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ftw.h>
#include <limits.h>
#include "util/app_home.h"
#include <prompt_data.h>

// Store original directory to restore after tests
static char original_dir[4096];
static char original_home[4096];
static int had_home;
static const char *test_dir = "/tmp/test_prompt_loader_XXXXXX";
static char test_dir_path[PATH_MAX];

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st;
    (void)type;
    (void)ftw;
    remove(path);
    return 0;
}

static void make_dir(const char *path) {
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0755));
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(text, f);
    fclose(f);
}

static void join_path(char *out, const char *base, const char *rel) {
    size_t blen = strlen(base);
    size_t rlen = strlen(rel);
    TEST_ASSERT_TRUE(blen + 1 + rlen + 1 <= PATH_MAX);
    memcpy(out, base, blen);
    out[blen] = '/';
    memcpy(out + blen + 1, rel, rlen + 1);
}

static void make_subdir(const char *base, const char *rel) {
    char path[PATH_MAX];
    join_path(path, base, rel);
    make_dir(path);
}

static int count_occurrences(const char *haystack, const char *needle) {
    int n = 0;
    const char *p = haystack;
    size_t len = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += len;
    }
    return n;
}

void setUp(void) {
    // Save current directory
    if (getcwd(original_dir, sizeof(original_dir)) == NULL) {
        TEST_FAIL_MESSAGE("Failed to get current directory");
    }
    const char *home = getenv("HOME");
    had_home = home != NULL;
    if (had_home) snprintf(original_home, sizeof(original_home), "%s", home);

    // Create a unique temp directory for this test
    snprintf(test_dir_path, sizeof(test_dir_path), "%s", test_dir);
    if (mkdtemp(test_dir_path) == NULL) {
        TEST_FAIL_MESSAGE("Failed to create temp directory");
    }
    // Canonicalize so markers match realpath-resolved paths (e.g. /private/tmp
    // on macOS).
    char resolved_dir[PATH_MAX];
    if (realpath(test_dir_path, resolved_dir) == NULL) {
        TEST_FAIL_MESSAGE("Failed to resolve temp directory");
    }
    snprintf(test_dir_path, sizeof(test_dir_path), "%s", resolved_dir);

    // Change to temp directory
    if (chdir(test_dir_path) != 0) {
        TEST_FAIL_MESSAGE("Failed to change to temp directory");
    }

    // Hermetic discovery: the git root stops the ancestor walk here and HOME
    // points at the temp directory so real user-level files are never read.
    make_dir(".git");
    setenv("HOME", test_dir_path, 1);
    unsetenv("SCAFFOLD_HOME");
    app_home_init(NULL);
}

void tearDown(void) {
    // Return to original directory
    if (chdir(original_dir) != 0) {
        // Can't use TEST_FAIL here as tearDown shouldn't fail tests
        fprintf(stderr, "Warning: Failed to return to original directory\n");
    }

    // Remove the whole temp tree
    nftw(test_dir_path, remove_entry, 8, FTW_DEPTH | FTW_PHYS);

    if (had_home) setenv("HOME", original_home, 1);
    else unsetenv("HOME");

    app_home_cleanup();
}

void test_load_system_prompt_with_null_parameter(void) {
    int result = load_system_prompt(NULL, NULL);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_load_system_prompt_file_not_exists(void) {
    char *prompt_content = NULL;
    
    // Ensure AGENTS.md doesn't exist
    unlink("AGENTS.md");
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    // Should succeed with just the core system prompt
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain the core system prompt
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") != NULL);
    
    cleanup_system_prompt(&prompt_content);
}

void test_load_system_prompt_simple_content(void) {
    char *prompt_content = NULL;
    
    // Create test AGENTS.md file
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "You are a helpful assistant.");
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain both core prompt and user prompt
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "You are a helpful assistant.") != NULL);
    
    cleanup_system_prompt(&prompt_content);
    TEST_ASSERT_NULL(prompt_content);
}

void test_load_system_prompt_with_trailing_newlines(void) {
    char *prompt_content = NULL;
    
    // Create test AGENTS.md file with trailing newlines
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "You are a helpful assistant.\n\n\n");
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain core prompt and trimmed user prompt
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "You are a helpful assistant.") != NULL);
    // Should not contain the trailing newlines
    TEST_ASSERT_TRUE(strstr(prompt_content, "assistant.\n\n") == NULL);
    
    cleanup_system_prompt(&prompt_content);
}

void test_load_system_prompt_multiline_content(void) {
    char *prompt_content = NULL;
    
    // Create test AGENTS.md file with multiline content
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "You are a helpful assistant.\nAlways be polite and informative.\nRespond concisely.");
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain core prompt and full multiline user prompt
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "You are a helpful assistant.\nAlways be polite and informative.\nRespond concisely.") != NULL);
    
    cleanup_system_prompt(&prompt_content);
}

void test_load_system_prompt_empty_file(void) {
    char *prompt_content = NULL;
    
    // Create empty AGENTS.md file
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain only the core system prompt (no user content)
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") != NULL);
    
    cleanup_system_prompt(&prompt_content);
}

void test_load_system_prompt_with_whitespace_only(void) {
    char *prompt_content = NULL;
    
    // Create AGENTS.md file with only whitespace
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "   \n\t\n  \r\n");
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain only the core system prompt (whitespace trimmed away)
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") != NULL);
    
    cleanup_system_prompt(&prompt_content);
}

void test_cleanup_system_prompt_with_null_pointer(void) {
    // Should not crash
    cleanup_system_prompt(NULL);
    TEST_ASSERT_TRUE(1); // Just to have an assertion
}

void test_cleanup_system_prompt_with_null_content(void) {
    char *prompt_content = NULL;
    
    // Should not crash
    cleanup_system_prompt(&prompt_content);
    TEST_ASSERT_NULL(prompt_content);
}

void test_cleanup_system_prompt_with_allocated_content(void) {
    char *prompt_content = NULL;
    
    // Create test AGENTS.md file
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "Test content");
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    cleanup_system_prompt(&prompt_content);
    TEST_ASSERT_NULL(prompt_content);
}

void test_load_system_prompt_large_content(void) {
    char *prompt_content = NULL;
    
    // Create test AGENTS.md file with larger content
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    
    // Write a reasonably large prompt
    for (int i = 0; i < 100; i++) {
        fprintf(test_file, "Line %d: You are a helpful assistant with detailed knowledge. ", i);
    }
    fclose(test_file);
    
    int result = load_system_prompt(&prompt_content, NULL);
    
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);
    
    // Should contain core prompt plus the large user content
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "Line 0: You are a helpful assistant") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "Line 99: You are a helpful assistant") != NULL);
    TEST_ASSERT_TRUE(strlen(prompt_content) > 1000); // Should be a large string
    
    cleanup_system_prompt(&prompt_content);
}

void test_core_system_prompt_always_present(void) {
    char *prompt_content = NULL;

    // Test with no file
    unlink("AGENTS.md");
    int result = load_system_prompt(&prompt_content, NULL);
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // Core prompt should always be present
    TEST_ASSERT_TRUE(strstr(prompt_content, SYSTEM_PROMPT_TEXT) != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") != NULL);

    cleanup_system_prompt(&prompt_content);
}

void test_file_reference_expansion_simple(void) {
    char *prompt_content = NULL;

    // Create a referenced file
    FILE *ref_file = fopen("DETAILS.md", "w");
    TEST_ASSERT_NOT_NULL(ref_file);
    fprintf(ref_file, "This is the details content.");
    fclose(ref_file);

    // Create AGENTS.md with a file reference
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "See @DETAILS.md for more info.");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // Should contain the expanded content with file tags
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"DETAILS.md\">") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "This is the details content.") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "</file>") != NULL);
    // Original @DETAILS.md should be replaced
    TEST_ASSERT_TRUE(strstr(prompt_content, "@DETAILS.md") == NULL);

    cleanup_system_prompt(&prompt_content);
    unlink("DETAILS.md");
}

void test_file_reference_missing_file_silent_fail(void) {
    char *prompt_content = NULL;

    // Create AGENTS.md with a reference to non-existent file
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "See @NONEXISTENT.md for details.");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // The @NONEXISTENT.md should remain unchanged (silent fail)
    TEST_ASSERT_TRUE(strstr(prompt_content, "@NONEXISTENT.md") != NULL);

    cleanup_system_prompt(&prompt_content);
}

void test_file_reference_multiple_references(void) {
    char *prompt_content = NULL;

    // Create referenced files
    FILE *file1 = fopen("FILE1.md", "w");
    TEST_ASSERT_NOT_NULL(file1);
    fprintf(file1, "Content from file 1.");
    fclose(file1);

    FILE *file2 = fopen("FILE2.md", "w");
    TEST_ASSERT_NOT_NULL(file2);
    fprintf(file2, "Content from file 2.");
    fclose(file2);

    // Create AGENTS.md with multiple references
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "First: @FILE1.md\nSecond: @FILE2.md");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // Both files should be expanded
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"FILE1.md\">") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "Content from file 1.") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"FILE2.md\">") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "Content from file 2.") != NULL);

    cleanup_system_prompt(&prompt_content);
    unlink("FILE1.md");
    unlink("FILE2.md");
}

void test_file_reference_with_subdirectory(void) {
    char *prompt_content = NULL;

    // Create subdirectory and file
    mkdir("subdir", 0755);
    FILE *ref_file = fopen("subdir/NESTED.md", "w");
    TEST_ASSERT_NOT_NULL(ref_file);
    fprintf(ref_file, "Nested file content.");
    fclose(ref_file);

    // Create AGENTS.md with subdirectory reference
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "See @subdir/NESTED.md for nested content.");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // Should expand the nested file
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"subdir/NESTED.md\">") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "Nested file content.") != NULL);

    cleanup_system_prompt(&prompt_content);
    unlink("subdir/NESTED.md");
    rmdir("subdir");
}

void test_file_reference_no_recursive_expansion(void) {
    char *prompt_content = NULL;

    // Create a file that itself contains an @ reference
    FILE *ref_file = fopen("OUTER.md", "w");
    TEST_ASSERT_NOT_NULL(ref_file);
    fprintf(ref_file, "This references @INNER.md which should NOT be expanded.");
    fclose(ref_file);

    // Create the inner file (should not be expanded)
    FILE *inner_file = fopen("INNER.md", "w");
    TEST_ASSERT_NOT_NULL(inner_file);
    fprintf(inner_file, "Inner content that should not appear.");
    fclose(inner_file);

    // Create AGENTS.md referencing the outer file
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "See @OUTER.md for info.");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // OUTER.md should be expanded
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"OUTER.md\">") != NULL);
    // The @INNER.md reference should remain as-is (not expanded)
    TEST_ASSERT_TRUE(strstr(prompt_content, "@INNER.md") != NULL);
    // Inner content should NOT appear
    TEST_ASSERT_TRUE(strstr(prompt_content, "Inner content that should not appear.") == NULL);

    cleanup_system_prompt(&prompt_content);
    unlink("OUTER.md");
    unlink("INNER.md");
}

void test_file_reference_mixed_existing_and_missing(void) {
    char *prompt_content = NULL;

    // Create only one of the referenced files
    FILE *ref_file = fopen("EXISTS.md", "w");
    TEST_ASSERT_NOT_NULL(ref_file);
    fprintf(ref_file, "This file exists.");
    fclose(ref_file);

    // Create AGENTS.md with mixed references
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "File 1: @EXISTS.md\nFile 2: @MISSING.md");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // EXISTS.md should be expanded
    TEST_ASSERT_TRUE(strstr(prompt_content, "<file name=\"EXISTS.md\">") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "This file exists.") != NULL);
    // MISSING.md should remain as @MISSING.md
    TEST_ASSERT_TRUE(strstr(prompt_content, "@MISSING.md") != NULL);

    cleanup_system_prompt(&prompt_content);
    unlink("EXISTS.md");
}

void test_file_reference_at_sign_not_filename(void) {
    char *prompt_content = NULL;

    // Create AGENTS.md with @ signs that aren't file references
    FILE *test_file = fopen("AGENTS.md", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    fprintf(test_file, "Email: user@example.com\nTwitter: @handle\nPrice: $5 @ store");
    fclose(test_file);

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // These should remain unchanged (not treated as file references)
    TEST_ASSERT_TRUE(strstr(prompt_content, "user@example.com") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "@handle") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "$5 @ store") != NULL);

    cleanup_system_prompt(&prompt_content);
}


void test_system_prompt_mentions_commit_reporting(void) {
    char *prompt_content = NULL;

    unlink("AGENTS.md");
    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    /* The system prompt must instruct the agent to report commits in its summary. */
    TEST_ASSERT_TRUE(strstr(prompt_content, "say so in your summary") != NULL);

    cleanup_system_prompt(&prompt_content);
}

void test_live_section_follows_about_scaffold(void) {
    char *prompt_content = NULL;

    unlink("AGENTS.md");
    TEST_ASSERT_EQUAL(0, load_system_prompt(&prompt_content, "- LIVE SECTION\n"));

    char *live = strstr(prompt_content, "- LIVE SECTION\n");
    TEST_ASSERT_NOT_NULL(live);
    TEST_ASSERT_EQUAL_PTR(prompt_content + strlen(SYSTEM_PROMPT_TEXT), live);
    TEST_ASSERT_TRUE(live < strstr(prompt_content, "## Platform Information"));

    cleanup_system_prompt(&prompt_content);
}

void test_system_prompt_forbids_searching_for_own_features(void) {
    TEST_ASSERT_NOT_NULL(strstr(SYSTEM_PROMPT_TEXT, "is about you"));
    TEST_ASSERT_NOT_NULL(strstr(SYSTEM_PROMPT_TEXT, "never search the user's files or home directory"));
}

void test_platform_info_present(void) {
    char *prompt_content = NULL;

    // Ensure no AGENTS.md file
    unlink("AGENTS.md");

    int result = load_system_prompt(&prompt_content, NULL);

    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_NOT_NULL(prompt_content);

    // Platform information section should be present
    TEST_ASSERT_TRUE(strstr(prompt_content, "## Platform Information:") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "- Architecture:") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "- Operating System:") != NULL);
    TEST_ASSERT_TRUE(strstr(prompt_content, "- Working Directory:") != NULL);

    cleanup_system_prompt(&prompt_content);
}

void test_project_skills_listed_before_user_instructions(void) {
    mkdir(".claude", 0755);
    mkdir(".claude/skills", 0755);
    mkdir(".claude/skills/demo", 0755);
    FILE *f = fopen(".claude/skills/demo/SKILL.md", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("---\nname: demo\ndescription: Demo skill for tests\n---\nBody\n", f);
    fclose(f);

    char *prompt_content = NULL;
    int result = load_system_prompt(&prompt_content, NULL);

    unlink(".claude/skills/demo/SKILL.md");
    rmdir(".claude/skills/demo");
    rmdir(".claude/skills");
    rmdir(".claude");

    TEST_ASSERT_EQUAL(0, result);
    char *skill = strstr(prompt_content, "Demo skill for tests");
    char *user = strstr(prompt_content, "# User Instructions");
    TEST_ASSERT_NOT_NULL(skill);
    TEST_ASSERT_NOT_NULL(user);
    TEST_ASSERT_TRUE(skill < user);
    TEST_ASSERT_NOT_NULL(strstr(prompt_content, "/.claude/skills/demo/SKILL.md): Demo skill for tests"));

    cleanup_system_prompt(&prompt_content);
}

static void real_root(char *out, size_t out_size) {
    (void)out_size;
    TEST_ASSERT_NOT_NULL(realpath(test_dir_path, out));
}

static void source_marker(char *out, const char *path) {
    size_t plen = strlen(path);
    TEST_ASSERT_TRUE(plen + 4 <= PATH_MAX);
    memcpy(out, "## ", 3);
    memcpy(out + 3, path, plen + 1);
}

void test_agents_files_defaults_precedence(void) {
    char root[PATH_MAX], app_home[PATH_MAX], user_home[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(app_home, root, "apphome");
    join_path(user_home, root, "userhome");
    make_dir(app_home);
    make_dir(user_home);
    make_subdir(user_home, ".agents");
    make_subdir(user_home, ".claude");
    make_subdir(user_home, ".codex");
    make_subdir(user_home, ".pi");
    make_subdir(user_home, ".pi/agent");

    join_path(path, app_home, "AGENTS.md");
    write_text(path, "scaffold default");
    join_path(path, user_home, ".agents/AGENTS.md");
    write_text(path, "agents default");
    join_path(path, user_home, ".claude/CLAUDE.md");
    write_text(path, "claude default");
    join_path(path, user_home, ".codex/AGENTS.md");
    write_text(path, "codex default");
    join_path(path, user_home, ".pi/agent/AGENTS.md");
    write_text(path, "pi default");

    char paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    size_t n = prompt_loader_agents_files(root, app_home, user_home, paths,
                                          PROMPT_LOADER_MAX_AGENTS_FILES);
    TEST_ASSERT_EQUAL_size_t(5, n);

    char expected[5][PATH_MAX];
    join_path(expected[0], app_home, "AGENTS.md");
    join_path(expected[1], user_home, ".agents/AGENTS.md");
    join_path(expected[2], user_home, ".claude/CLAUDE.md");
    join_path(expected[3], user_home, ".codex/AGENTS.md");
    join_path(expected[4], user_home, ".pi/agent/AGENTS.md");
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_STRING(expected[i], paths[i]);
    }
}

void test_agents_files_walk_up_broadest_first(void) {
    char root[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, "AGENTS.md");
    write_text(path, "root");
    join_path(path, root, "a");
    make_dir(path);
    join_path(path, root, "a/AGENTS.md");
    write_text(path, "a");
    join_path(path, root, "a/b");
    make_dir(path);
    join_path(path, root, "a/b/AGENTS.md");
    write_text(path, "b");

    char cwd[PATH_MAX], paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    join_path(cwd, root, "a/b");
    size_t n = prompt_loader_agents_files(cwd, NULL, NULL, paths,
                                          PROMPT_LOADER_MAX_AGENTS_FILES);
    TEST_ASSERT_EQUAL_size_t(3, n);

    char expected[3][PATH_MAX];
    join_path(expected[0], root, "AGENTS.md");
    join_path(expected[1], root, "a/AGENTS.md");
    join_path(expected[2], root, "a/b/AGENTS.md");
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_STRING(expected[i], paths[i]);
    }
}

void test_agents_files_stops_at_git_root(void) {
    char root[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, "outer");
    make_dir(path);
    join_path(path, root, "outer/AGENTS.md");
    write_text(path, "outside the repo");
    join_path(path, root, "outer/repo");
    make_dir(path);
    join_path(path, root, "outer/repo/.git");
    make_dir(path);
    join_path(path, root, "outer/repo/AGENTS.md");
    write_text(path, "repo root");
    join_path(path, root, "outer/repo/sub");
    make_dir(path);
    join_path(path, root, "outer/repo/sub/AGENTS.md");
    write_text(path, "repo sub");

    char cwd[PATH_MAX], paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    join_path(cwd, root, "outer/repo/sub");
    size_t n = prompt_loader_agents_files(cwd, NULL, NULL, paths,
                                          PROMPT_LOADER_MAX_AGENTS_FILES);
    TEST_ASSERT_EQUAL_size_t(2, n);

    char expected[2][PATH_MAX];
    join_path(expected[0], root, "outer/repo/AGENTS.md");
    join_path(expected[1], root, "outer/repo/sub/AGENTS.md");
    TEST_ASSERT_EQUAL_STRING(expected[0], paths[0]);
    TEST_ASSERT_EQUAL_STRING(expected[1], paths[1]);
}

void test_agents_files_walks_past_non_git_parents_to_git_root(void) {
    char root[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, "p");
    make_dir(path);
    join_path(path, root, "p/AGENTS.md");
    write_text(path, "p");
    join_path(path, root, "p/c");
    make_dir(path);
    join_path(path, root, "p/c/AGENTS.md");
    write_text(path, "c");

    char cwd[PATH_MAX], paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    join_path(cwd, root, "p/c");
    size_t n = prompt_loader_agents_files(cwd, NULL, NULL, paths,
                                          PROMPT_LOADER_MAX_AGENTS_FILES);
    TEST_ASSERT_EQUAL_size_t(2, n);

    char expected[2][PATH_MAX];
    join_path(expected[0], root, "p/AGENTS.md");
    join_path(expected[1], root, "p/c/AGENTS.md");
    TEST_ASSERT_EQUAL_STRING(expected[0], paths[0]);
    TEST_ASSERT_EQUAL_STRING(expected[1], paths[1]);
}

void test_agents_files_symlink_dedup(void) {
    char root[PATH_MAX], app_home[PATH_MAX], user_home[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(app_home, root, "apphome");
    join_path(user_home, root, "userhome");
    make_dir(app_home);
    make_dir(user_home);
    join_path(path, user_home, ".claude");
    make_dir(path);

    char shared[PATH_MAX];
    join_path(shared, root, "shared.md");
    write_text(shared, "shared dotfiles instructions");

    join_path(path, app_home, "AGENTS.md");
    TEST_ASSERT_EQUAL_INT(0, symlink(shared, path));
    join_path(path, user_home, ".claude/CLAUDE.md");
    TEST_ASSERT_EQUAL_INT(0, symlink(shared, path));

    char paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    size_t n = prompt_loader_agents_files(root, app_home, user_home, paths,
                                          PROMPT_LOADER_MAX_AGENTS_FILES);
    TEST_ASSERT_EQUAL_size_t(1, n);

    char expected[PATH_MAX];
    join_path(expected, app_home, "AGENTS.md");
    TEST_ASSERT_EQUAL_STRING(expected, paths[0]);
}

void test_agents_files_missing_and_null_inputs(void) {
    char paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    TEST_ASSERT_EQUAL_size_t(0, prompt_loader_agents_files(NULL, NULL, NULL, paths,
                                                           PROMPT_LOADER_MAX_AGENTS_FILES));
    TEST_ASSERT_EQUAL_size_t(0, prompt_loader_agents_files(test_dir_path, NULL, NULL, paths, 0));

    char root[PATH_MAX], empty[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(empty, root, "empty_home");
    make_dir(empty);
    TEST_ASSERT_EQUAL_size_t(0, prompt_loader_agents_files(empty, empty, empty, paths,
                                                           PROMPT_LOADER_MAX_AGENTS_FILES));
}

void test_agents_files_cap_keeps_nearest(void) {
    char root[PATH_MAX], app_home[PATH_MAX], user_home[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(app_home, root, "apphome");
    join_path(user_home, root, "userhome");
    make_dir(app_home);
    make_dir(user_home);

    join_path(path, app_home, "AGENTS.md");
    write_text(path, "scaffold default");
    join_path(path, root, "AGENTS.md");
    write_text(path, "root");
    join_path(path, root, "a");
    make_dir(path);
    join_path(path, root, "a/AGENTS.md");
    write_text(path, "a");
    join_path(path, root, "a/b");
    make_dir(path);
    join_path(path, root, "a/b/AGENTS.md");
    write_text(path, "b");

    char cwd[PATH_MAX], paths[PROMPT_LOADER_MAX_AGENTS_FILES][PATH_MAX];
    join_path(cwd, root, "a/b");
    size_t n = prompt_loader_agents_files(cwd, app_home, user_home, paths, 3);
    TEST_ASSERT_EQUAL_size_t(3, n);

    char expected[3][PATH_MAX];
    join_path(expected[0], app_home, "AGENTS.md");
    join_path(expected[1], root, "a/AGENTS.md");
    join_path(expected[2], root, "a/b/AGENTS.md");
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_STRING(expected[i], paths[i]);
    }
}

void test_agents_md_parent_and_cwd_combined(void) {
    char root[PATH_MAX], path[PATH_MAX], root_file[PATH_MAX], sub_file[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(root_file, root, "AGENTS.md");
    write_text(root_file, "Root rules");
    join_path(path, root, "sub");
    make_dir(path);
    join_path(sub_file, root, "sub/AGENTS.md");
    write_text(sub_file, "Sub rules");
    TEST_ASSERT_EQUAL_INT(0, chdir("sub"));

    char *prompt_content = NULL;
    TEST_ASSERT_EQUAL(0, load_system_prompt(&prompt_content, NULL));
    TEST_ASSERT_NOT_NULL(prompt_content);

    char root_marker[PATH_MAX], sub_marker[PATH_MAX];
    source_marker(root_marker, root_file);
    source_marker(sub_marker, sub_file);
    char *rm = strstr(prompt_content, root_marker);
    char *rr = strstr(prompt_content, "Root rules");
    char *sm = strstr(prompt_content, sub_marker);
    char *sr = strstr(prompt_content, "Sub rules");
    TEST_ASSERT_NOT_NULL(rm);
    TEST_ASSERT_NOT_NULL(rr);
    TEST_ASSERT_NOT_NULL(sm);
    TEST_ASSERT_NOT_NULL(sr);
    TEST_ASSERT_TRUE(rm < rr);
    TEST_ASSERT_TRUE(rr < sm);
    TEST_ASSERT_TRUE(sm < sr);
    TEST_ASSERT_TRUE(strstr(prompt_content, "# User Instructions") < rm);

    cleanup_system_prompt(&prompt_content);
}

void test_agents_md_parent_file_reference_relative_to_file(void) {
    char root[PATH_MAX], path[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, "docs");
    make_dir(path);
    join_path(path, root, "docs/REF.md");
    write_text(path, "Referenced from parent.");
    join_path(path, root, "AGENTS.md");
    write_text(path, "See @docs/REF.md for details.");
    join_path(path, root, "sub");
    make_dir(path);
    TEST_ASSERT_EQUAL_INT(0, chdir("sub"));

    char *prompt_content = NULL;
    TEST_ASSERT_EQUAL(0, load_system_prompt(&prompt_content, NULL));
    TEST_ASSERT_NOT_NULL(prompt_content);
    TEST_ASSERT_NOT_NULL(strstr(prompt_content, "<file name=\"docs/REF.md\">"));
    TEST_ASSERT_NOT_NULL(strstr(prompt_content, "Referenced from parent."));
    TEST_ASSERT_NULL(strstr(prompt_content, "@docs/REF.md"));

    cleanup_system_prompt(&prompt_content);
}

void test_agents_md_user_default_before_project(void) {
    char root[PATH_MAX], path[PATH_MAX], claude_file[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, ".claude");
    make_dir(path);
    join_path(claude_file, root, ".claude/CLAUDE.md");
    write_text(claude_file, "Global rules");
    join_path(path, root, "AGENTS.md");
    write_text(path, "Project rules");

    char *prompt_content = NULL;
    TEST_ASSERT_EQUAL(0, load_system_prompt(&prompt_content, NULL));
    TEST_ASSERT_NOT_NULL(prompt_content);

    char marker[PATH_MAX];
    source_marker(marker, claude_file);
    char *gm = strstr(prompt_content, marker);
    char *gr = strstr(prompt_content, "Global rules");
    char *pr = strstr(prompt_content, "Project rules");
    TEST_ASSERT_NOT_NULL(gm);
    TEST_ASSERT_NOT_NULL(gr);
    TEST_ASSERT_NOT_NULL(pr);
    TEST_ASSERT_TRUE(gm < gr);
    TEST_ASSERT_TRUE(gr < pr);

    cleanup_system_prompt(&prompt_content);
}

void test_agents_md_symlinked_defaults_read_once(void) {
    char root[PATH_MAX], path[PATH_MAX], link[PATH_MAX];
    real_root(root, sizeof(root));
    join_path(path, root, ".local");
    make_dir(path);
    join_path(path, root, ".local/scaffold");
    make_dir(path);
    join_path(path, root, ".claude");
    make_dir(path);
    join_path(path, root, "dotfiles.md");
    write_text(path, "Shared dotfiles rules");

    join_path(link, root, ".local/scaffold/AGENTS.md");
    TEST_ASSERT_EQUAL_INT(0, symlink(path, link));
    join_path(link, root, ".claude/CLAUDE.md");
    TEST_ASSERT_EQUAL_INT(0, symlink(path, link));

    char *prompt_content = NULL;
    TEST_ASSERT_EQUAL(0, load_system_prompt(&prompt_content, NULL));
    TEST_ASSERT_NOT_NULL(prompt_content);
    TEST_ASSERT_EQUAL_INT(1, count_occurrences(prompt_content, "Shared dotfiles rules"));

    cleanup_system_prompt(&prompt_content);
}

void test_generate_model_configs_table_lists_configs(void) {
    write_text("test_prompt_config.json",
        "{\"model_configs\": {"
        "\"local-qwen\": {\"model\": \"qwen3-27b\"},"
        "\"claude-sonnet\": {\"model\": \"claude-sonnet-4-20250514\"}"
        "}}");

    // Capture results and clean up before asserting: Unity asserts bail
    // via longjmp, so asserts before cleanup would leave the global
    // config initialized and the fixture file behind on failure.
    int init_rc = config_init();
    int load_rc = init_rc == 0 ? config_load_from_file("test_prompt_config.json") : -1;

    char *table = generate_model_configs_table();
    int has_table = table != NULL;
    int has_header = has_table && strstr(table, "## Model Configs") != NULL;
    int has_local_qwen = has_table && strstr(table, "local-qwen") != NULL;
    int has_qwen_model = has_table && strstr(table, "qwen3-27b") != NULL;
    int has_claude_sonnet = has_table && strstr(table, "claude-sonnet") != NULL;
    int has_claude_model = has_table && strstr(table, "claude-sonnet-4-20250514") != NULL;
    int has_model_tiers = has_table && strstr(table, "Model Tiers") != NULL;

    free(table);
    config_cleanup();
    unlink("test_prompt_config.json");

    TEST_ASSERT_EQUAL(0, init_rc);
    TEST_ASSERT_EQUAL(0, load_rc);
    TEST_ASSERT_TRUE(has_table);
    TEST_ASSERT_TRUE(has_header);
    TEST_ASSERT_TRUE(has_local_qwen);
    TEST_ASSERT_TRUE(has_qwen_model);
    TEST_ASSERT_TRUE(has_claude_sonnet);
    TEST_ASSERT_TRUE(has_claude_model);
    TEST_ASSERT_FALSE(has_model_tiers);
}

void test_generate_model_configs_table_null_on_empty(void) {
    // config_init() alone defines no model_configs.
    int init_rc = config_init();
    char *table = generate_model_configs_table();

    config_cleanup();

    TEST_ASSERT_EQUAL(0, init_rc);
    TEST_ASSERT_NULL(table);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_generate_model_configs_table_lists_configs);
    RUN_TEST(test_generate_model_configs_table_null_on_empty);
    RUN_TEST(test_load_system_prompt_with_null_parameter);
    RUN_TEST(test_load_system_prompt_file_not_exists);
    RUN_TEST(test_load_system_prompt_simple_content);
    RUN_TEST(test_load_system_prompt_with_trailing_newlines);
    RUN_TEST(test_load_system_prompt_multiline_content);
    RUN_TEST(test_load_system_prompt_empty_file);
    RUN_TEST(test_load_system_prompt_with_whitespace_only);
    RUN_TEST(test_cleanup_system_prompt_with_null_pointer);
    RUN_TEST(test_cleanup_system_prompt_with_null_content);
    RUN_TEST(test_cleanup_system_prompt_with_allocated_content);
    RUN_TEST(test_load_system_prompt_large_content);
    RUN_TEST(test_core_system_prompt_always_present);

    // File reference expansion tests
    RUN_TEST(test_file_reference_expansion_simple);
    RUN_TEST(test_file_reference_missing_file_silent_fail);
    RUN_TEST(test_file_reference_multiple_references);
    RUN_TEST(test_file_reference_with_subdirectory);
    RUN_TEST(test_file_reference_no_recursive_expansion);
    RUN_TEST(test_file_reference_mixed_existing_and_missing);
    RUN_TEST(test_file_reference_at_sign_not_filename);

    // Platform information tests
    RUN_TEST(test_platform_info_present);

    // Change reporting
    RUN_TEST(test_system_prompt_mentions_commit_reporting);
    RUN_TEST(test_live_section_follows_about_scaffold);
    RUN_TEST(test_system_prompt_forbids_searching_for_own_features);

    // Skills
    RUN_TEST(test_project_skills_listed_before_user_instructions);

    // AGENTS.md discovery
    RUN_TEST(test_agents_files_defaults_precedence);
    RUN_TEST(test_agents_files_walk_up_broadest_first);
    RUN_TEST(test_agents_files_stops_at_git_root);
    RUN_TEST(test_agents_files_walks_past_non_git_parents_to_git_root);
    RUN_TEST(test_agents_files_symlink_dedup);
    RUN_TEST(test_agents_files_missing_and_null_inputs);
    RUN_TEST(test_agents_files_cap_keeps_nearest);
    RUN_TEST(test_agents_md_parent_and_cwd_combined);
    RUN_TEST(test_agents_md_parent_file_reference_relative_to_file);
    RUN_TEST(test_agents_md_user_default_before_project);
    RUN_TEST(test_agents_md_symlinked_defaults_read_once);

    return UNITY_END();
}
