/* LS_TEST_SOURCES: components/lakeshark/core/ls_official_core.c */
/* Official-build signatures: the strings the hub and tiles Workers check. The expected values come
   from Python's hmac module, and bench/tests/test_official_gate.mjs checks the Worker side against
   the same ones, so the board and the Workers cannot drift apart. */

#include "ls_test.h"

#include "ls_official_core.h"

#include <stdio.h>
#include <string.h>

static uint8_t K[32];

static void key_init(void)
{
    for (int i = 0; i < 32; i++) K[i] = (uint8_t)i;
}

LS_CASE(hmac_matches_rfc4231_case_2_split_in_two)
{
    uint8_t mac[32];
    char h[65];
    static const char msg[] = "what do ya want for nothing?";
    ls_official_hmac((const uint8_t *)"Jefe", 4, msg, 10, msg + 10, sizeof(msg) - 1 - 10, mac);
    for (int i = 0; i < 32; i++) sprintf(h + 2 * i, "%02x", mac[i]);
    LS_EQ_STR(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

LS_CASE(tile_request_signs_the_path_without_its_query)
{
    char sig[LS_OFFICIAL_SIG_MAX];
    key_init();
    LS_CHECK(ls_official_sign_request_with(K, "k1", "GET", "/v1/1/2/3.mvt?x=1", NULL, "3.4.0-gabc", "-", sig, sizeof(sig)));
    LS_EQ_STR(sig, "k1.6b7ec6e8436c404b63e2ee2e75e6d1daf29a1fedebae785bd099de3c7322aa66");
}

LS_CASE(chat_post_signs_device_id_and_body_hash)
{
    char sig[LS_OFFICIAL_SIG_MAX], bh[65];
    static const char body[] = "{\"v\":1,\"note\":\"hi\"}";
    key_init();
    ls_official_sha256_hex(body, strlen(body), bh);
    LS_EQ_STR(bh, "9fbc5ff74bf59e0884e82214bbf657f89d3f72f067da16c642f554760b046b17");
    LS_CHECK(ls_official_sign_request_with(K, "k1", "POST", "/v1/chat/global", "3f9a0c12b7e4d581", "3.4.0-gabc", bh, sig, sizeof(sig)));
    LS_EQ_STR(sig, "k1.3cbe66c4d1387c4c64a89fb81841758047e3e739f2372508c791db23898603c8");
}

LS_CASE(bundle_gets_lssig_before_its_last_brace)
{
    char b[160] = "{\"v\":1,\"end\":1}\n";
    key_init();
    const size_t n = ls_official_sign_bundle_with(K, "k1", b, strlen(b), sizeof(b));
    LS_EQ_INT((int)n, (int)strlen(b));
    LS_EQ_STR(b, "{\"v\":1,\"end\":1,\"lssig\":\"k1.6694f318a2a208d2dfa4094556b4a08488b50e665f9515baddf2b89cbed99d5e\"}");
}

LS_CASE(bad_input_is_refused_not_signed)
{
    char sig[LS_OFFICIAL_SIG_MAX], small[40];
    key_init();
    LS_CHECK(!ls_official_sign_request_with(K, "K1", "GET", "/x", NULL, "v", "-", sig, sizeof(sig)));
    LS_CHECK(!ls_official_sign_request_with(K, "", "GET", "/x", NULL, "v", "-", sig, sizeof(sig)));
    LS_CHECK(!ls_official_sign_request_with(K, "k123456789", "GET", "/x", NULL, "v", "-", sig, sizeof(sig)));
    LS_CHECK(!ls_official_sign_request_with(K, "k1", "GET", "/x", NULL, "v", "-", small, sizeof(small)));
    LS_CHECK(!ls_official_sign_request_with(NULL, "k1", "GET", "/x", NULL, "v", "-", sig, sizeof(sig)));
    char cut[64] = "{\"v\":1,\"end\"";
    LS_EQ_INT((int)ls_official_sign_bundle_with(K, "k1", cut, strlen(cut), sizeof(cut)), 0);
    LS_EQ_STR(cut, "{\"v\":1,\"end\"");
    char tight[64] = "{\"v\":1}";
    LS_EQ_INT((int)ls_official_sign_bundle_with(K, "k1", tight, strlen(tight), sizeof(tight)), 0);
    LS_EQ_STR(tight, "{\"v\":1}");
}
