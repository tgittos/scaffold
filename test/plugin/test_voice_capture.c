/* voice-capture core: config, pause detection, WAV, transcription, abandon-aware wait. */
#include "unity/unity.h"
#include "../mock_api_server.h"
#include "../../plugins/voice-capture/voice.h"
#include "../../plugins/voice-capture/transcribe.h"
#include "../../plugins/voice-capture/capture.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TEST_PORT 18973
#define SPEECH_AMP ((int16_t)(0.1 * 32767))

void setUp(void) {}
void tearDown(void) {}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Feeds ms of speech (amp) or silence (0) in chunk-sample pieces; stops at the first non-CONTINUE. */
static VadStatus feed_ms(VadState *v, int ms, int16_t amp, size_t chunk) {
    size_t total = (size_t)ms * 16;
    int16_t *buf = malloc(total * sizeof(int16_t));
    for (size_t i = 0; i < total; i++) buf[i] = amp;
    VadStatus s = VAD_CONTINUE;
    for (size_t off = 0; off < total && s == VAD_CONTINUE; off += chunk) {
        size_t n = total - off < chunk ? total - off : chunk;
        s = vad_feed(v, buf + off, n);
    }
    free(buf);
    return s;
}

static VadState new_vad(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    VadState v;
    vad_init(&v, &c);
    return v;
}

static VadState new_vad_no_speech(int ms) {
    VoiceConfig c;
    voice_config_defaults(&c);
    c.no_speech_ms = ms;
    VadState v;
    vad_init(&v, &c);
    return v;
}

/* --- config --- */

static void test_config_defaults(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    TEST_ASSERT_EQUAL_STRING("http://127.0.0.1:17801/v1/audio/transcriptions", c.endpoint);
    TEST_ASSERT_EQUAL_STRING("CohereLabs--cohere-transcribe-2.0-nano-8bit", c.model);
    TEST_ASSERT_EQUAL_STRING("", c.api_key);
    TEST_ASSERT_EQUAL_INT(30000, c.max_duration_ms);
    TEST_ASSERT_EQUAL_INT(150, c.speech_gate_ms);
    TEST_ASSERT_EQUAL_INT(600, c.silence_ms);
    TEST_ASSERT_TRUE(c.rms_threshold == 0.01);
    TEST_ASSERT_EQUAL_INT(30000, c.no_speech_ms);
    TEST_ASSERT_FALSE(c.listen);
}

static void test_config_parse_overrides(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    voice_config_parse_line(&c, "endpoint = http://x/v1 \n");
    voice_config_parse_line(&c, "silence_ms=900");
    voice_config_parse_line(&c, "max_duration_ms=20000");
    voice_config_parse_line(&c, "api_key=k");
    voice_config_parse_line(&c, "rms_threshold=0.05");
    voice_config_parse_line(&c, "no_speech_ms=8000");
    voice_config_parse_line(&c, "listen=on");
    voice_config_parse_line(&c, "# silence_ms=1");
    voice_config_parse_line(&c, "nope=1");
    TEST_ASSERT_EQUAL_STRING("http://x/v1", c.endpoint);
    TEST_ASSERT_EQUAL_INT(900, c.silence_ms);
    TEST_ASSERT_EQUAL_INT(20000, c.max_duration_ms);
    TEST_ASSERT_EQUAL_STRING("k", c.api_key);
    TEST_ASSERT_TRUE(c.rms_threshold == 0.05);
    TEST_ASSERT_EQUAL_INT(8000, c.no_speech_ms);
    TEST_ASSERT_TRUE(c.listen);
    voice_config_parse_line(&c, "listen=off");
    TEST_ASSERT_FALSE(c.listen);
    TEST_ASSERT_EQUAL_INT(150, c.speech_gate_ms);
}

static void test_config_parse_rejects_bad_values(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    const char *bad[] = { "silence_ms=-5", "silence_ms=abc", "silence_ms=0", "max_duration_ms=45000",
                          "rms_threshold=0", "rms_threshold=2", "rms_threshold=x",
                          "no_speech_ms=0", "no_speech_ms=-1", "no_speech_ms=5s", "listen=yes", "listen=1" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) voice_config_parse_line(&c, bad[i]);
    TEST_ASSERT_EQUAL_INT(600, c.silence_ms);
    TEST_ASSERT_EQUAL_INT(30000, c.max_duration_ms);
    TEST_ASSERT_TRUE(c.rms_threshold == 0.01);
    TEST_ASSERT_EQUAL_INT(30000, c.no_speech_ms);
    TEST_ASSERT_FALSE(c.listen);
    TEST_ASSERT_NOT_NULL(strstr(c.notes, "listen=yes"));
}

static void test_config_rejects_gate_not_below_no_speech(void) {
    const char *files[][2] = {
        { "no_speech_ms=100", "" },
        { "speech_gate_ms=40000", "" },
    };
    for (size_t i = 0; i < 2; i++) {
        VoiceConfig c;
        voice_config_defaults(&c);
        voice_config_parse_line(&c, files[i][0]);
        voice_config_validate(&c);
        TEST_ASSERT_EQUAL_INT_MESSAGE(150, c.speech_gate_ms, files[i][0]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(30000, c.no_speech_ms, files[i][0]);
    }
}

static void test_config_validate_resets_only_the_gate(void) {
    const char *files[][2] = {
        { "speech_gate_ms=3000", "no_speech_ms=3000" },
        { "no_speech_ms=3000", "speech_gate_ms=4000" },
    };
    for (size_t i = 0; i < 2; i++) {
        VoiceConfig c;
        voice_config_defaults(&c);
        voice_config_parse_line(&c, files[i][0]);
        voice_config_parse_line(&c, files[i][1]);
        voice_config_validate(&c);
        TEST_ASSERT_EQUAL_INT_MESSAGE(150, c.speech_gate_ms, files[i][0]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3000, c.no_speech_ms, files[i][0]);
        TEST_ASSERT_NOT_NULL(strstr(c.notes, "speech_gate_ms"));
        TEST_ASSERT_NOT_NULL(strstr(c.notes, "150"));
    }
}

static void test_config_notes_name_key_and_value_used(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    TEST_ASSERT_EQUAL_STRING("", c.notes);
    voice_config_parse_line(&c, "silence_ms=abc");
    voice_config_parse_line(&c, "rms_threshold=7");
    voice_config_parse_line(&c, "silence_ms=900");
    TEST_ASSERT_NOT_NULL(strstr(c.notes, "silence_ms=abc"));
    TEST_ASSERT_NOT_NULL(strstr(c.notes, "using silence_ms=600"));
    TEST_ASSERT_NOT_NULL(strstr(c.notes, "rms_threshold=7"));
    TEST_ASSERT_NOT_NULL(strstr(c.notes, "using rms_threshold=0.01"));
    TEST_ASSERT_NULL(strstr(c.notes, "900"));
}

static void test_config_notes_unknown_key_and_unparseable_line(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    voice_config_parse_line(&c, "# comment\n");
    voice_config_parse_line(&c, "\n");
    voice_config_parse_line(&c, "silence_ms=900\n");
    TEST_ASSERT_EQUAL_STRING("", c.notes);
    voice_config_parse_line(&c, "nope=1\n");
    voice_config_parse_line(&c, "just words\n");
    TEST_ASSERT_EQUAL_STRING("unknown key nope\nline 5 not understood\n", c.notes);
}

static void test_config_accepts_gate_below_no_speech_in_any_order(void) {
    VoiceConfig c;
    voice_config_defaults(&c);
    voice_config_parse_line(&c, "speech_gate_ms=2000");
    voice_config_parse_line(&c, "no_speech_ms=3000");
    voice_config_validate(&c);
    TEST_ASSERT_EQUAL_INT(2000, c.speech_gate_ms);
    TEST_ASSERT_EQUAL_INT(3000, c.no_speech_ms);
}

/* --- VAD --- */

/* Non-zero but below the default threshold (RMS ~0.0015). */
#define NOISE_AMP ((int16_t)50)

static void test_vad_all_zero_is_silent(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 1980, 0, 320));
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 20, 0, 320));
    TEST_ASSERT_EQUAL_INT(2000, v.total_ms);
}

static void test_mic_dead_only_for_exact_zeros(void) {
    VadState zeros = new_vad();
    TEST_ASSERT_FALSE(voice_mic_dead(&zeros));
    feed_ms(&zeros, 2000, 0, 320);
    TEST_ASSERT_TRUE(voice_mic_dead(&zeros));

    VadState noise = new_vad_no_speech(5000);
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&noise, 5000, NOISE_AMP, 320));
    TEST_ASSERT_FALSE(voice_mic_dead(&noise));

    VadState speech = new_vad();
    feed_ms(&speech, 500, SPEECH_AMP, 320);
    feed_ms(&speech, 700, 0, 320);
    TEST_ASSERT_FALSE(voice_mic_dead(&speech));

    VadState late = new_vad();
    feed_ms(&late, 1900, 0, 320);
    feed_ms(&late, 20, NOISE_AMP, 320);
    TEST_ASSERT_FALSE(voice_mic_dead(&late));
}

static void test_mic_prompt_pending(void) {
    VadState zeros = new_vad();
    feed_ms(&zeros, 2000, 0, 320);
    TEST_ASSERT_TRUE(voice_mic_prompt_pending(0, &zeros));
    TEST_ASSERT_FALSE(voice_mic_prompt_pending(3, &zeros));
    TEST_ASSERT_FALSE(voice_mic_prompt_pending(1, &zeros));

    VadState noise = new_vad_no_speech(5000);
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&noise, 5000, NOISE_AMP, 320));
    TEST_ASSERT_FALSE(voice_mic_prompt_pending(0, &noise));

    VadState speech = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_DONE, (feed_ms(&speech, 500, SPEECH_AMP, 320), feed_ms(&speech, 700, 0, 320)));
    TEST_ASSERT_FALSE(voice_mic_prompt_pending(0, &speech));

    /* The wall-clock stop fired before any frame arrived. */
    VadState none = new_vad();
    TEST_ASSERT_TRUE(voice_mic_prompt_pending(0, &none));

    /* no_speech_ms at or below the zero-stop window. */
    VoiceConfig c;
    voice_config_defaults(&c);
    c.no_speech_ms = 1000;
    VadState quick;
    vad_init(&quick, &c);
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&quick, 1000, 0, 320));
    TEST_ASSERT_TRUE(voice_mic_prompt_pending(0, &quick));
}

static void test_vad_default_waits_a_whole_recording(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 29980, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 20, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(30000, v.total_ms);
}

static void test_vad_low_noise_does_not_stop_at_2s(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 2500, NOISE_AMP, 320));
}

static void test_vad_no_speech_stops_at_5s(void) {
    VadState v = new_vad_no_speech(5000);
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 4980, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 20, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(5000, v.total_ms);
}

static void test_vad_speech_at_4s_is_kept(void) {
    VadState v = new_vad_no_speech(5000);
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 4000, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 1500, SPEECH_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_DONE, feed_ms(&v, 600, NOISE_AMP, 320));
}

static void test_vad_speech_at_6s_is_ignored(void) {
    VadState v = new_vad_no_speech(5000);
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 6000, NOISE_AMP, 320));
    TEST_ASSERT_EQUAL_INT(5000, v.total_ms);
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 1000, SPEECH_AMP, 320));
}

static void test_vad_gate_blocks_short_noise(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 100, SPEECH_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 3000, 0, 320));
    TEST_ASSERT_EQUAL_INT(VAD_SILENT, feed_ms(&v, 30000, 0, 320));
}

static void test_vad_stops_after_pause(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 500, SPEECH_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 580, 0, 320));
    TEST_ASSERT_EQUAL_INT(VAD_DONE, feed_ms(&v, 20, 0, 320));
}

static void test_vad_short_pause_continues(void) {
    VadState v = new_vad();
    feed_ms(&v, 500, SPEECH_AMP, 320);
    feed_ms(&v, 400, 0, 320);
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 500, SPEECH_AMP, 320));
}

static void test_vad_cap_with_speech_is_done(void) {
    VadState v = new_vad();
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&v, 29980, SPEECH_AMP, 320));
    TEST_ASSERT_EQUAL_INT(VAD_DONE, feed_ms(&v, 20, SPEECH_AMP, 320));
}

static void test_vad_partial_frames(void) {
    VadState a = new_vad(), b = new_vad();
    feed_ms(&a, 500, SPEECH_AMP, 7);
    feed_ms(&b, 500, SPEECH_AMP, 320);
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&a, 580, 0, 7));
    TEST_ASSERT_EQUAL_INT(VAD_CONTINUE, feed_ms(&b, 580, 0, 320));
    TEST_ASSERT_EQUAL_INT(VAD_DONE, feed_ms(&a, 20, 0, 7));
    TEST_ASSERT_EQUAL_INT(VAD_DONE, feed_ms(&b, 20, 0, 320));
}

/* --- WAV --- */

static void test_wav_header(void) {
    char path[64];
    snprintf(path, sizeof(path), "/tmp/voice-test-%d.wav", (int)getpid());
    int16_t samples[1600];
    for (int i = 0; i < 1600; i++) samples[i] = (int16_t)i;
    TEST_ASSERT_EQUAL_INT(0, wav_write(path, samples, 1600, 16000));

    unsigned char h[44 + 3200 + 1];
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t got = fread(h, 1, sizeof(h), f);
    fclose(f);
    unlink(path);
    TEST_ASSERT_EQUAL_UINT(44 + 3200, got);
    TEST_ASSERT_EQUAL_MEMORY("RIFF", h, 4);
    TEST_ASSERT_EQUAL_MEMORY("WAVE", h + 8, 4);
    TEST_ASSERT_EQUAL_MEMORY("fmt ", h + 12, 4);
    TEST_ASSERT_EQUAL_MEMORY("data", h + 36, 4);
    TEST_ASSERT_EQUAL_UINT8((36 + 3200) & 0xff, h[4]);
    TEST_ASSERT_EQUAL_UINT8(1, h[20]);                         /* PCM */
    TEST_ASSERT_EQUAL_UINT8(1, h[22]);                         /* mono */
    TEST_ASSERT_EQUAL_UINT32(16000, h[24] | h[25] << 8 | h[26] << 16);
    TEST_ASSERT_EQUAL_UINT8(16, h[34]);                        /* bits */
    TEST_ASSERT_EQUAL_UINT32(3200, h[40] | h[41] << 8);
    TEST_ASSERT_EQUAL_UINT8(1, h[44 + 2]);                     /* sample 1 low byte */
}

/* --- transcription parsing --- */

static void test_parse_transcription_text(void) {
    char *t = voice_parse_transcription("{\"text\":\"  hello world \\n\"}");
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_STRING("hello world", t);
    free(t);
}

static void test_parse_transcription_blank(void) {
    TEST_ASSERT_NULL(voice_parse_transcription("{\"text\":\"\"}"));
    TEST_ASSERT_NULL(voice_parse_transcription("{\"text\":\"   \"}"));
    TEST_ASSERT_NULL(voice_parse_transcription("{}"));
    TEST_ASSERT_NULL(voice_parse_transcription("not json"));
}

/* --- abandon-aware wait --- */

typedef struct { int fd; int delay_ms; } Writer;

static void *delayed_write(void *arg) {
    Writer *w = arg;
    usleep(w->delay_ms * 1000);
    (void)!write(w->fd, "x\n", 2);
    return NULL;
}

static void assert_pipe_holds_x(int fd) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    TEST_ASSERT_EQUAL_INT(1, poll(&p, 1, 1000));
    char buf[8] = {0};
    TEST_ASSERT_EQUAL_INT(2, (int)read(fd, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("x\n", buf);
}

/* Forks a child that leads its own process group and sleeps for secs. */
static pid_t spawn_group_child(int secs) {
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        sleep(secs);
        _exit(0);
    }
    setpgid(pid, pid);
    return pid;
}

static void test_wait_returns_child_status(void) {
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    pid_t pid = fork();
    if (pid == 0) { setpgid(0, 0); _exit(3); }
    setpgid(pid, pid);
    int status = 0;
    TEST_ASSERT_EQUAL_INT(WAIT_EXITED, voice_wait_child(pid, p[0], &status));
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_INT(3, WEXITSTATUS(status));
    close(p[0]); close(p[1]);
}

static void test_wait_abandons_on_stdin(void) {
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    pid_t pid = spawn_group_child(30);
    Writer w = { p[1], 100 };
    pthread_t th;
    pthread_create(&th, NULL, delayed_write, &w);
    long t0 = now_ms();
    int status = 0;
    WaitResult r = voice_wait_child(pid, p[0], &status);
    long elapsed = now_ms() - t0;
    pthread_join(th, NULL);
    TEST_ASSERT_EQUAL_INT(WAIT_ABANDONED, r);
    TEST_ASSERT_LESS_THAN(20000, elapsed); /* the child sleeps 30 s */
    TEST_ASSERT_EQUAL_INT(-1, kill(pid, 0));
    TEST_ASSERT_EQUAL_INT(ESRCH, errno);
    assert_pipe_holds_x(p[0]);
    close(p[0]); close(p[1]);
}

static void test_wait_abandons_on_closed_fd(void) {
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    close(p[1]);
    close(p[0]);
    pid_t pid = spawn_group_child(30);
    long t0 = now_ms();
    int status = 0;
    WaitResult r = voice_wait_child(pid, p[0], &status);
    TEST_ASSERT_EQUAL_INT(WAIT_ABANDONED, r);
    TEST_ASSERT_LESS_THAN(20000, now_ms() - t0);
}

static void test_wait_abandons_on_hangup(void) {
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    close(p[1]);
    pid_t pid = spawn_group_child(30);
    int status = 0;
    TEST_ASSERT_EQUAL_INT(WAIT_ABANDONED, voice_wait_child(pid, p[0], &status));
    TEST_ASSERT_EQUAL_INT(-1, kill(pid, 0));
    TEST_ASSERT_EQUAL_INT(ESRCH, errno);
    close(p[0]);
}

static void test_wait_abandon_kills_process_group(void) {
    int in[2], held[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(in));
    TEST_ASSERT_EQUAL_INT(0, pipe(held));
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        if (fork() == 0) { sleep(5); _exit(0); }
        sleep(5);
        _exit(0);
    }
    setpgid(pid, pid);
    close(held[1]);
    Writer w = { in[1], 100 };
    pthread_t th;
    pthread_create(&th, NULL, delayed_write, &w);
    int status = 0;
    WaitResult r = voice_wait_child(pid, in[0], &status);
    pthread_join(th, NULL);
    /* EOF on held means every process holding its write end, the grandchild included, is dead. */
    struct pollfd pf = { .fd = held[0], .events = POLLIN };
    int ready = poll(&pf, 1, 1000);
    char c;
    ssize_t got = ready == 1 ? read(held[0], &c, 1) : -1;
    kill(-pid, SIGKILL);
    close(held[0]); close(in[0]); close(in[1]);
    TEST_ASSERT_EQUAL_INT(WAIT_ABANDONED, r);
    TEST_ASSERT_EQUAL_INT(1, ready);
    TEST_ASSERT_EQUAL_INT(0, (int)got);
}

/* Forks a group leader whose grandchild holds held_w open for 5 s; the leader
 * then exits or, with by_signal, dies from SIGKILL. */
static pid_t spawn_leader_with_grandchild(int held_w, int by_signal) {
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        if (fork() == 0) { sleep(5); _exit(0); }
        close(held_w);
        if (by_signal) raise(SIGKILL);
        _exit(0);
    }
    setpgid(pid, pid);
    return pid;
}

static void assert_wait_kills_group_after_exit(int by_signal) {
    int in[2], held[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(in));
    TEST_ASSERT_EQUAL_INT(0, pipe(held));
    pid_t pid = spawn_leader_with_grandchild(held[1], by_signal);
    close(held[1]);
    int status = 0;
    WaitResult r = voice_wait_child(pid, in[0], &status);
    struct pollfd pf = { .fd = held[0], .events = POLLIN };
    int ready = poll(&pf, 1, 1000);
    char c;
    ssize_t got = ready == 1 ? read(held[0], &c, 1) : -1;
    kill(-pid, SIGKILL);
    close(held[0]); close(in[0]); close(in[1]);
    TEST_ASSERT_EQUAL_INT(WAIT_EXITED, r);
    TEST_ASSERT_EQUAL_INT(by_signal, WIFSIGNALED(status) ? 1 : 0);
    TEST_ASSERT_EQUAL_INT(1, ready);
    TEST_ASSERT_EQUAL_INT(0, (int)got);
}

static void test_wait_kills_group_after_exit(void) { assert_wait_kills_group_after_exit(0); }
static void test_wait_kills_group_after_signal_death(void) { assert_wait_kills_group_after_exit(1); }

/* --- transcription over HTTP --- */

static char g_request[8192];

static char *capture_request(const char *body, void *ud) {
    (void)ud;
    snprintf(g_request, sizeof(g_request), "%s", body ? body : "");
    return strdup("{\"text\":\"hi\"}");
}

static MockAPIServer g_server;
static MockAPIResponse g_resp;

static void start_server(MockAPIResponse r) {
    g_resp = r;
    g_resp.endpoint = "/v1/audio/transcriptions";
    g_resp.method = "POST";
    g_server = (MockAPIServer){ .port = TEST_PORT, .responses = &g_resp, .response_count = 1 };
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);
}

static void make_wav(char *path, size_t len) {
    snprintf(path, len, "/tmp/voice-test-tx-%d.wav", (int)getpid());
    int16_t s[1600] = {0};
    TEST_ASSERT_EQUAL_INT(0, wav_write(path, s, 1600, 16000));
}

static void test_transcribe_posts_multipart(void) {
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    mock_api_server_stop(&g_server);
    unlink(wav);
    close(p[0]); close(p[1]);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_STRING("{\"text\":\"hi\"}", json);
    free(json);
    TEST_ASSERT_NOT_NULL(strstr(g_request, c.model));
    TEST_ASSERT_NOT_NULL(strstr(g_request, "audio/wav"));
}

static void test_transcribe_http_error(void) {
    start_server((MockAPIResponse){ .response_code = 500, .response_body = "boom" });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    mock_api_server_stop(&g_server);
    unlink(wav);
    close(p[0]); close(p[1]);
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NULL(json);
    TEST_ASSERT_EQUAL_STRING("HTTP 500: boom", err);
}

static void test_transcribe_abandons_on_stdin(void) {
    start_server((MockAPIResponse){ .response_code = 200, .response_body = "{}", .delay_ms = 5000 });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    Writer w = { p[1], 100 };
    pthread_t th;
    pthread_create(&th, NULL, delayed_write, &w);
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    pthread_join(th, NULL);
    unlink(wav);
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_STRING("record abandoned", err);
    assert_pipe_holds_x(p[0]);
    close(p[0]); close(p[1]);
    mock_api_server_stop(&g_server);
}

static void test_transcribe_abandons_on_hangup(void) {
    start_server((MockAPIResponse){ .response_code = 200, .response_body = "{}", .delay_ms = 3000 });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    close(p[1]);
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    unlink(wav);
    close(p[0]);
    mock_api_server_stop(&g_server);
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_NULL(json);
}

static void test_transcribe_times_out(void) {
    start_server((MockAPIResponse){ .response_code = 200, .response_body = "{}", .delay_ms = 3000 });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 500, &json, err, sizeof(err));
    unlink(wav);
    close(p[0]); close(p[1]);
    mock_api_server_stop(&g_server);
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NULL(json);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "Timeout"), err);
}

static void test_transcribe_refuses_other_protocols(void) {
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "ftp://127.0.0.1:%d/upload", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    unlink(wav);
    close(p[0]); close(p[1]);
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NULL(json);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "protocol"), err);
}

static void test_transcribe_caps_response_body(void) {
    size_t big = (1u << 20) + 4096;
    char *body = malloc(big + 1);
    memset(body, 'a', big);
    body[big] = '\0';
    start_server((MockAPIResponse){ .response_code = 200, .response_body = body });
    char wav[64], err[256] = "";
    make_wav(wav, sizeof(wav));
    VoiceConfig c;
    voice_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://127.0.0.1:%d/v1/audio/transcriptions", TEST_PORT);
    int p[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(p));
    char *json = NULL;
    int rc = voice_transcribe(&c, wav, p[0], 25000, &json, err, sizeof(err));
    mock_api_server_stop(&g_server);
    unlink(wav);
    close(p[0]); close(p[1]);
    free(body);
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NULL(json);
    TEST_ASSERT_EQUAL_STRING(curl_easy_strerror(CURLE_WRITE_ERROR), err);
}

/* --- macOS microphone authorization --- */

static void test_mic_status_mapping(void) {
    TEST_ASSERT_EQUAL_INT(CAPTURE_OK, capture_mic_status(0));      /* not determined */
    TEST_ASSERT_EQUAL_INT(CAPTURE_DENIED, capture_mic_status(1));  /* restricted */
    TEST_ASSERT_EQUAL_INT(CAPTURE_DENIED, capture_mic_status(2));  /* denied */
    TEST_ASSERT_EQUAL_INT(CAPTURE_OK, capture_mic_status(3));      /* authorized */
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    UNITY_BEGIN();
    RUN_TEST(test_config_defaults);
    RUN_TEST(test_config_parse_overrides);
    RUN_TEST(test_config_parse_rejects_bad_values);
    RUN_TEST(test_config_rejects_gate_not_below_no_speech);
    RUN_TEST(test_config_validate_resets_only_the_gate);
    RUN_TEST(test_config_notes_name_key_and_value_used);
    RUN_TEST(test_config_notes_unknown_key_and_unparseable_line);
    RUN_TEST(test_config_accepts_gate_below_no_speech_in_any_order);
    RUN_TEST(test_mic_prompt_pending);
    RUN_TEST(test_vad_all_zero_is_silent);
    RUN_TEST(test_mic_dead_only_for_exact_zeros);
    RUN_TEST(test_vad_low_noise_does_not_stop_at_2s);
    RUN_TEST(test_vad_default_waits_a_whole_recording);
    RUN_TEST(test_vad_no_speech_stops_at_5s);
    RUN_TEST(test_vad_speech_at_4s_is_kept);
    RUN_TEST(test_vad_speech_at_6s_is_ignored);
    RUN_TEST(test_vad_gate_blocks_short_noise);
    RUN_TEST(test_vad_stops_after_pause);
    RUN_TEST(test_vad_short_pause_continues);
    RUN_TEST(test_vad_cap_with_speech_is_done);
    RUN_TEST(test_vad_partial_frames);
    RUN_TEST(test_wav_header);
    RUN_TEST(test_parse_transcription_text);
    RUN_TEST(test_parse_transcription_blank);
    RUN_TEST(test_wait_returns_child_status);
    RUN_TEST(test_wait_abandons_on_stdin);
    RUN_TEST(test_wait_abandons_on_closed_fd);
    RUN_TEST(test_wait_abandons_on_hangup);
    RUN_TEST(test_wait_abandon_kills_process_group);
    RUN_TEST(test_wait_kills_group_after_exit);
    RUN_TEST(test_wait_kills_group_after_signal_death);
    RUN_TEST(test_transcribe_posts_multipart);
    RUN_TEST(test_transcribe_http_error);
    RUN_TEST(test_transcribe_abandons_on_stdin);
    RUN_TEST(test_transcribe_abandons_on_hangup);
    RUN_TEST(test_transcribe_times_out);
    RUN_TEST(test_transcribe_refuses_other_protocols);
    RUN_TEST(test_transcribe_caps_response_body);
    RUN_TEST(test_mic_status_mapping);
    return UNITY_END();
}
