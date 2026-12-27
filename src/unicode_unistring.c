/* Implementation of the Unicode facade using GNU libunistring. */

#include "unicode.h"

#include <stdlib.h>

#include <unicase.h>
#include <unictype.h>
#include <unistr.h>

int unicode_decode_utf8(const uint8_t *s, size_t len, unicode_codepoint *out) {
  if (len == 0)
    return UNICODE_DECODE_INCOMPLETE;
  /* libunistring reports a lone F5-F7 as incomplete, but these bytes never
   * occur in UTF-8. */
  if (s[0] >= 0xF5)
    return UNICODE_DECODE_INVALID;

  ucs4_t uc;
  int n = u8_mbtoucr(&uc, s, len);
  if (n == -2)
    return UNICODE_DECODE_INCOMPLETE;
  if (n < 0)
    return UNICODE_DECODE_INVALID;
  *out = uc;
  return n;
}

int unicode_encode_utf8(unicode_codepoint cp, uint8_t out[4]) {
  if (!unicode_is_scalar(cp))
    return -1;
  return u8_uctomb(out, cp, 4);
}

bool unicode_is_valid_utf8(const uint8_t *s, size_t len) {
  return u8_check(s, len) == NULL;
}

bool unicode_is_scalar(unicode_codepoint cp) {
  return cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
}

unicode_category unicode_get_category(unicode_codepoint cp) {
  if (!unicode_is_scalar(cp))
    return UNICODE_CN;

  /* For a single character exactly one bit is set. */
  switch (uc_general_category(cp).bitmask) {
  case UC_CATEGORY_MASK_Lu:
    return UNICODE_LU;
  case UC_CATEGORY_MASK_Ll:
    return UNICODE_LL;
  case UC_CATEGORY_MASK_Lt:
    return UNICODE_LT;
  case UC_CATEGORY_MASK_Lm:
    return UNICODE_LM;
  case UC_CATEGORY_MASK_Lo:
    return UNICODE_LO;
  case UC_CATEGORY_MASK_Mn:
    return UNICODE_MN;
  case UC_CATEGORY_MASK_Mc:
    return UNICODE_MC;
  case UC_CATEGORY_MASK_Me:
    return UNICODE_ME;
  case UC_CATEGORY_MASK_Nd:
    return UNICODE_ND;
  case UC_CATEGORY_MASK_Nl:
    return UNICODE_NL;
  case UC_CATEGORY_MASK_No:
    return UNICODE_NO;
  case UC_CATEGORY_MASK_Pc:
    return UNICODE_PC;
  case UC_CATEGORY_MASK_Pd:
    return UNICODE_PD;
  case UC_CATEGORY_MASK_Ps:
    return UNICODE_PS;
  case UC_CATEGORY_MASK_Pe:
    return UNICODE_PE;
  case UC_CATEGORY_MASK_Pi:
    return UNICODE_PI;
  case UC_CATEGORY_MASK_Pf:
    return UNICODE_PF;
  case UC_CATEGORY_MASK_Po:
    return UNICODE_PO;
  case UC_CATEGORY_MASK_Sm:
    return UNICODE_SM;
  case UC_CATEGORY_MASK_Sc:
    return UNICODE_SC;
  case UC_CATEGORY_MASK_Sk:
    return UNICODE_SK;
  case UC_CATEGORY_MASK_So:
    return UNICODE_SO;
  case UC_CATEGORY_MASK_Zs:
    return UNICODE_ZS;
  case UC_CATEGORY_MASK_Zl:
    return UNICODE_ZL;
  case UC_CATEGORY_MASK_Zp:
    return UNICODE_ZP;
  case UC_CATEGORY_MASK_Cc:
    return UNICODE_CC;
  case UC_CATEGORY_MASK_Cf:
    return UNICODE_CF;
  case UC_CATEGORY_MASK_Cs:
    return UNICODE_CS;
  case UC_CATEGORY_MASK_Co:
    return UNICODE_CO;
  default:
    return UNICODE_CN;
  }
}

typedef uint8_t *case_map(const uint8_t *, size_t, const char *, uninorm_t,
                          uint8_t *, size_t *);

/*
 * Maps into out, which is large enough for the mapping to allocate nothing.
 * A NULL language takes no locale-specific rules such as Turkish dotless i.
 */
static bool map_case(case_map *map, const uint8_t *s, size_t len, uint8_t *out,
                     size_t *out_len) {
  if (!unicode_is_valid_utf8(s, len))
    return false;
  size_t n = len * UNICODE_CASE_GROWTH;
  uint8_t *mapped = map(s, len, NULL, NULL, out, &n);
  /* Unicode data beyond the bound must never write past out. */
  if (mapped != out)
    abort();
  *out_len = n;
  return true;
}

bool unicode_foldcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                           size_t *out_len) {
  return map_case(u8_casefold, s, len, out, out_len);
}

bool unicode_is_alphabetic(unicode_codepoint cp) {
  return unicode_is_scalar(cp) && uc_is_property_alphabetic(cp);
}

bool unicode_is_white_space(unicode_codepoint cp) {
  return unicode_is_scalar(cp) && uc_is_property_white_space(cp);
}

bool unicode_is_uppercase(unicode_codepoint cp) {
  return unicode_is_scalar(cp) && uc_is_property_uppercase(cp);
}

bool unicode_is_lowercase(unicode_codepoint cp) {
  return unicode_is_scalar(cp) && uc_is_property_lowercase(cp);
}

int unicode_digit_value(unicode_codepoint cp) {
  if (unicode_get_category(cp) != UNICODE_ND)
    return -1;
  return uc_decimal_value(cp);
}

unicode_codepoint unicode_upcase(unicode_codepoint cp) {
  return unicode_is_scalar(cp) ? uc_toupper(cp) : cp;
}

unicode_codepoint unicode_downcase(unicode_codepoint cp) {
  return unicode_is_scalar(cp) ? uc_tolower(cp) : cp;
}

unicode_codepoint unicode_foldcase(unicode_codepoint cp) {
  uint8_t buf[4];
  int n = unicode_encode_utf8(cp, buf);
  if (n < 0)
    return cp;
  uint8_t folded[sizeof(buf) * UNICODE_CASE_GROWTH];
  size_t len = 0;
  unicode_foldcase_utf8(buf, (size_t)n, folded, &len);

  /* Where the full folding takes several characters, the simple one
   * agrees with the lowercase mapping. */
  unicode_codepoint result;
  int m = unicode_decode_utf8(folded, len, &result);
  if (m < 0 || (size_t)m != len)
    result = unicode_downcase(cp);
  return result;
}

bool unicode_upcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                         size_t *out_len) {
  return map_case(u8_toupper, s, len, out, out_len);
}

bool unicode_downcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                           size_t *out_len) {
  return map_case(u8_tolower, s, len, out, out_len);
}
