/* Minimal test macros. A test's main() returns CHECK_DONE() for CTest. */

#ifndef SCHEME_CHECK_H
#define SCHEME_CHECK_H

#include <stdio.h>
#include <string.h>

static int check_failures = 0;
static int check_count = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    check_count++;                                                             \
    if (!(cond)) {                                                             \
      check_failures++;                                                        \
      fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond);       \
    }                                                                          \
  } while (0)

#define CHECK_EQ_INT(actual, expected)                                         \
  do {                                                                         \
    long long check_a_ = (long long)(actual);                                  \
    long long check_e_ = (long long)(expected);                                \
    check_count++;                                                             \
    if (check_a_ != check_e_) {                                                \
      check_failures++;                                                        \
      fprintf(stderr, "%s:%d: FAILED: %s == %lld, expected %lld\n", __FILE__,  \
              __LINE__, #actual, check_a_, check_e_);                          \
    }                                                                          \
  } while (0)

/* Compares a byte buffer of the given length with a NUL-terminated string. */
#define CHECK_EQ_BYTES(actual, actual_len, expected)                           \
  do {                                                                         \
    const char *check_a_ = (const char *)(actual);                             \
    size_t check_n_ = (actual_len);                                            \
    const char *check_e_ = (expected);                                         \
    check_count++;                                                             \
    if (check_n_ != strlen(check_e_) ||                                        \
        memcmp(check_a_, check_e_, check_n_) != 0) {                           \
      check_failures++;                                                        \
      fprintf(stderr,                                                          \
              "%s:%d: FAILED: %s == \"%.*s\", "                                \
              "expected \"%s\"\n",                                             \
              __FILE__, __LINE__, #actual, (int)check_n_, check_a_, check_e_); \
    }                                                                          \
  } while (0)

#define CHECK_DONE()                                                           \
  (fprintf(stderr, "%d of %d checks passed\n", check_count - check_failures,   \
           check_count),                                                       \
   check_failures == 0 ? 0 : 1)

#endif
