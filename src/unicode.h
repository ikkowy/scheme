/*
 * Unicode facade.
 *
 * Hides the underlying Unicode library behind a small, stable interface.
 * All text is UTF-8.
 */

#ifndef SCHEME_UNICODE_H
#define SCHEME_UNICODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** A Unicode code point. */
typedef uint32_t unicode_codepoint;

/** Error results of unicode_decode_utf8(). */
enum {
  /** The bytes can never start a well-formed sequence. */
  UNICODE_DECODE_INVALID = -1,
  /** The bytes are a valid prefix; more input may complete them. */
  UNICODE_DECODE_INCOMPLETE = -2
};

/**
 * Decodes the first character of a UTF-8 sequence.
 *
 * @param s    Input bytes.
 * @param len  Number of bytes available in @p s; 0 yields
 *             ::UNICODE_DECODE_INCOMPLETE.
 * @param out  Receives the code point; left untouched on failure.
 * @return Number of bytes consumed (1-4), ::UNICODE_DECODE_INVALID or
 *         ::UNICODE_DECODE_INCOMPLETE.
 */
int unicode_decode_utf8(const uint8_t *s, size_t len, unicode_codepoint *out);

/**
 * Encodes a code point as UTF-8.
 *
 * @param cp   Code point to encode.
 * @param out  Receives up to 4 bytes.
 * @return Number of bytes written (1-4), or -1 if @p cp is not a scalar
 *         value.
 */
int unicode_encode_utf8(unicode_codepoint cp, uint8_t out[4]);

/** Checks whether @p s is entirely well-formed UTF-8. */
bool unicode_is_valid_utf8(const uint8_t *s, size_t len);

/** Checks for a scalar value: at most U+10FFFF and not a surrogate. */
bool unicode_is_scalar(unicode_codepoint cp);

/** Unicode General_Category values. */
typedef enum {
  UNICODE_LU,
  UNICODE_LL,
  UNICODE_LT,
  UNICODE_LM,
  UNICODE_LO,
  UNICODE_MN,
  UNICODE_MC,
  UNICODE_ME,
  UNICODE_ND,
  UNICODE_NL,
  UNICODE_NO,
  UNICODE_PC,
  UNICODE_PD,
  UNICODE_PS,
  UNICODE_PE,
  UNICODE_PI,
  UNICODE_PF,
  UNICODE_PO,
  UNICODE_SM,
  UNICODE_SC,
  UNICODE_SK,
  UNICODE_SO,
  UNICODE_ZS,
  UNICODE_ZL,
  UNICODE_ZP,
  UNICODE_CC,
  UNICODE_CF,
  UNICODE_CS,
  UNICODE_CO,
  UNICODE_CN
} unicode_category;

/**
 * Returns the General_Category of a code point.
 *
 * Non-scalar values yield ::UNICODE_CN.
 */
unicode_category unicode_get_category(unicode_codepoint cp);

/** The Alphabetic property. */
bool unicode_is_alphabetic(unicode_codepoint cp);

/** The White_Space property. */
bool unicode_is_white_space(unicode_codepoint cp);

/** The Uppercase property. */
bool unicode_is_uppercase(unicode_codepoint cp);

/** The Lowercase property. */
bool unicode_is_lowercase(unicode_codepoint cp);

/** The value of a decimal digit (category Nd), or -1 for other characters. */
int unicode_digit_value(unicode_codepoint cp);

/** The simple uppercase mapping: one character for one character. */
unicode_codepoint unicode_upcase(unicode_codepoint cp);

/** The simple lowercase mapping. */
unicode_codepoint unicode_downcase(unicode_codepoint cp);

/** The simple case folding. */
unicode_codepoint unicode_foldcase(unicode_codepoint cp);

/*
 * The full case mappings make UTF-8 at most this many times longer, as
 * U+0390 does.
 */
#define UNICODE_CASE_GROWTH 3

/**
 * Applies the full uppercase mapping to a UTF-8 string, without
 * language-specific rules, and allocates nothing.
 *
 * @param s        UTF-8 input.
 * @param len      Length of @p s in bytes.
 * @param out      Receives the result, not NUL-terminated; room for
 *                 UNICODE_CASE_GROWTH * @p len bytes, and at least one.
 * @param out_len  Receives the length of the result in bytes.
 * @return false on invalid UTF-8.
 */
bool unicode_upcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                         size_t *out_len);

/** Like unicode_upcase_utf8(), with the full lowercase mapping. */
bool unicode_downcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                           size_t *out_len);

/**
 * Like unicode_upcase_utf8(), with full case folding. No normalization is
 * performed. Folding needs no context, so it may go a piece at a time.
 */
bool unicode_foldcase_utf8(const uint8_t *s, size_t len, uint8_t *out,
                           size_t *out_len);

#endif
