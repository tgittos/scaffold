#include "unity.h"
#include "util/skills.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ftw.h>
#include <unistd.h>

static char tmp[64];

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(content, f);
    fclose(f);
}

static void make_skill(const char *root, const char *dir, const char *content) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", tmp, root);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/%s", tmp, root, dir);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/%s/SKILL.md", tmp, root, dir);
    write_file(path, content);
}

static void root_path(const char *root, char *out) {
    snprintf(out, PATH_MAX, "%s/%s", tmp, root);
}

void setUp(void) {
    snprintf(tmp, sizeof(tmp), "/tmp/test_skills_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmp));
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

void tearDown(void) {
    TEST_ASSERT_EQUAL(0, nftw(tmp, remove_entry, 16, FTW_DEPTH | FTW_PHYS));
}

static void assert_parse(const char *text, const char *name, const char *desc) {
    char *n = NULL, *d = NULL;
    TEST_ASSERT_EQUAL(0, skill_parse_frontmatter(text, &n, &d));
    TEST_ASSERT_EQUAL_STRING(name, n);
    TEST_ASSERT_EQUAL_STRING(desc, d);
    free(n);
    free(d);
}

static void assert_parse_fails(const char *text) {
    char *n = NULL, *d = NULL;
    TEST_ASSERT_EQUAL(-1, skill_parse_frontmatter(text, &n, &d));
    TEST_ASSERT_NULL(n);
    TEST_ASSERT_NULL(d);
}

void test_parse_plain_values(void) {
    assert_parse("---\nname: pdf\ndescription: Handle PDFs. Use for forms.\n---\n# Body\n",
                 "pdf", "Handle PDFs. Use for forms.");
}

void test_parse_ignores_other_keys_and_nested_maps(void) {
    assert_parse("---\nlicense: MIT\nmetadata:\n  name: inner\n  version: \"1\"\n"
                 "name: real\ndescription: d\nallowed-tools: Read\n---\n",
                 "real", "d");
}

void test_parse_double_quoted_with_escapes(void) {
    assert_parse("---\nname: \"bro\"\ndescription: \"Say \\\"it\\\" simpler: 'bro what' # not a comment\"\n---\n",
                 "bro", "Say \"it\" simpler: 'bro what' # not a comment");
}

void test_parse_single_quoted(void) {
    assert_parse("---\nname: 'x'\ndescription: 'It''s here'\n---\n", "x", "It's here");
}

void test_parse_folded_block_scalar(void) {
    assert_parse("---\nname: ponytail\ndescription: >\n  Forces the laziest\n  solution that works.\n\n"
                 "  Second paragraph.\nlicense: MIT\n---\n",
                 "ponytail", "Forces the laziest solution that works. Second paragraph.");
}

void test_parse_literal_block_scalar_with_chomping(void) {
    assert_parse("---\nname: lit\ndescription: |-\n  line one\n  line two\n---\n",
                 "lit", "line one line two");
}

void test_parse_plain_multiline_and_comment(void) {
    assert_parse("---\nname: m # trailing\ndescription: first\n  continued\n---\n",
                 "m", "first continued");
}

void test_parse_crlf(void) {
    assert_parse("---\r\nname: w\r\ndescription: win\r\n---\r\n", "w", "win");
}

void test_parse_rejects_missing_frontmatter(void) {
    assert_parse_fails("# Just markdown\nname: x\ndescription: y\n");
}

void test_parse_rejects_unterminated_frontmatter(void) {
    assert_parse_fails("---\nname: x\ndescription: y\n");
}

void test_parse_rejects_missing_or_empty_keys(void) {
    assert_parse_fails("---\nname: x\n---\n");
    assert_parse_fails("---\ndescription: y\n---\n");
    assert_parse_fails("---\nname: \ndescription: y\n---\n");
    assert_parse_fails("---\nname: x\ndescription: \"unterminated\n---\n");
}

void test_parse_truncates_long_description(void) {
    char text[4096];
    char desc[2001];
    memset(desc, 'a', 2000);
    desc[2000] = '\0';
    snprintf(text, sizeof(text), "---\nname: long\ndescription: %s\n---\n", desc);
    char *n = NULL, *d = NULL;
    TEST_ASSERT_EQUAL(0, skill_parse_frontmatter(text, &n, &d));
    TEST_ASSERT_EQUAL_size_t(SKILL_DESCRIPTION_MAX, strlen(d));
    free(n);
    free(d);
}

void test_section_lists_skills_sorted_with_paths(void) {
    make_skill("a", "zeta", "---\nname: zeta\ndescription: Last one\n---\n");
    make_skill("a", "alpha", "---\nname: alpha\ndescription: First one\n---\n");
    char root[PATH_MAX];
    root_path("a", root);
    const char *roots[] = {root};

    char *section = skills_prompt_section(roots, 1);
    TEST_ASSERT_NOT_NULL(section);
    TEST_ASSERT_NOT_NULL(strstr(section, "read_file"));

    char expected[PATH_MAX * 2];
    snprintf(expected, sizeof(expected), "- alpha (%s/alpha/SKILL.md): First one\n", root);
    char *alpha = strstr(section, expected);
    TEST_ASSERT_NOT_NULL(alpha);
    snprintf(expected, sizeof(expected), "- zeta (%s/zeta/SKILL.md): Last one\n", root);
    char *zeta = strstr(section, expected);
    TEST_ASSERT_NOT_NULL(zeta);
    TEST_ASSERT_TRUE(alpha < zeta);
    free(section);
}

void test_section_first_root_wins_on_duplicate_name(void) {
    make_skill("hi", "dup", "---\nname: dup\ndescription: from high\n---\n");
    make_skill("lo", "dup-copy", "---\nname: dup\ndescription: from low\n---\n");
    make_skill("lo", "only", "---\nname: only\ndescription: low only\n---\n");
    char hi[PATH_MAX], lo[PATH_MAX];
    root_path("hi", hi);
    root_path("lo", lo);
    const char *roots[] = {hi, lo};

    char *section = skills_prompt_section(roots, 2);
    TEST_ASSERT_NOT_NULL(section);
    TEST_ASSERT_NOT_NULL(strstr(section, "from high"));
    TEST_ASSERT_NULL(strstr(section, "from low"));
    TEST_ASSERT_NOT_NULL(strstr(section, "low only"));
    free(section);
}

void test_section_skips_malformed_hidden_and_missing(void) {
    make_skill("r", "bad", "no frontmatter\n");
    make_skill("r", ".hidden", "---\nname: hidden\ndescription: h\n---\n");
    make_skill("r", "good", "---\nname: good\ndescription: g\n---\n");
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/r/empty-dir", tmp);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/r/loose.md", tmp);
    write_file(path, "---\nname: loose\ndescription: l\n---\n");
    make_skill("r", "unreadable", "---\nname: unreadable\ndescription: u\n---\n");
    snprintf(path, sizeof(path), "%s/r/unreadable/SKILL.md", tmp);
    chmod(path, 0);

    char root[PATH_MAX], missing[PATH_MAX];
    root_path("r", root);
    root_path("does-not-exist", missing);
    const char *roots[] = {missing, root};

    char *section = skills_prompt_section(roots, 2);
    TEST_ASSERT_NOT_NULL(section);
    TEST_ASSERT_NOT_NULL(strstr(section, "- good ("));
    TEST_ASSERT_NULL(strstr(section, "hidden"));
    TEST_ASSERT_NULL(strstr(section, "loose"));
    if (getuid() != 0) {
        TEST_ASSERT_NULL(strstr(section, "- unreadable ("));
    }
    free(section);
}

void test_section_does_not_recurse(void) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/n", tmp);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/n/group", tmp);
    mkdir(path, 0755);
    make_skill("n/group", "deep", "---\nname: deep\ndescription: d\n---\n");
    char root[PATH_MAX];
    root_path("n", root);
    const char *roots[] = {root};
    TEST_ASSERT_NULL(skills_prompt_section(roots, 1));
}

void test_section_follows_symlinked_skill_dir(void) {
    make_skill("src", "linked", "---\nname: linked\ndescription: via link\n---\n");
    char target[PATH_MAX], link[PATH_MAX];
    snprintf(target, sizeof(target), "%s/src/linked", tmp);
    snprintf(link, sizeof(link), "%s/l", tmp);
    mkdir(link, 0755);
    snprintf(link, sizeof(link), "%s/l/linked", tmp);
    TEST_ASSERT_EQUAL(0, symlink(target, link));
    char root[PATH_MAX];
    root_path("l", root);
    const char *roots[] = {root};

    char *section = skills_prompt_section(roots, 1);
    TEST_ASSERT_NOT_NULL(section);
    TEST_ASSERT_NOT_NULL(strstr(section, "via link"));
    free(section);
}

void test_section_null_without_skills(void) {
    char root[PATH_MAX];
    root_path("none", root);
    const char *roots[] = {root};
    TEST_ASSERT_NULL(skills_prompt_section(roots, 1));
    TEST_ASSERT_NULL(skills_prompt_section(NULL, 0));
}

void test_default_roots_precedence(void) {
    char roots[SKILLS_MAX_ROOTS][PATH_MAX];
    size_t n = skills_default_roots("/app", "/home/u", "/repo", roots);
    const char *expected[] = {
        "/repo/.scaffold/skills", "/repo/.claude/skills", "/repo/.agents/skills",
        "/app/skills", "/home/u/.claude/skills", "/home/u/.agents/skills",
        "/etc/codex/skills", "/zip/skills",
    };
    TEST_ASSERT_EQUAL_size_t(8, n);
    for (size_t i = 0; i < n; i++) TEST_ASSERT_EQUAL_STRING(expected[i], roots[i]);
}

void test_default_roots_skip_missing_inputs(void) {
    char roots[SKILLS_MAX_ROOTS][PATH_MAX];
    size_t n = skills_default_roots(NULL, NULL, "/repo", roots);
    TEST_ASSERT_EQUAL_size_t(5, n);
    TEST_ASSERT_EQUAL_STRING("/repo/.agents/skills", roots[2]);
    TEST_ASSERT_EQUAL_STRING("/etc/codex/skills", roots[3]);
    TEST_ASSERT_EQUAL_STRING("/zip/skills", roots[4]);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_parse_plain_values);
    RUN_TEST(test_parse_ignores_other_keys_and_nested_maps);
    RUN_TEST(test_parse_double_quoted_with_escapes);
    RUN_TEST(test_parse_single_quoted);
    RUN_TEST(test_parse_folded_block_scalar);
    RUN_TEST(test_parse_literal_block_scalar_with_chomping);
    RUN_TEST(test_parse_plain_multiline_and_comment);
    RUN_TEST(test_parse_crlf);
    RUN_TEST(test_parse_rejects_missing_frontmatter);
    RUN_TEST(test_parse_rejects_unterminated_frontmatter);
    RUN_TEST(test_parse_rejects_missing_or_empty_keys);
    RUN_TEST(test_parse_truncates_long_description);
    RUN_TEST(test_section_lists_skills_sorted_with_paths);
    RUN_TEST(test_section_first_root_wins_on_duplicate_name);
    RUN_TEST(test_section_skips_malformed_hidden_and_missing);
    RUN_TEST(test_section_does_not_recurse);
    RUN_TEST(test_section_follows_symlinked_skill_dir);
    RUN_TEST(test_section_null_without_skills);
    RUN_TEST(test_default_roots_precedence);
    RUN_TEST(test_default_roots_skip_missing_inputs);
    return UNITY_END();
}
