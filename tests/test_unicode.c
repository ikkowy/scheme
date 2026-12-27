#include "check.h"
#include "unicode.h"

#include <stdlib.h>

#define DECODE(bytes, out)                                                     \
  unicode_decode_utf8((const uint8_t *)(bytes), sizeof(bytes) - 1, (out))

static void test_decode_valid(void) {
  unicode_codepoint cp = 0;

  CHECK_EQ_INT(DECODE("A", &cp), 1);
  CHECK_EQ_INT(cp, 0x41);

  CHECK_EQ_INT(DECODE("\xC3\xA9", &cp), 2); /* é */
  CHECK_EQ_INT(cp, 0xE9);

  CHECK_EQ_INT(DECODE("\xE2\x82\xAC", &cp), 3); /* € */
  CHECK_EQ_INT(cp, 0x20AC);

  CHECK_EQ_INT(DECODE("\xF0\x9F\x98\x80", &cp), 4); /* 😀 */
  CHECK_EQ_INT(cp, 0x1F600);

  CHECK_EQ_INT(DECODE("\xF4\x8F\xBF\xBF", &cp), 4); /* U+10FFFF */
  CHECK_EQ_INT(cp, 0x10FFFF);

  /* Only the first character is consumed. */
  CHECK_EQ_INT(DECODE("ab", &cp), 1);
  CHECK_EQ_INT(cp, 0x61);
}

static void test_decode_invalid(void) {
  unicode_codepoint cp = 0x12345;
  int invalid = UNICODE_DECODE_INVALID;

  CHECK_EQ_INT(DECODE("\x80", &cp), invalid);         /* stray continuation */
  CHECK_EQ_INT(DECODE("\xC0\xAF", &cp), invalid);     /* overlong '/' */
  CHECK_EQ_INT(DECODE("\xE0\x80\xAF", &cp), invalid); /* overlong, 3 bytes */
  CHECK_EQ_INT(DECODE("\xED\xA0\x80", &cp), invalid); /* surrogate */
  CHECK_EQ_INT(DECODE("\xF4\x90\x80\x80", &cp), invalid); /* U+110000 */
  CHECK_EQ_INT(DECODE("\xC3\x41", &cp), invalid);         /* bad continuation */
  CHECK_EQ_INT(DECODE("\xFF", &cp), invalid);

  /* Prefixes that are already invalid, whatever follows. */
  CHECK_EQ_INT(DECODE("\xC0", &cp), invalid);
  CHECK_EQ_INT(DECODE("\xE0\x80", &cp), invalid);
  CHECK_EQ_INT(DECODE("\xED\xA0", &cp), invalid);
  CHECK_EQ_INT(DECODE("\xF4\x90", &cp), invalid);
  CHECK_EQ_INT(DECODE("\xF5", &cp), invalid);
  CHECK_EQ_INT(DECODE("\xF7", &cp), invalid);

  CHECK_EQ_INT(cp, 0x12345);
}

static void test_decode_incomplete(void) {
  unicode_codepoint cp = 0x12345;
  int incomplete = UNICODE_DECODE_INCOMPLETE;

  CHECK_EQ_INT(unicode_decode_utf8((const uint8_t *)"", 0, &cp), incomplete);
  CHECK_EQ_INT(DECODE("\xC3", &cp), incomplete);
  CHECK_EQ_INT(DECODE("\xE2", &cp), incomplete);
  CHECK_EQ_INT(DECODE("\xE2\x82", &cp), incomplete);
  CHECK_EQ_INT(DECODE("\xF0\x9F\x98", &cp), incomplete);
  CHECK_EQ_INT(DECODE("\xF4\x8F\xBF", &cp), incomplete);

  CHECK_EQ_INT(cp, 0x12345);
}

static void test_encode(void) {
  uint8_t buf[4];

  CHECK_EQ_INT(unicode_encode_utf8(0x41, buf), 1);
  CHECK(buf[0] == 'A');

  CHECK_EQ_INT(unicode_encode_utf8(0x20AC, buf), 3);
  CHECK(memcmp(buf, "\xE2\x82\xAC", 3) == 0);

  CHECK_EQ_INT(unicode_encode_utf8(0x1F600, buf), 4);
  CHECK(memcmp(buf, "\xF0\x9F\x98\x80", 4) == 0);

  CHECK_EQ_INT(unicode_encode_utf8(0xD800, buf), -1);
  CHECK_EQ_INT(unicode_encode_utf8(0x110000, buf), -1);

  int roundtrip_errors = 0;
  for (unicode_codepoint cp = 0; cp <= 0x10FFFF; cp++) {
    if (!unicode_is_scalar(cp))
      continue;
    unicode_codepoint back = 0;
    int n = unicode_encode_utf8(cp, buf);
    if (n < 1 || unicode_decode_utf8(buf, (size_t)n, &back) != n || back != cp)
      roundtrip_errors++;
  }
  CHECK_EQ_INT(roundtrip_errors, 0);
}

static void test_is_valid_utf8(void) {
  const char *text = "naïve café €";

  CHECK(unicode_is_valid_utf8((const uint8_t *)"", 0));
  CHECK(unicode_is_valid_utf8((const uint8_t *)text, strlen(text)));
  CHECK(!unicode_is_valid_utf8((const uint8_t *)"ab\xC0\xAF", 4));
  CHECK(!unicode_is_valid_utf8((const uint8_t *)"ab\xC3", 3));
}

static void test_is_scalar(void) {
  CHECK(unicode_is_scalar(0));
  CHECK(unicode_is_scalar(0xD7FF));
  CHECK(!unicode_is_scalar(0xD800));
  CHECK(!unicode_is_scalar(0xDFFF));
  CHECK(unicode_is_scalar(0xE000));
  CHECK(unicode_is_scalar(0x10FFFF));
  CHECK(!unicode_is_scalar(0x110000));
}

static void test_category(void) {
  CHECK_EQ_INT(unicode_get_category('A'), UNICODE_LU);
  CHECK_EQ_INT(unicode_get_category('z'), UNICODE_LL);
  CHECK_EQ_INT(unicode_get_category(0x01C5), UNICODE_LT); /* ǅ */
  CHECK_EQ_INT(unicode_get_category(0x02B0), UNICODE_LM); /* ʰ */
  CHECK_EQ_INT(unicode_get_category(0x05D0), UNICODE_LO); /* א */
  CHECK_EQ_INT(unicode_get_category(0x0301), UNICODE_MN); /* combining ´ */
  CHECK_EQ_INT(unicode_get_category(0x0903), UNICODE_MC);
  CHECK_EQ_INT(unicode_get_category(0x20DD), UNICODE_ME);
  CHECK_EQ_INT(unicode_get_category('7'), UNICODE_ND);
  CHECK_EQ_INT(unicode_get_category(0x0663), UNICODE_ND); /* Arabic 3 */
  CHECK_EQ_INT(unicode_get_category(0x2160), UNICODE_NL); /* Ⅰ */
  CHECK_EQ_INT(unicode_get_category(0x00BD), UNICODE_NO); /* ½ */
  CHECK_EQ_INT(unicode_get_category('_'), UNICODE_PC);
  CHECK_EQ_INT(unicode_get_category('-'), UNICODE_PD);
  CHECK_EQ_INT(unicode_get_category('('), UNICODE_PS);
  CHECK_EQ_INT(unicode_get_category(')'), UNICODE_PE);
  CHECK_EQ_INT(unicode_get_category(0x00AB), UNICODE_PI); /* « */
  CHECK_EQ_INT(unicode_get_category(0x00BB), UNICODE_PF); /* » */
  CHECK_EQ_INT(unicode_get_category('!'), UNICODE_PO);
  CHECK_EQ_INT(unicode_get_category('+'), UNICODE_SM);
  CHECK_EQ_INT(unicode_get_category(0x20AC), UNICODE_SC); /* € */
  CHECK_EQ_INT(unicode_get_category('^'), UNICODE_SK);
  CHECK_EQ_INT(unicode_get_category(0x00A9), UNICODE_SO); /* © */
  CHECK_EQ_INT(unicode_get_category(' '), UNICODE_ZS);
  CHECK_EQ_INT(unicode_get_category(0x2028), UNICODE_ZL);
  CHECK_EQ_INT(unicode_get_category(0x2029), UNICODE_ZP);
  CHECK_EQ_INT(unicode_get_category('\n'), UNICODE_CC);
  CHECK_EQ_INT(unicode_get_category(0x200D), UNICODE_CF);
  CHECK_EQ_INT(unicode_get_category(0xE000), UNICODE_CO);
  CHECK_EQ_INT(unicode_get_category(0x0378), UNICODE_CN); /* unassigned */
  CHECK_EQ_INT(unicode_get_category(0x110000), UNICODE_CN);
}

typedef bool case_fn(const uint8_t *, size_t, uint8_t *, size_t *);

/* Maps in into a buffer of exactly the room the mapping may take. */
static void check_case(case_fn *fn, const char *in, const char *expected) {
  size_t len = strlen(in);
  uint8_t *out = malloc(len * UNICODE_CASE_GROWTH + 1);
  size_t out_len = 0;
  CHECK(out != NULL && fn((const uint8_t *)in, len, out, &out_len));
  if (out != NULL)
    CHECK_EQ_BYTES(out, out_len, expected);
  free(out);
}

static void test_case_utf8(void) {
  check_case(unicode_foldcase_utf8, "", "");
  check_case(unicode_foldcase_utf8, "hello", "hello");
  check_case(unicode_foldcase_utf8, "HELLO World", "hello world");
  check_case(unicode_foldcase_utf8, "NAÏVE CAFÉ", "naïve café");
  /* ß expands to two characters. */
  check_case(unicode_foldcase_utf8, "Straße", "strasse");
  /* Final sigma folds to σ too. */
  check_case(unicode_foldcase_utf8, "ΣΊΣΥΦΟΣ", "σίσυφοσ");
  check_case(unicode_foldcase_utf8, "İ", "i\xCC\x87");
  /* Three times as long, the most there is. */
  check_case(unicode_foldcase_utf8, "\xCE\x90", "\xCE\xB9\xCC\x88\xCC\x81");
  check_case(unicode_upcase_utf8, "\xCE\x90\xCE\x90",
             "\xCE\x99\xCC\x88\xCC\x81\xCE\x99\xCC\x88\xCC\x81");
  check_case(unicode_upcase_utf8, "straße", "STRASSE");
  check_case(unicode_downcase_utf8, "İ", "i\xCC\x87");
  check_case(unicode_downcase_utf8, "ΟΔΟΣ", "οδος");
  /* Shorter by three times. */
  check_case(unicode_foldcase_utf8, "\xE2\x84\xAA", "k");

  uint8_t out[9];
  size_t out_len = 0;
  CHECK(!unicode_foldcase_utf8((const uint8_t *)"A\xC0\xAF", 3, out, &out_len));
}

int main(void) {
  test_decode_valid();
  test_decode_invalid();
  test_decode_incomplete();
  test_encode();
  test_is_valid_utf8();
  test_is_scalar();
  test_category();
  test_case_utf8();
  return CHECK_DONE();
}
