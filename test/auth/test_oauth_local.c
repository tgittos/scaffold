#include "../../test/unity/unity.h"
#include "auth/oauth_local.h"
#include <cosmo.h>
#include <stdlib.h>

static const char* const kRemoteVars[] = {"SSH_CLIENT", "SSH_TTY", "CODESPACES", "REMOTE_CONTAINERS", NULL};

void setUp(void) {
    for (int i = 0; kRemoteVars[i]; i++) unsetenv(kRemoteVars[i]);
    unsetenv("DISPLAY");
    unsetenv("WAYLAND_DISPLAY");
}

void tearDown(void) {}

void test_linux_without_display_is_headless(void) {
    if (!IsLinux()) TEST_IGNORE_MESSAGE("Linux only");
    TEST_ASSERT_EQUAL_INT(1, oauth_local_is_headless());
}

void test_linux_with_display_is_not_headless(void) {
    if (!IsLinux()) TEST_IGNORE_MESSAGE("Linux only");
    setenv("DISPLAY", ":0", 1);
    TEST_ASSERT_EQUAL_INT(0, oauth_local_is_headless());
}

void test_ssh_session_is_headless(void) {
    setenv("SSH_TTY", "/dev/pts/0", 1);
    TEST_ASSERT_EQUAL_INT(1, oauth_local_is_headless());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_linux_without_display_is_headless);
    RUN_TEST(test_linux_with_display_is_not_headless);
    RUN_TEST(test_ssh_session_is_headless);
    return UNITY_END();
}
