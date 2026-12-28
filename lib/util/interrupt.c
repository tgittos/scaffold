#include "interrupt.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_interrupt_flag = 0;
static volatile sig_atomic_t g_acknowledging = 0;
static struct sigaction g_old_action;
static int g_handler_installed = 0;
static void (*volatile g_press_fn)(void) = NULL;

static void interrupt_handler(int sig) {
    (void)sig;
    void (*fn)(void) = g_press_fn;
    if (fn != NULL) {
        fn();
    } else {
        interrupt_handler_trigger();
    }
}

void interrupt_set_press_handler(void (*fn)(void)) {
    g_press_fn = fn;
}

int interrupt_init(void) {
    if (g_handler_installed) {
        return 0;
    }

    struct sigaction new_action;
    memset(&new_action, 0, sizeof(new_action));
    new_action.sa_handler = interrupt_handler;
    sigemptyset(&new_action.sa_mask);
    new_action.sa_flags = 0;

    if (sigaction(SIGINT, &new_action, &g_old_action) != 0) {
        return -1;
    }

    g_handler_installed = 1;
    g_interrupt_flag = 0;
    g_acknowledging = 0;

    return 0;
}

void interrupt_cleanup(void) {
    if (!g_handler_installed) {
        return;
    }

    sigaction(SIGINT, &g_old_action, NULL);
    g_handler_installed = 0;
    g_interrupt_flag = 0;
    g_acknowledging = 0;
}

int interrupt_pending(void) {
    return g_interrupt_flag != 0 && g_acknowledging == 0;
}

int interrupt_requested(void) {
    return g_interrupt_flag != 0;
}

void interrupt_clear(void) {
    g_interrupt_flag = 0;
    g_acknowledging = 0;
}

void interrupt_acknowledge(void) {
    g_acknowledging = 1;
}

static volatile sig_atomic_t g_wake_write_fd = -1;
static int g_wake_read_fd = -1;
static pthread_once_t g_wake_once = PTHREAD_ONCE_INIT;

static void wake_pipe_init(void) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return;
    /* A full pipe must never block the signal handler. */
    fcntl(fds[1], F_SETFL, O_NONBLOCK);
    g_wake_read_fd = fds[0];
    g_wake_write_fd = fds[1];
}

int interrupt_wake_fd(void) {
    pthread_once(&g_wake_once, wake_pipe_init);
    return g_wake_read_fd;
}

void interrupt_handler_trigger(void) {
    g_interrupt_flag = 1;
    g_acknowledging = 0;
    const int fd = g_wake_write_fd;
    if (fd >= 0) {
        const int saved_errno = errno;
        (void)!write(fd, "i", 1);
        errno = saved_errno;
    }
}

static void (*volatile g_winch_fn)(void) = NULL;

static void winch_handler(int sig) {
    (void)sig;
    if (g_winch_fn != NULL) g_winch_fn();
}

void interrupt_set_winch_handler(void (*fn)(void)) {
    g_winch_fn = fn;
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = winch_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    sigaction(SIGWINCH, &action, NULL);
}
