/* speak plugin speaker child: synthesis, playback, stopping and the death pipe. */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "mock_api_server.h"
#include "../../plugins/speak/speaker.h"
#include <cJSON.h>
#include <curl/curl.h>
#include <cosmo.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SPEAK_PORT 18901
#define DEAD_PORT 18902
#define ENDPOINT "http://127.0.0.1:18901/v1/audio/speech"

static MockAPIServer g_server;
static MockAPIResponse g_resp[1];
static char g_orig_path[4096];
static char g_fixtures[PATH_MAX];
static char g_tmp[PATH_MAX];
static char g_dir[PATH_MAX + 32];
static char g_log[PATH_MAX + 32];
static char g_fake_log[PATH_MAX + 32];
static char g_pid_file[PATH_MAX + 32];

static char *speech_cb(const char *body, void *data) {
    (void)data;
    cJSON *json = cJSON_Parse(body);
    const cJSON *input = cJSON_GetObjectItem(json, "input");
    FILE *f = fopen(getenv("FAKE_LOG"), "a");
    if (f) {
        const cJSON *fmt = cJSON_GetObjectItem(json, "response_format");
        if (cJSON_IsString(fmt)) fprintf(f, "fmt %s\n", fmt->valuestring);
        fprintf(f, "post %s\n", cJSON_IsString(input) ? input->valuestring : "");
        fclose(f);
    }
    cJSON_Delete(json);
    return strdup("RIFF");
}

static void respond_ok(void) {
    g_resp[0].response_code = 200;
    g_resp[0].delay_ms = 0;
    g_resp[0].response_body = NULL;
    g_resp[0].callback = speech_cb;
}

static void respond_boom(void) {
    g_resp[0].response_code = 500;
    g_resp[0].delay_ms = 0;
    g_resp[0].response_body = "boom";
    g_resp[0].callback = NULL;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Reaps orphans reparented to this process (a subreaper). */
static void reap_strays(void) {
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
}

static int pid_gone_within(pid_t pid, int ms) {
    long end = now_ms() + ms;
    do {
        reap_strays();
        if (kill(pid, 0) != 0 && errno == ESRCH) return 1;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static void assert_group_gone(pid_t pgid) {
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(-pgid, 2000), "process group still alive");
}

static int wait_exit(pid_t pid, int ms) {
    long end = now_ms() + ms;
    int status;
    do {
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    } while (now_ms() < end);
    return -1;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *buf = calloc(1, 65536);
    fread(buf, 1, 65535, f);
    fclose(f);
    return buf;
}

static int file_has(const char *path, const char *needle) {
    char *s = read_file(path);
    int found = s && strstr(s, needle);
    free(s);
    return found;
}

/* The fake player's pid once it has written its pid file, else 0. */
static pid_t wait_player(int ms) {
    long end = now_ms() + ms;
    do {
        char *s = read_file(g_pid_file);
        pid_t pid = s && strchr(s, '\n') ? (pid_t)atoi(s) : 0;
        free(s);
        if (pid > 0) return pid;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static void wait_speaker_done(Speaker *s) {
    long end = now_ms() + 5000;
    while (s->pid != 0 && now_ms() < end) {
        char err[8];
        speaker_reap(s, g_dir, err, sizeof(err));
        usleep(10000);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, s->pid, "speaker did not finish");
    TEST_ASSERT_EQUAL_INT(-1, s->death_fd);
}

static int rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw;
    remove(path);
    return 0;
}

static void config(SpeakConfig *c) {
    speak_config_defaults(c);
    snprintf(c->endpoint, sizeof(c->endpoint), "%s", ENDPOINT);
    c->max_time = 5;
}

static void set_path(const char *first) {
    char path[8192];
    snprintf(path, sizeof(path), "%s:%s", first, g_orig_path);
    setenv("PATH", path, 1);
}

/* Puts a paplay running body first on PATH. */
static void fake_paplay(const char *body) {
    char bin[PATH_MAX + 32], script[PATH_MAX + 64];
    snprintf(bin, sizeof(bin), "%s/bin", g_tmp);
    mkdir(bin, 0700);
    snprintf(script, sizeof(script), "%s/paplay", bin);
    FILE *f = fopen(script, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, "#!/bin/bash\n%s\n", body);
    fclose(f);
    TEST_ASSERT_EQUAL_INT(0, chmod(script, 0755));
    set_path(bin);
}

void setUp(void) {
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/test_speaker_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_tmp));
    snprintf(g_dir, sizeof(g_dir), "%s/speak", g_tmp);
    snprintf(g_log, sizeof(g_log), "%s/logs/speak.log", g_tmp);
    snprintf(g_fake_log, sizeof(g_fake_log), "%s/fake.log", g_tmp);
    snprintf(g_pid_file, sizeof(g_pid_file), "%s/player.pid", g_tmp);
    setenv("FAKE_LOG", g_fake_log, 1);
    setenv("FAKE_PID_FILE", g_pid_file, 1);
    setenv("FAKE_PLAY_SECS", "0", 1);
    unsetenv("FAKE_FD_LOG");
    set_path(g_fixtures);
    respond_ok();
}

void tearDown(void) {
    reap_strays();
    nftw(g_tmp, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
}

static void test_speaker_response_format_names_chunk(void) {
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"One."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    char *log = read_file(g_fake_log);
    TEST_ASSERT_NOT_NULL(log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "fmt "), log);
    free(log);
    unlink(g_fake_log);

    snprintf(c.response_format, sizeof(c.response_format), "mp3");
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    log = read_file(g_fake_log);
    TEST_ASSERT_NOT_NULL(log);
    char play[PATH_MAX + 64];
    snprintf(play, sizeof(play), "play %s/chunk-0.mp3 ", g_dir);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(log, "fmt mp3\n"), log);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(log, play), log);
    free(log);
}

static void test_speaker_plays_chunks_in_order(void) {
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"One.", "Two three."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 2, g_dir, g_log));
    pid_t pgid = s.pid;
    wait_speaker_done(&s);

    char *log = read_file(g_fake_log);
    TEST_ASSERT_NOT_NULL(log);
    char play0[PATH_MAX + 64], play1[PATH_MAX + 64];
    snprintf(play0, sizeof(play0), "play %s/chunk-0.wav ", g_dir);
    snprintf(play1, sizeof(play1), "play %s/chunk-1.wav ", g_dir);
    const char *post0 = strstr(log, "post One.\n");
    const char *post1 = strstr(log, "post Two three.\n");
    const char *p0 = strstr(log, play0);
    const char *p1 = strstr(log, play1);
    TEST_ASSERT_NOT_NULL_MESSAGE(post0, log);
    TEST_ASSERT_NOT_NULL_MESSAGE(post1, log);
    TEST_ASSERT_NOT_NULL_MESSAGE(p0, log);
    TEST_ASSERT_NOT_NULL_MESSAGE(p1, log);
    TEST_ASSERT_TRUE(post0 < p0);
    TEST_ASSERT_TRUE(post0 < post1);
    TEST_ASSERT_TRUE(p0 < p1);
    TEST_ASSERT_TRUE(post1 < p1);
    free(log);

    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));
    TEST_ASSERT_EQUAL_INT(-1, access(g_log, F_OK));
    assert_group_gone(pgid);
}

static void test_speaker_stop_kills_player(void) {
    setenv("FAKE_PLAY_SECS", "30", 1);
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hello."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    pid_t pgid = s.pid;
    pid_t player = wait_player(5000);
    TEST_ASSERT_NOT_EQUAL(0, player);

    speaker_stop(&s, g_dir);
    TEST_ASSERT_EQUAL_INT(0, s.pid);
    TEST_ASSERT_EQUAL_INT(-1, s.death_fd);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived speaker_stop");
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));
    assert_group_gone(pgid);
}

static void test_speaker_death_pipe_kills_group(void) {
    setenv("FAKE_PLAY_SECS", "30", 1);
    char speaker_pid_file[PATH_MAX + 32];
    snprintf(speaker_pid_file, sizeof(speaker_pid_file), "%s/speaker.pid", g_tmp);

    pid_t owner = fork();
    TEST_ASSERT_TRUE(owner >= 0);
    if (owner == 0) {
        SpeakConfig c;
        config(&c);
        char *chunks[] = {"Hello."};
        Speaker s;
        speaker_init(&s);
        if (speaker_start(&s, &c, chunks, 1, g_dir, g_log) != 0) _exit(1);
        FILE *f = fopen(speaker_pid_file, "w");
        if (f) {
            fprintf(f, "%d\n", (int)s.pid);
            fclose(f);
        }
        _exit(wait_player(5000) ? 0 : 2);
    }
    int status = wait_exit(owner, 6000);
    TEST_ASSERT_TRUE_MESSAGE(status != -1, "owner did not exit");
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_INT(0, WEXITSTATUS(status));

    pid_t player = wait_player(0);
    char *sp = read_file(speaker_pid_file);
    TEST_ASSERT_NOT_NULL(sp);
    pid_t pgid = (pid_t)atoi(sp);
    free(sp);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived the death pipe");
    assert_group_gone(pgid);
}

static void test_speaker_curl_failure_logs(void) {
    respond_boom();
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hi."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    TEST_ASSERT_TRUE(file_has(g_log, "HTTP 500: boom\n"));
    TEST_ASSERT_FALSE(file_has(g_fake_log, "play"));

    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/speech", DEAD_PORT);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    TEST_ASSERT_TRUE(file_has(g_log, curl_easy_strerror(CURLE_COULDNT_CONNECT)));
    TEST_ASSERT_FALSE(file_has(g_fake_log, "play"));
}

static void test_speaker_key_not_logged(void) {
    respond_boom();
    SpeakConfig c;
    config(&c);
    snprintf(c.api_key, sizeof(c.api_key), "sk-test");
    char *chunks[] = {"Hi."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    TEST_ASSERT_TRUE(file_has(g_log, "HTTP 500: boom"));
    TEST_ASSERT_FALSE(file_has(g_log, "sk-test"));
}

static void test_speaker_off_protocol_fds(void) {
    setenv("FAKE_PLAY_SECS", "30", 1);
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hello."};
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    fflush(stdout);
    int saved = dup(1);
    dup2(p[1], 1);
    close(p[1]);

    Speaker s;
    speaker_init(&s);
    int started = speaker_start(&s, &c, chunks, 1, g_dir, g_log);
    pid_t player = started == 0 ? wait_player(5000) : 0;
    dup2(saved, 1);
    close(saved);

    TEST_ASSERT_EQUAL_INT(0, started);
    TEST_ASSERT_NOT_EQUAL(0, player);
    struct pollfd pfd = {.fd = p[0], .events = POLLIN};
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, poll(&pfd, 1, 1000), "a descendant holds fd 1");
    char ch;
    TEST_ASSERT_EQUAL_INT(0, read(p[0], &ch, 1));
    TEST_ASSERT_EQUAL_INT(0, kill(player, 0));
    close(p[0]);

    pid_t pgid = s.pid;
    speaker_stop(&s, g_dir);
    TEST_ASSERT_TRUE(pid_gone_within(player, 1000));
    assert_group_gone(pgid);
}

static void test_speaker_stop_right_after_start(void) {
    setenv("FAKE_PLAY_SECS", "30", 1);
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hello."};
    Speaker s;
    speaker_init(&s);
    long start = now_ms();
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    pid_t pgid = s.pid;
    speaker_stop(&s, g_dir);
    TEST_ASSERT_TRUE(now_ms() - start < 1000);
    assert_group_gone(pgid);
    pid_t player = wait_player(0);
    if (player) TEST_ASSERT_TRUE(pid_gone_within(player, 1000));
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));
}

static void test_speaker_player_fallback(void) {
    if (access("/usr/bin/paplay", F_OK) == 0 || access("/usr/bin/pw-play", F_OK) == 0)
        TEST_IGNORE_MESSAGE("a host player in /usr/bin would shadow the fakes");
    char bin[PATH_MAX + 32], target[PATH_MAX + 32], link[PATH_MAX + 64], path[PATH_MAX + 64];
    snprintf(bin, sizeof(bin), "%s/bin", g_tmp);
    TEST_ASSERT_EQUAL_INT(0, mkdir(bin, 0700));
    snprintf(target, sizeof(target), "%s/pw-play", g_fixtures);
    snprintf(link, sizeof(link), "%s/pw-play", bin);
    TEST_ASSERT_EQUAL_INT(0, symlink(target, link));
    snprintf(path, sizeof(path), "%s:/usr/bin:/bin", bin);
    setenv("PATH", path, 1);

    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hi."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    TEST_ASSERT_TRUE(file_has(g_fake_log, "play "));
    TEST_ASSERT_EQUAL_INT(-1, access(g_log, F_OK));

    snprintf(path, sizeof(path), "%s/empty", g_tmp);
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0700));
    setenv("PATH", path, 1);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    wait_speaker_done(&s);
    TEST_ASSERT_TRUE(file_has(g_log, "no audio player found\n"));
}

static void test_speaker_say_rejects_non_http_endpoint(void) {
    SpeakConfig c;
    config(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "ftp://127.0.0.1:%d/v1/audio/speech", SPEAK_PORT);
    char err[256] = "";
    TEST_ASSERT_EQUAL_INT(-1, speaker_say(&c, "Speech on.", -1, -1, g_dir, g_log, err, sizeof(err)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "Unsupported protocol (ftp://"), err);
    TEST_ASSERT_FALSE(file_has(g_fake_log, "post"));
}

static void test_speaker_error_hides_endpoint_credentials(void) {
    SpeakConfig c;
    config(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://alice:hunter2@127.0.0.1:%d/v1/audio/speech?token=sekrit", DEAD_PORT);
    char err[256] = "";
    TEST_ASSERT_EQUAL_INT(-1, speaker_say(&c, "Speech on.", -1, -1, g_dir, g_log, err, sizeof(err)));
    TEST_ASSERT_NULL_MESSAGE(strstr(err, "sekrit"), err);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "127.0.0.1"), err);
    TEST_ASSERT_NULL_MESSAGE(strstr(err, "hunter2"), err);
    TEST_ASSERT_NULL_MESSAGE(strstr(err, "alice"), err);
    char *log = read_file(g_log);
    TEST_ASSERT_NOT_NULL(log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "hunter2"), log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "alice"), log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "sekrit"), log);
    free(log);
}

static void test_speaker_say_result(void) {
    SpeakConfig c;
    config(&c);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char err[256] = "";

    respond_boom();
    TEST_ASSERT_EQUAL_INT(-1, speaker_say(&c, "Speech on.", p[0], -1, g_dir, g_log, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("HTTP 500: boom", err);
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));

    respond_ok();
    err[0] = '\0';
    TEST_ASSERT_EQUAL_INT(0, speaker_say(&c, "Speech on.", p[0], -1, g_dir, g_log, err, sizeof(err)));
    TEST_ASSERT_TRUE(file_has(g_fake_log, "post Speech on.\n"));
    TEST_ASSERT_TRUE(file_has(g_fake_log, "play "));
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));
    close(p[0]);
    close(p[1]);
}

static void *write_line_once_playing(void *arg) {
    int fd = *(int *)arg;
    wait_player(5000);
    usleep(100000);
    write(fd, "x\n", 2);
    return NULL;
}

static void test_speaker_say_abandons_on_stdin(void) {
    setenv("FAKE_PLAY_SECS", "30", 1);
    SpeakConfig c;
    config(&c);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    pthread_t writer;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&writer, NULL, write_line_once_playing, &p[1]));

    char err[256] = "";
    long start = now_ms();
    int rc = speaker_say(&c, "Speech on.", p[0], -1, g_dir, g_log, err, sizeof(err));
    long elapsed = now_ms() - start;
    pthread_join(writer, NULL);

    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_STRING("speech abandoned", err);
    TEST_ASSERT_TRUE(elapsed < 1000);
    pid_t player = wait_player(0);
    TEST_ASSERT_NOT_EQUAL(0, player);
    TEST_ASSERT_TRUE(pid_gone_within(player, 1000));
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));

    fcntl(p[0], F_SETFL, O_NONBLOCK);
    char buf[8] = "";
    TEST_ASSERT_EQUAL_INT(2, read(p[0], buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_MEMORY("x\n", buf, 2);
    close(p[0]);
    close(p[1]);
}

static void test_speaker_player_inherits_no_fds(void) {
    if (!IsLinux()) TEST_IGNORE_MESSAGE("needs /proc");
    char marker[PATH_MAX + 32], fd_log[PATH_MAX + 32];
    snprintf(marker, sizeof(marker), "%s/leak-marker", g_tmp);
    snprintf(fd_log, sizeof(fd_log), "%s/fds.txt", g_tmp);
    setenv("FAKE_FD_LOG", fd_log, 1);
    int leak = open(marker, O_WRONLY | O_CREAT, 0600);
    TEST_ASSERT_TRUE(leak >= 0);

    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hi."};
    Speaker s;
    speaker_init(&s);
    int started = speaker_start(&s, &c, chunks, 1, g_dir, g_log);
    close(leak);
    TEST_ASSERT_EQUAL_INT(0, started);
    wait_speaker_done(&s);

    char *fds = read_file(fd_log);
    TEST_ASSERT_NOT_NULL(fds);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(fds, "/dev/null"), fds);
    TEST_ASSERT_NULL_MESSAGE(strstr(fds, "leak-marker"), fds);
    free(fds);
}

static void test_speaker_death_pipe_aborts_post(void) {
    g_resp[0].delay_ms = 3000;
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hello."};
    Speaker s;
    speaker_init(&s);
    TEST_ASSERT_EQUAL_INT(0, speaker_start(&s, &c, chunks, 1, g_dir, g_log));
    pid_t pgid = s.pid;
    usleep(200000);
    long closed = now_ms();
    close(s.death_fd);

    /* Well inside the server's delay, so only the death-pipe watch can have ended the POST. */
    int gone = pid_gone_within(-pgid, 2000);
    long elapsed = now_ms() - closed;
    char msg[64];
    snprintf(msg, sizeof(msg), "speaker group gone=%d after %ld ms", gone, elapsed);
    TEST_ASSERT_TRUE_MESSAGE(gone && elapsed < 1000, msg);
    TEST_ASSERT_FALSE(file_has(g_fake_log, "play"));
    TEST_ASSERT_EQUAL_INT(-1, access(g_pid_file, F_OK));
}

static void test_speaker_sweep_stale(void) {
    pid_t dead = fork();
    TEST_ASSERT_TRUE(dead >= 0);
    if (dead == 0) _exit(0);
    TEST_ASSERT_TRUE(wait_exit(dead, 2000) != -1);

    char stale[PATH_MAX + 64], stale_file[PATH_MAX + 80], live[PATH_MAX + 64];
    snprintf(stale, sizeof(stale), "%s/scaffold-speak-%d", g_tmp, (int)dead);
    snprintf(stale_file, sizeof(stale_file), "%s/chunk-0.wav", stale);
    snprintf(live, sizeof(live), "%s/scaffold-speak-%d", g_tmp, (int)getpid());
    TEST_ASSERT_EQUAL_INT(0, mkdir(stale, 0700));
    FILE *f = fopen(stale_file, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
    TEST_ASSERT_EQUAL_INT(0, mkdir(live, 0700));

    speaker_sweep_stale(g_tmp);
    TEST_ASSERT_EQUAL_INT(-1, access(stale, F_OK));
    TEST_ASSERT_EQUAL_INT(0, access(live, F_OK));
}

static void test_speaker_say_setup_failure(void) {
    SpeakConfig c;
    config(&c);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char dir[PATH_MAX + 64], err[256] = "";
    snprintf(dir, sizeof(dir), "%s/missing/speak", g_tmp);
    TEST_ASSERT_EQUAL_INT(-1, speaker_say(&c, "Speech on.", p[0], -1, dir, g_log, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING(strerror(ENOENT), err);
    close(p[0]);
    close(p[1]);
}

static void test_speaker_say_child_killed(void) {
    if (IsXnu()) TEST_IGNORE_MESSAGE("macOS plays with afplay");
    fake_paplay("kill -KILL $PPID");
    SpeakConfig c;
    config(&c);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char err[256] = "";
    TEST_ASSERT_EQUAL_INT(-1, speaker_say(&c, "Speech on.", p[0], -1, g_dir, g_log, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("speaker exited: signal 9", err);
    TEST_ASSERT_EQUAL_INT(-1, access(g_dir, F_OK));
    close(p[0]);
    close(p[1]);
}

static void test_speaker_player_failure_names_player(void) {
    if (IsXnu()) TEST_IGNORE_MESSAGE("macOS plays with afplay");
    fake_paplay("echo 'Connection failure: Connection refused' >&2\necho 'second line' >&2\nexit 1");
    SpeakConfig c;
    config(&c);
    char *chunks[] = {"Hi."};
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    int saved = dup(2);
    dup2(p[1], 2);
    close(p[1]);
    Speaker s;
    speaker_init(&s);
    int started = speaker_start(&s, &c, chunks, 1, g_dir, g_log);
    dup2(saved, 2);
    close(saved);
    TEST_ASSERT_EQUAL_INT(0, started);
    wait_speaker_done(&s);

    TEST_ASSERT_TRUE_MESSAGE(file_has(g_log, "paplay failed: exit 1: Connection failure: Connection refused\n"),
                             read_file(g_log));
    TEST_ASSERT_FALSE(file_has(g_log, "second line"));
    char buf[256];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, read(p[0], buf, sizeof(buf)), "the player's stderr reached the caller's fd 2");
    close(p[0]);
}

int main(void) {
    if (IsLinux()) prctl(PR_SET_CHILD_SUBREAPER, 1);
    /* The mock server writes to sockets whose client the death pipe aborted. */
    signal(SIGPIPE, SIG_IGN);
    snprintf(g_orig_path, sizeof(g_orig_path), "%s", getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
    TEST_ASSERT_NOT_NULL(realpath("test/plugin/fixtures/speak", g_fixtures));

    g_resp[0].endpoint = "/v1/audio/speech";
    g_resp[0].method = "POST";
    respond_ok();
    g_server.port = SPEAK_PORT;
    g_server.responses = g_resp;
    g_server.response_count = 1;
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);

    UNITY_BEGIN();
    RUN_TEST(test_speaker_plays_chunks_in_order);
    RUN_TEST(test_speaker_say_rejects_non_http_endpoint);
    RUN_TEST(test_speaker_error_hides_endpoint_credentials);
    RUN_TEST(test_speaker_response_format_names_chunk);
    RUN_TEST(test_speaker_stop_kills_player);
    RUN_TEST(test_speaker_death_pipe_kills_group);
    RUN_TEST(test_speaker_curl_failure_logs);
    RUN_TEST(test_speaker_key_not_logged);
    RUN_TEST(test_speaker_off_protocol_fds);
    RUN_TEST(test_speaker_stop_right_after_start);
    RUN_TEST(test_speaker_player_fallback);
    RUN_TEST(test_speaker_say_result);
    RUN_TEST(test_speaker_say_abandons_on_stdin);
    RUN_TEST(test_speaker_player_inherits_no_fds);
    RUN_TEST(test_speaker_death_pipe_aborts_post);
    RUN_TEST(test_speaker_sweep_stale);
    RUN_TEST(test_speaker_say_setup_failure);
    RUN_TEST(test_speaker_say_child_killed);
    RUN_TEST(test_speaker_player_failure_names_player);
    int result = UNITY_END();
    mock_api_server_stop(&g_server);
    return result;
}
