/*
 * JSON as SRFI 180 describes it: the natives that read tokens and write
 * strings, which srfi-180.scm builds the library (srfi 180) on.
 */
#include "srfi-180.h"

#include "scheme_module.h"

#include <stdio.h>
#include <string.h>

extern const unsigned char srfi_180_source[];
extern const size_t srfi_180_source_size;

static const scheme_module_api *api;

enum {
  /* Bytes of a string gathered before they become a piece of it. */
  BUFFER = 4096,
  /* The slots of a reader. */
  SLOT_SOURCE = 0, /* the port or the generator of characters */
  SLOT_STACK,      /* #t for each object and #f for each array open */
  SLOT_PIECES,     /* the pieces of a long string, the last first */
  SLOTS
};

/* What the reader expects between tokens. */
typedef enum {
  EXPECT_VALUE,
  EXPECT_FIRST_VALUE, /* a value or the end of an array */
  EXPECT_FIRST_KEY,   /* a key or the end of an object */
  EXPECT_KEY,
  EXPECT_COLON,
  EXPECT_COMMA, /* a comma or the end of the innermost structure */
  EXPECT_DONE   /* nothing: the text has ended */
} expectation;

/* The part of a token the reader is in. */
typedef enum {
  LEX_NONE,
  LEX_STRING,
  LEX_ESCAPE,
  LEX_UNICODE,
  LEX_LOW_BACKSLASH, /* a high surrogate was read, \ of the low must follow */
  LEX_LOW_U,
  LEX_NUMBER,
  LEX_LITERAL
} lexer_state;

/* The part of a number the reader is in, after what it names. */
typedef enum {
  NUM_MINUS,
  NUM_ZERO,
  NUM_INTEGER,
  NUM_POINT,
  NUM_FRACTION,
  NUM_E,
  NUM_SIGN,
  NUM_EXPONENT
} number_state;

typedef enum {
  TOKEN_ARRAY_START,
  TOKEN_ARRAY_END,
  TOKEN_OBJECT_START,
  TOKEN_OBJECT_END,
  TOKEN_STRING,
  TOKEN_NUMBER,
  TOKEN_TRUE,
  TOKEN_FALSE,
  TOKEN_NULL,
  TOKEN_EOF
} token_kind;

typedef enum {
  STEP_CONSUME,    /* the character belongs to what is read */
  STEP_TOKEN,      /* and it completes a token */
  STEP_TOKEN_KEEP, /* a token ended before the character */
  STEP_ERROR
} step_result;

/* The native memory of a reader. */
typedef struct {
  expectation expect;
  lexer_state lex;
  number_state number;
  token_kind token;
  bool key;       /* the string read is a key */
  bool in_object; /* the innermost structure is an object */
  bool generator; /* characters come from a generator, not a port */
  bool pending;   /* a character from the generator waits in next */
  bool failed;    /* an error ended the text */
  int32_t next;   /* that character, or -1 for the end */
  const char *literal;
  size_t literal_at;
  uint32_t unicode, high;
  int digits;
  uint64_t depth, depth_limit;
  uint64_t count, count_limit;
  const char *error;
  size_t len;
  char text[BUFFER];
} reader;

static const scheme_object_type READER = {sizeof(scheme_object_type),
                                          "json-reader", NULL};
static const scheme_object_type KIND = {sizeof(scheme_object_type),
                                        "json-error", NULL};

static scheme_native_result json_fail(scheme_context *cx, const char *message,
                                      size_t count,
                                      const scheme_handle *irritants) {
  scheme_handle kind = api->module_state(cx);
  if (kind == 0)
    return SCHEME_NATIVE_STOP;
  return api->fail_kind(cx, kind, message, count, irritants);
}

static bool is_space(int32_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int hex_value(int32_t c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

/* Adds the UTF-8 of a code point; the caller leaves room for it. */
static void add_char(reader *r, uint32_t c) {
  char *p = r->text + r->len;
  if (c < 0x80) {
    p[0] = (char)c;
    r->len += 1;
  } else if (c < 0x800) {
    p[0] = (char)(0xc0 | c >> 6);
    p[1] = (char)(0x80 | (c & 0x3f));
    r->len += 2;
  } else if (c < 0x10000) {
    p[0] = (char)(0xe0 | c >> 12);
    p[1] = (char)(0x80 | (c >> 6 & 0x3f));
    p[2] = (char)(0x80 | (c & 0x3f));
    r->len += 3;
  } else {
    p[0] = (char)(0xf0 | c >> 18);
    p[1] = (char)(0x80 | (c >> 12 & 0x3f));
    p[2] = (char)(0x80 | (c >> 6 & 0x3f));
    p[3] = (char)(0x80 | (c & 0x3f));
    r->len += 4;
  }
}

static step_result fail_step(reader *r, const char *error) {
  r->error = error;
  return STEP_ERROR;
}

static step_result unexpected(reader *r, int32_t c) {
  return fail_step(r,
                   c < 0 ? "unexpected end of input" : "unexpected character");
}

static step_result token(reader *r, token_kind kind, step_result result) {
  r->token = kind;
  r->lex = LEX_NONE;
  return result;
}

static step_result string_step(reader *r, int32_t c) {
  if (c < 0)
    return fail_step(r, "unterminated string");
  if (c == '"')
    return token(r, TOKEN_STRING, STEP_TOKEN);
  if (c == '\\') {
    r->lex = LEX_ESCAPE;
  } else if (c < 0x20) {
    return fail_step(r, "control character in a string");
  } else {
    add_char(r, (uint32_t)c);
  }
  return STEP_CONSUME;
}

static step_result escape_step(reader *r, int32_t c) {
  static const char FROM[] = "\"\\/bfnrt", TO[] = "\"\\/\b\f\n\r\t";
  const char *p = c > 0 && c < 0x80 ? strchr(FROM, (int)c) : NULL;
  r->lex = LEX_STRING;
  if (c == 'u') {
    r->lex = LEX_UNICODE;
    r->unicode = 0;
    r->digits = 0;
  } else if (p != NULL) {
    add_char(r, (uint32_t)TO[p - FROM]);
  } else {
    return fail_step(r, c < 0 ? "unterminated string" : "invalid escape");
  }
  return STEP_CONSUME;
}

static step_result unicode_step(reader *r, int32_t c) {
  int v = hex_value(c);
  if (v < 0)
    return fail_step(r, c < 0 ? "unterminated string" : "invalid escape");
  r->unicode = r->unicode << 4 | (uint32_t)v;
  if (++r->digits < 4)
    return STEP_CONSUME;
  uint32_t u = r->unicode;
  bool low = u >= 0xdc00 && u <= 0xdfff;
  r->lex = LEX_STRING;
  if (r->high != 0) {
    if (!low)
      return fail_step(r, "unpaired surrogate");
    add_char(r, 0x10000 + ((r->high - 0xd800) << 10) + (u - 0xdc00));
    r->high = 0;
  } else if (u >= 0xd800 && u <= 0xdbff) {
    r->high = u;
    r->lex = LEX_LOW_BACKSLASH;
  } else if (low) {
    return fail_step(r, "unpaired surrogate");
  } else {
    add_char(r, u);
  }
  return STEP_CONSUME;
}

static bool is_digit(int32_t c) { return c >= '0' && c <= '9'; }

static step_result number_step(reader *r, int32_t c) {
  number_state next;
  switch (r->number) {
  case NUM_MINUS:
    if (!is_digit(c))
      return unexpected(r, c);
    next = c == '0' ? NUM_ZERO : NUM_INTEGER;
    break;
  case NUM_ZERO:
  case NUM_INTEGER:
  case NUM_FRACTION:
    if (is_digit(c) && r->number != NUM_ZERO)
      next = r->number;
    else if (is_digit(c))
      return fail_step(r, "leading zero in a number");
    else if (c == '.' && r->number != NUM_FRACTION)
      next = NUM_POINT;
    else if (c == 'e' || c == 'E')
      next = NUM_E;
    else
      return token(r, TOKEN_NUMBER, STEP_TOKEN_KEEP);
    break;
  case NUM_POINT:
  case NUM_SIGN:
    if (!is_digit(c))
      return unexpected(r, c);
    next = r->number == NUM_POINT ? NUM_FRACTION : NUM_EXPONENT;
    break;
  case NUM_E:
    if (c == '+' || c == '-')
      next = NUM_SIGN;
    else if (is_digit(c))
      next = NUM_EXPONENT;
    else
      return unexpected(r, c);
    break;
  case NUM_EXPONENT:
  default:
    if (!is_digit(c))
      return token(r, TOKEN_NUMBER, STEP_TOKEN_KEEP);
    next = NUM_EXPONENT;
    break;
  }
  if (r->len >= BUFFER)
    return fail_step(r, "number too long");
  r->text[r->len++] = c == 'E' ? 'e' : (char)c;
  r->number = next;
  return STEP_CONSUME;
}

static step_result literal_step(reader *r, int32_t c) {
  if (c != r->literal[r->literal_at])
    return unexpected(r, c);
  if (r->literal[++r->literal_at] != '\0')
    return STEP_CONSUME;
  token_kind kind = r->literal[0] == 't'   ? TOKEN_TRUE
                    : r->literal[0] == 'f' ? TOKEN_FALSE
                                           : TOKEN_NULL;
  return token(r, kind, STEP_TOKEN);
}

static step_result value_step(reader *r, int32_t c) {
  r->len = 0;
  switch (c) {
  case '[':
    return token(r, TOKEN_ARRAY_START, STEP_TOKEN);
  case '{':
    return token(r, TOKEN_OBJECT_START, STEP_TOKEN);
  case '"':
    r->lex = LEX_STRING;
    r->key = false;
    return STEP_CONSUME;
  case 't':
  case 'f':
  case 'n':
    r->lex = LEX_LITERAL;
    r->literal = c == 't' ? "true" : c == 'f' ? "false" : "null";
    r->literal_at = 1;
    return STEP_CONSUME;
  default:
    if (c != '-' && !is_digit(c))
      return unexpected(r, c);
    r->lex = LEX_NUMBER;
    r->text[r->len++] = (char)c;
    r->number = c == '-' ? NUM_MINUS : c == '0' ? NUM_ZERO : NUM_INTEGER;
    return STEP_CONSUME;
  }
}

/* Reads the character c, -1 for the end of the input. */
static step_result step(reader *r, int32_t c) {
  switch (r->lex) {
  case LEX_STRING:
    return string_step(r, c);
  case LEX_ESCAPE:
    return escape_step(r, c);
  case LEX_UNICODE:
    return unicode_step(r, c);
  case LEX_LOW_BACKSLASH:
  case LEX_LOW_U:
    if (c != (r->lex == LEX_LOW_BACKSLASH ? '\\' : 'u'))
      return fail_step(r, "unpaired surrogate");
    r->lex = r->lex == LEX_LOW_BACKSLASH ? LEX_LOW_U : LEX_UNICODE;
    r->unicode = 0;
    r->digits = 0;
    return STEP_CONSUME;
  case LEX_NUMBER:
    return number_step(r, c);
  case LEX_LITERAL:
    return literal_step(r, c);
  case LEX_NONE:
  default:
    break;
  }
  if (is_space(c))
    return STEP_CONSUME;
  if (c < 0 && r->expect == EXPECT_VALUE && r->depth == 0)
    return token(r, TOKEN_EOF, STEP_TOKEN_KEEP);
  switch (r->expect) {
  case EXPECT_COLON:
    if (c != ':')
      return unexpected(r, c);
    r->expect = EXPECT_VALUE;
    return STEP_CONSUME;
  case EXPECT_COMMA:
    if (c == ',') {
      r->expect = r->in_object ? EXPECT_KEY : EXPECT_VALUE;
      return STEP_CONSUME;
    }
    if (c == (r->in_object ? '}' : ']'))
      return token(r, r->in_object ? TOKEN_OBJECT_END : TOKEN_ARRAY_END,
                   STEP_TOKEN);
    return unexpected(r, c);
  case EXPECT_FIRST_KEY:
  case EXPECT_KEY:
    if (c == '}' && r->expect == EXPECT_FIRST_KEY)
      return token(r, TOKEN_OBJECT_END, STEP_TOKEN);
    if (c != '"')
      return unexpected(r, c);
    r->lex = LEX_STRING;
    r->key = true;
    r->len = 0;
    return STEP_CONSUME;
  case EXPECT_FIRST_VALUE:
    if (c == ']')
      return token(r, TOKEN_ARRAY_END, STEP_TOKEN);
    return value_step(r, c);
  case EXPECT_VALUE:
  case EXPECT_DONE:
  default:
    return value_step(r, c);
  }
}

static bool in_string(const reader *r) {
  return r->lex >= LEX_STRING && r->lex <= LEX_LOW_U;
}

/* Makes the gathered bytes a piece of the string read; false if it failed. */
static bool add_piece(scheme_context *cx, scheme_handle rd, reader *r) {
  size_t mark = api->mark(cx);
  scheme_handle piece = api->make_string(cx, r->text, r->len);
  scheme_handle pieces =
      piece != 0 ? api->slot_ref(cx, rd, &READER, SLOT_PIECES) : 0;
  scheme_handle list = pieces != 0 ? api->cons(cx, piece, pieces) : 0;
  bool ok = list != 0 && api->slot_set(cx, rd, &READER, SLOT_PIECES, list);
  api->release(cx, mark);
  r->len = 0;
  return ok;
}

/* The value of the token read, or 0 if that failed. */
static scheme_handle token_value(scheme_context *cx, scheme_handle rd,
                                 reader *r) {
  static const char *const NAMES[] = {"array-start", "array-end",
                                      "object-start", "object-end"};
  switch (r->token) {
  case TOKEN_ARRAY_START:
  case TOKEN_ARRAY_END:
  case TOKEN_OBJECT_START:
  case TOKEN_OBJECT_END:
    return api->intern(cx, NAMES[r->token], strlen(NAMES[r->token]));
  case TOKEN_STRING: {
    scheme_handle pieces = api->slot_ref(cx, rd, &READER, SLOT_PIECES);
    if (pieces == 0 || api->kind(cx, pieces) == SCHEME_VALUE_NULL)
      return api->make_string(cx, r->text, r->len);
    /* The pieces, which the Scheme code joins. */
    scheme_handle empty = api->constant(cx, SCHEME_CONSTANT_NULL);
    if (empty == 0 || !add_piece(cx, rd, r))
      return 0;
    pieces = api->slot_ref(cx, rd, &READER, SLOT_PIECES);
    if (pieces == 0 || !api->slot_set(cx, rd, &READER, SLOT_PIECES, empty))
      return 0;
    return pieces;
  }
  case TOKEN_NUMBER:
    return api->parse_number(cx, r->text, r->len, 10);
  case TOKEN_TRUE:
  case TOKEN_FALSE:
    return api->constant(cx, r->token == TOKEN_TRUE ? SCHEME_CONSTANT_TRUE
                                                    : SCHEME_CONSTANT_FALSE);
  case TOKEN_NULL:
    return api->intern(cx, "null", 4);
  case TOKEN_EOF:
  default:
    return api->constant(cx, SCHEME_CONSTANT_EOF);
  }
}

/* Opens or closes a structure as the token says; false if that failed. */
static bool track(scheme_context *cx, scheme_handle rd, reader *r) {
  bool start = r->token == TOKEN_ARRAY_START || r->token == TOKEN_OBJECT_START;
  bool end = r->token == TOKEN_ARRAY_END || r->token == TOKEN_OBJECT_END;
  size_t mark = api->mark(cx);
  scheme_handle stack = api->slot_ref(cx, rd, &READER, SLOT_STACK);
  bool ok = stack != 0;
  if (ok && start) {
    bool object = r->token == TOKEN_OBJECT_START;
    scheme_handle flag = api->constant(cx, object ? SCHEME_CONSTANT_TRUE
                                                  : SCHEME_CONSTANT_FALSE);
    scheme_handle pushed = flag != 0 ? api->cons(cx, flag, stack) : 0;
    ok = pushed != 0 && api->slot_set(cx, rd, &READER, SLOT_STACK, pushed);
    r->depth++;
    r->in_object = object;
    r->expect = object ? EXPECT_FIRST_KEY : EXPECT_FIRST_VALUE;
  } else if (ok && end) {
    scheme_handle rest = api->cdr(cx, stack);
    ok = rest != 0 && api->slot_set(cx, rd, &READER, SLOT_STACK, rest);
    r->depth--;
    if (ok && r->depth > 0) {
      scheme_handle top = api->car(cx, rest);
      ok = top != 0;
      r->in_object = ok && api->is_true(cx, top);
    }
  }
  api->release(cx, mark);
  if (!start && !(r->token == TOKEN_STRING && r->key))
    r->expect =
        r->token == TOKEN_EOF || r->depth == 0 ? EXPECT_DONE : EXPECT_COMMA;
  else if (!start)
    r->expect = EXPECT_COLON;
  return ok;
}

static bool limit_of(scheme_context *cx, scheme_handle h, uint64_t *out) {
  int64_t n;
  *out = UINT64_MAX;
  if (!api->is_true(cx, h))
    return true;
  if (api->kind(cx, h) != SCHEME_VALUE_EXACT_INTEGER)
    return false;
  if (!api->integer_value(cx, h, &n))
    return true; /* larger than anything that can be counted */
  if (n < 0)
    return false;
  *out = (uint64_t)n;
  return true;
}

/* (%json-reader source depth-limit character-limit) */
static scheme_native_result make_reader(scheme_context *cx, size_t argc,
                                        void *data) {
  (void)argc;
  (void)data;
  scheme_value_kind kind = api->kind(cx, 1);
  if (kind != SCHEME_VALUE_PORT && kind != SCHEME_VALUE_PROCEDURE)
    return api->fail_argument(cx, 1);
  uint64_t depth, count;
  if (!limit_of(cx, 2, &depth))
    return api->fail_argument(cx, 2);
  if (!limit_of(cx, 3, &count))
    return api->fail_argument(cx, 3);
  scheme_handle rd = api->make_object(cx, &READER, SLOTS, sizeof(reader));
  scheme_handle empty = api->constant(cx, SCHEME_CONSTANT_NULL);
  if (rd == 0 || empty == 0 ||
      !api->slot_set(cx, rd, &READER, SLOT_SOURCE, 1) ||
      !api->slot_set(cx, rd, &READER, SLOT_STACK, empty) ||
      !api->slot_set(cx, rd, &READER, SLOT_PIECES, empty))
    return SCHEME_NATIVE_STOP;
  reader *r = api->object_native(cx, rd, &READER);
  r->expect = EXPECT_VALUE;
  r->generator = kind == SCHEME_VALUE_PROCEDURE;
  r->depth_limit = depth;
  r->count_limit = count;
  return api->give(cx, rd);
}

static reader *reader_of(scheme_context *cx, scheme_handle h) {
  return api->object_native(cx, h, &READER);
}

/*
 * (%json-next reader): the next token, the pieces of a long string, or the
 * reader itself when it needs a character from its generator.
 */
static scheme_native_result next_token(scheme_context *cx, size_t argc,
                                       void *data) {
  (void)argc;
  (void)data;
  reader *r = reader_of(cx, 1);
  if (r == NULL)
    return api->fail_argument(cx, 1);
  if (r->failed)
    return json_fail(cx, "json: the text failed before", 0, NULL);
  if (r->expect == EXPECT_DONE && r->lex == LEX_NONE)
    return api->give(cx, api->constant(cx, SCHEME_CONSTANT_EOF));
  scheme_handle port = api->slot_ref(cx, 1, &READER, SLOT_SOURCE);
  if (port == 0)
    return SCHEME_NATIVE_STOP;
  for (;;) {
    if (in_string(r) && r->len > BUFFER - 8 && !add_piece(cx, 1, r))
      return SCHEME_NATIVE_STOP;
    int32_t c;
    if (r->generator) {
      if (!r->pending)
        return api->give(cx, 1);
      c = r->next;
    } else {
      uint32_t got;
      scheme_read_status s = api->peek_char(cx, port, &got);
      if (s == SCHEME_READ_FAILED)
        return api->fail(cx, "json: cannot read from the port", 1, &port);
      c = s == SCHEME_READ_EOF ? -1 : (int32_t)got;
    }
    step_result result = step(r, c);
    if (result == STEP_ERROR) {
      r->failed = true;
      char message[96];
      snprintf(message, sizeof(message), "json: %s at character %llu", r->error,
               (unsigned long long)r->count + 1);
      return json_fail(cx, message, 0, NULL);
    }
    if (result != STEP_TOKEN_KEEP && c >= 0) {
      uint32_t ignored;
      if (r->generator)
        r->pending = false;
      else if (api->read_char(cx, port, &ignored) != SCHEME_READ_CHAR)
        return api->fail(cx, "json: cannot read from the port", 1, &port);
      if (!api->work(cx, 1))
        return SCHEME_NATIVE_STOP;
      if (++r->count > r->count_limit) {
        r->failed = true;
        return json_fail(cx, "json: too many characters", 0, NULL);
      }
    }
    if (result == STEP_CONSUME)
      continue;
    if (r->token == TOKEN_ARRAY_START || r->token == TOKEN_OBJECT_START) {
      if (r->depth >= r->depth_limit) {
        r->failed = true;
        return json_fail(cx, "json: nested too deeply", 0, NULL);
      }
    }
    scheme_handle value = token_value(cx, 1, r);
    if (value == 0 || !track(cx, 1, r))
      return SCHEME_NATIVE_STOP;
    return api->give(cx, value);
  }
}

/* (%json-supply reader char-or-eof) gives the reader its next character. */
static scheme_native_result supply(scheme_context *cx, size_t argc,
                                   void *data) {
  (void)argc;
  (void)data;
  reader *r = reader_of(cx, 1);
  if (r == NULL || !r->generator)
    return api->fail_argument(cx, 1);
  uint32_t c;
  if (api->kind(cx, 2) == SCHEME_VALUE_EOF)
    r->next = -1;
  else if (api->char_value(cx, 2, &c))
    r->next = (int32_t)c;
  else
    return json_fail(cx, "json: the generator gave no character", 1,
                     (scheme_handle[]){2});
  r->pending = true;
  return SCHEME_NATIVE_RETURN;
}

/* (%json-reset reader) lets the reader read another text. */
static scheme_native_result reset(scheme_context *cx, size_t argc, void *data) {
  (void)argc;
  (void)data;
  reader *r = reader_of(cx, 1);
  scheme_handle empty = api->constant(cx, SCHEME_CONSTANT_NULL);
  if (r == NULL)
    return api->fail_argument(cx, 1);
  if (empty == 0 || !api->slot_set(cx, 1, &READER, SLOT_STACK, empty) ||
      !api->slot_set(cx, 1, &READER, SLOT_PIECES, empty))
    return SCHEME_NATIVE_STOP;
  r->expect = EXPECT_VALUE;
  r->lex = LEX_NONE;
  r->in_object = false;
  r->failed = false;
  r->high = 0;
  r->depth = 0;
  r->count = 0;
  r->len = 0;
  return SCHEME_NATIVE_RETURN;
}

/* (json-error? obj) */
static scheme_native_result is_json_error(scheme_context *cx, size_t argc,
                                          void *data) {
  (void)argc;
  (void)data;
  scheme_handle kind = api->error_kind(cx, 1);
  scheme_handle ours = api->module_state(cx);
  bool yes = kind != 0 && ours != 0 && api->eq(cx, kind, ours);
  return api->give(cx, api->constant(cx, yes ? SCHEME_CONSTANT_TRUE
                                             : SCHEME_CONSTANT_FALSE));
}

/* (%json-fail message irritant ...) raises an error of JSON. */
static scheme_native_result fail(scheme_context *cx, size_t argc, void *data) {
  (void)data;
  size_t len;
  const char *message = api->string_text(cx, 1, &len);
  if (message == NULL)
    return api->fail_argument(cx, 1);
  scheme_handle irritants[8];
  size_t count = argc - 1 < 8 ? argc - 1 : 8;
  for (size_t k = 0; k < count; k++)
    irritants[k] = (scheme_handle)(k + 2);
  return json_fail(cx, message, count, irritants);
}

/* (%json-write-string string port) writes the string as JSON. */
static scheme_native_result write_string(scheme_context *cx, size_t argc,
                                         void *data) {
  (void)argc;
  (void)data;
  size_t len;
  const char *text = api->string_text(cx, 1, &len);
  if (text == NULL)
    return api->fail_argument(cx, 1);
  char out[512];
  size_t n = 0;
  out[n++] = '"';
  for (size_t k = 0; k <= len; k++) {
    /* Written at the start of a character, with room left for one. */
    if (k == len ||
        (n > sizeof(out) - 16 && ((unsigned char)text[k] & 0xc0) != 0x80)) {
      if (k == len)
        out[n++] = '"';
      if (!api->write_text(cx, 2, out, n))
        return api->fail_argument(cx, 2);
      if (!api->work(cx, n))
        return SCHEME_NATIVE_STOP;
      n = 0;
      if (k == len)
        break;
    }
    unsigned char c = (unsigned char)text[k];
    const char *escape = c == '"'    ? "\\\""
                         : c == '\\' ? "\\\\"
                         : c == '\b' ? "\\b"
                         : c == '\f' ? "\\f"
                         : c == '\n' ? "\\n"
                         : c == '\r' ? "\\r"
                         : c == '\t' ? "\\t"
                                     : NULL;
    if (escape != NULL) {
      memcpy(out + n, escape, 2);
      n += 2;
    } else if (c < 0x20) {
      n += (size_t)snprintf(out + n, 7, "\\u%04x", c);
    } else {
      out[n++] = (char)c;
    }
  }
  return SCHEME_NATIVE_RETURN;
}

static const struct {
  const char *name;
  size_t min_args, max_args;
  scheme_native_fn *fn;
} NATIVES[] = {
    {"%json-reader", 3, 3, make_reader},
    {"%json-next", 1, 1, next_token},
    {"%json-supply", 2, 2, supply},
    {"%json-reset", 1, 1, reset},
    {"%json-fail", 1, 9, fail},
    {"%json-write-string", 2, 2, write_string},
    {"json-error?", 1, 1, is_json_error},
};

static scheme_native_result init(scheme_context *cx,
                                 const scheme_module_api *table) {
  api = table;
  scheme_handle kind = api->make_object(cx, &KIND, 0, 0);
  if (kind == 0)
    return SCHEME_NATIVE_STOP;
  api->set_module_state(cx, kind);
  size_t mark = api->mark(cx);
  for (size_t k = 0; k < sizeof(NATIVES) / sizeof(*NATIVES); k++) {
    scheme_handle proc =
        api->make_procedure(cx, NATIVES[k].name, NATIVES[k].min_args,
                            NATIVES[k].max_args, NATIVES[k].fn, NULL, 0);
    if (proc == 0 || !api->define(cx, NATIVES[k].name, proc))
      return SCHEME_NATIVE_STOP;
    api->release(cx, mark);
  }
  if (!api->evaluate(cx, (const char *)srfi_180_source, srfi_180_source_size))
    return SCHEME_NATIVE_STOP;
  return SCHEME_NATIVE_RETURN;
}

static const scheme_module MODULE = {SCHEME_MODULE_MAJOR, SCHEME_MODULE_MINOR,
                                     "srfi-180", init};

const scheme_module *scheme_srfi_180(void) { return &MODULE; }

#ifdef SCHEME_MODULE_SHARED
const scheme_module *scheme_module_entry(void) { return &MODULE; }
#endif
