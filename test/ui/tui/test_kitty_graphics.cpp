#include "unity.h"
#include "ui/tui/media/kitty_graphics.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static size_t count_apc(const std::string& s) {
    size_t n = 0;
    for (size_t pos = 0; (pos = s.find("\x1b_G", pos)) != std::string::npos; pos += 3) n++;
    return n;
}

static void test_probe_query_is_byte_exact(void) {
    const std::string expected = "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c";
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), probe_query().c_str());
    TEST_ASSERT_EQUAL_UINT(expected.size(), probe_query().size());
}

static void test_classify_probe(void) {
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Kitty, (int)classify_probe(ApcEvent{"Gi=31;OK"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Kitty,
                          (int)classify_probe(ApcEvent{"Gi=31;ENOENT:not supported"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Kitty, (int)classify_probe(ApcEvent{"Gi=31,s=1;OK"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::None, (int)classify_probe(Da1Event{}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Ignore, (int)classify_probe(ApcEvent{"Gi=32;OK"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Ignore, (int)classify_probe(ApcEvent{"Gi=310;OK"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Ignore, (int)classify_probe(ApcEvent{"G"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Ignore, (int)classify_probe(ApcEvent{"not graphics"}));
    TEST_ASSERT_EQUAL_INT((int)ProbeReply::Ignore, (int)classify_probe(ApcEvent{""}));
}

static void test_base64_vectors(void) {
    TEST_ASSERT_EQUAL_STRING("", encode_base64("").c_str());
    TEST_ASSERT_EQUAL_STRING("Zg==", encode_base64("f").c_str());
    TEST_ASSERT_EQUAL_STRING("Zm8=", encode_base64("fo").c_str());
    TEST_ASSERT_EQUAL_STRING("Zm9v", encode_base64("foo").c_str());
    TEST_ASSERT_EQUAL_STRING("Zm9vYg==", encode_base64("foob").c_str());
    TEST_ASSERT_EQUAL_STRING("Zm9vYmE=", encode_base64("fooba").c_str());
    TEST_ASSERT_EQUAL_STRING("Zm9vYmFy", encode_base64("foobar").c_str());
    TEST_ASSERT_EQUAL_STRING("AP8Q", encode_base64(std::string("\x00\xff\x10", 3)).c_str());
}

static void test_chunk_base64(void) {
    TEST_ASSERT_EQUAL_UINT(0, chunk_base64("", 4096).size());
    const std::string input(9000, 'A');
    const std::vector<std::string> chunks = chunk_base64(input, 4096);
    TEST_ASSERT_EQUAL_UINT(3, chunks.size());
    TEST_ASSERT_EQUAL_UINT(4096, chunks[0].size());
    TEST_ASSERT_EQUAL_UINT(4096, chunks[1].size());
    TEST_ASSERT_EQUAL_UINT(808, chunks[2].size());
    TEST_ASSERT_EQUAL_UINT(input.size(), chunks[0].size() + chunks[1].size() + chunks[2].size());
    TEST_ASSERT_EQUAL_STRING(input.c_str(), (chunks[0] + chunks[1] + chunks[2]).c_str());
}

static void test_transmit_png_single_and_multi_chunk(void) {
    const std::string one = transmit_png(1031, "Zm9v");
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=t,f=100,t=d,i=1031,q=2,m=0;Zm9v\x1b\\", one.c_str());

    const std::string big(8196, 'A');
    const std::string many = transmit_png(1031, big);
    TEST_ASSERT_EQUAL_UINT(3, count_apc(many));
    TEST_ASSERT_EQUAL_UINT(0, many.find("\x1b_Ga=t,f=100,t=d,i=1031,q=2,m=1;"));
    TEST_ASSERT_TRUE(many.find("\x1b_Gm=1;") != std::string::npos);
    TEST_ASSERT_TRUE(many.find("\x1b_Gm=0;") != std::string::npos);
    /* The continuation control carries only m. */
    const size_t second = many.find("\x1b_G", 3);
    TEST_ASSERT_TRUE(many.compare(second, 7, "\x1b_Gm=1;") == 0);
    /* PNG passthrough is the only transmit form: no raw f=24/f=32 escape exists. */
    TEST_ASSERT_TRUE(one.find("f=24") == std::string::npos);
    TEST_ASSERT_TRUE(one.find("f=32") == std::string::npos);
    TEST_ASSERT_TRUE(many.find("f=24") == std::string::npos);
    TEST_ASSERT_TRUE(many.find("f=32") == std::string::npos);
}

static void test_delete_and_place(void) {
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=d,q=2,d=I,i=1001\x1b\\", delete_image(1001).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=d,q=2,d=A\x1b\\", delete_all().c_str());

    const std::string no_src = place(1001, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=p,q=2,i=1001,p=1,c=40,r=20\x1b\\", no_src.c_str());
    TEST_ASSERT_TRUE(no_src.find("p=1") != std::string::npos);

    const std::string with_src = place(1001, 1, 10, 5, 20, 40, 100, 200);
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=p,q=2,i=1001,p=1,c=10,r=5,x=20,y=40,w=100,h=200\x1b\\",
                             with_src.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_probe_query_is_byte_exact);
    RUN_TEST(test_classify_probe);
    RUN_TEST(test_base64_vectors);
    RUN_TEST(test_chunk_base64);
    RUN_TEST(test_transmit_png_single_and_multi_chunk);
    RUN_TEST(test_delete_and_place);
    return UNITY_END();
}
