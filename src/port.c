#include "port.h"

#include "bytevector.h"
#include "str.h"

#include <stdlib.h>
#include <string.h>

#define BUFFER_SIZE 4096

static const uint8_t BOM[] = {0xEF, 0xBB, 0xBF};

static scheme__port *port_of(scheme_value v) {
  return (scheme__port *)scheme__object_of(v);
}

static scheme_status status_of(bool ok) {
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Checks that v is an open port of the given direction and kind. */
static scheme_status check(scheme_value v, unsigned direction, bool binary) {
  if (!scheme_is_port(v))
    return SCHEME_ERROR_WRONG_TYPE;
  const scheme__port *p = scheme__port_of(v);
  if ((p->flags & direction) == 0 ||
      ((p->flags & SCHEME_PORT_BINARY) != 0) != binary)
    return SCHEME_ERROR_WRONG_TYPE;
  return p->open ? SCHEME_OK : SCHEME_ERROR_CLOSED_PORT;
}

/*
 * Makes room for extra bytes after len, dropping consumed input first. With
 * may_collect set, it may collect garbage to stay within the memory limit,
 * which moves objects other than the port.
 */
static bool reserve(scheme_gc *gc, scheme__port *p, size_t extra,
                    bool may_collect) {
  if (p->cap - p->len >= extra)
    return true;
  if (p->pos > 0) {
    memmove(p->buffer, p->buffer + p->pos, p->len - p->pos);
    p->len -= p->pos;
    p->pos = 0;
    if (p->cap - p->len >= extra)
      return true;
  }
  size_t cap = p->cap != 0 ? p->cap : BUFFER_SIZE;
  while (cap - p->len < extra) {
    if (cap > SIZE_MAX / 2)
      return false;
    cap *= 2;
  }
  bool counted;
  if (may_collect) {
    /* The port does not move, but a collection frees it unless rooted. */
    scheme_value port = scheme__value_of(&p->header);
    SCHEME_GC_PROTECT(gc, port);
    counted = scheme__gc_charge(gc, cap - p->cap);
    SCHEME_GC_UNPROTECT(gc, port);
  } else {
    counted = scheme__gc_try_account(gc, cap - p->cap);
  }
  if (!counted)
    return false;
  uint8_t *buffer = realloc(p->buffer, cap);
  if (buffer == NULL) {
    scheme__gc_release(gc, NULL, cap - p->cap);
    return false;
  }
  p->buffer = buffer;
  p->cap = cap;
  return true;
}

/* Reads more input into the buffer; *eof is set at the end of input. */
static scheme_status fill(scheme_gc *gc, scheme__port *p, bool *eof) {
  *eof = false;
  if (p->ops == NULL) {
    *eof = true;
    return SCHEME_OK;
  }
  /* Readers may hold pointers into objects while they fill. */
  if (p->cap - p->len < BUFFER_SIZE / 4 && !reserve(gc, p, BUFFER_SIZE, false))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  size_t count = 0;
  if (!p->ops->read(p->state, p->buffer + p->len, p->cap - p->len, &count))
    return SCHEME_ERROR_IO;
  *eof = count == 0;
  p->len += count;
  return SCHEME_OK;
}

static scheme_status flush(scheme__port *p) {
  if (p->ops != NULL && p->len > 0) {
    /* Output that could not be written is dropped, not retried. */
    bool written = p->ops->write(p->state, p->buffer, p->len);
    p->len = 0;
    if (!written)
      return SCHEME_ERROR_IO;
  }
  return SCHEME_OK;
}

static scheme_status put_bytes(scheme_gc *gc, scheme__port *p,
                               const uint8_t *data, size_t n) {
  if (p->ops != NULL && n > p->cap - p->len) {
    scheme_status s = flush(p);
    if (s != SCHEME_OK)
      return s;
    if (n >= BUFFER_SIZE)
      return p->ops->write(p->state, data, n) ? SCHEME_OK : SCHEME_ERROR_IO;
  }
  if (!reserve(gc, p, n, true))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (n > 0)
    memcpy(p->buffer + p->len, data, n);
  p->len += n;
  return SCHEME_OK;
}

bool scheme__port_try_reserve(scheme_gc *gc, scheme_value port, size_t n) {
  scheme__port *p = port_of(port);
  return p->ops != NULL || reserve(gc, p, n, false);
}

bool scheme__port_in_memory(scheme_value port) {
  return port_of(port)->ops == NULL;
}

/* CR, LF and CR LF each end one line, as in the lexer. */
static void consume_char(scheme__port *p, unicode_codepoint cp, int size) {
  p->pos += (size_t)size;
  p->at_start = false;
  if (cp == '\n' && p->after_cr) {
    p->after_cr = false;
    return;
  }
  p->after_cr = cp == '\r';
  if (cp == '\n' || cp == '\r') {
    p->position.line++;
    p->position.column = 1;
  } else {
    p->position.column++;
  }
}

/* Decodes the next character; *size is zero at the end of input. */
static scheme_status next_char(scheme_gc *gc, scheme__port *p,
                               unicode_codepoint *cp, int *size) {
  for (;;) {
    size_t avail = p->len - p->pos;
    if (avail > 0) {
      int n = unicode_decode_utf8(p->buffer + p->pos, avail, cp);
      if (n > 0) {
        *size = n;
        return SCHEME_OK;
      }
      if (n == UNICODE_DECODE_INVALID) {
        *cp = 0xFFFD;
        *size = 1;
        return SCHEME_OK;
      }
    }
    bool eof;
    scheme_status s = fill(gc, p, &eof);
    if (s != SCHEME_OK)
      return s;
    if (eof) {
      /* A truncated sequence at the end is invalid. */
      *cp = 0xFFFD;
      *size = p->len > p->pos ? 1 : 0;
      return SCHEME_OK;
    }
  }
}

static scheme_status make_port(scheme_gc *gc, const scheme_port_ops *ops,
                               void *state, unsigned flags, scheme_value *out) {
  scheme__port *p =
      (scheme__port *)scheme_gc_allocate(gc, SCHEME_TYPE_PORT, sizeof(*p));
  if (p == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  p->flags = (uint8_t)flags;
  p->open = true;
  p->ops = ops;
  p->state = state;
  p->buffer = NULL;
  p->pos = p->len = p->cap = 0;
  p->lexer = NULL;
  p->lexer_size = 0;
  p->fed = 0;
  p->chunk = BUFFER_SIZE;
  p->position.line = 1;
  p->position.column = 1;
  p->after_cr = false;
  p->at_start = true;
  *out = scheme__value_of(&p->header);
  return SCHEME_OK;
}

scheme_status scheme_make_port(scheme_gc *gc, const scheme_port_ops *ops,
                               void *state, unsigned flags, scheme_value *out) {
  unsigned direction = flags & (SCHEME_PORT_INPUT | SCHEME_PORT_OUTPUT);
  assert(direction == SCHEME_PORT_INPUT || direction == SCHEME_PORT_OUTPUT);
  assert(direction == SCHEME_PORT_INPUT ? ops->read != NULL
                                        : ops->write != NULL);
  (void)direction;
  scheme_status s = make_port(gc, ops, state, flags, out);
  if (s != SCHEME_OK && ops->close != NULL)
    ops->close(state);
  return s;
}

typedef struct {
  FILE *file;
  bool close_file;
} file_state;

/* Stops at a newline so that interactive input is not held back. */
static bool file_read(void *state, uint8_t *buf, size_t cap, size_t *count) {
  FILE *f = ((file_state *)state)->file;
  size_t n = 0;
  int c = 0;
  while (n < cap && (c = getc(f)) != EOF) {
    buf[n++] = (uint8_t)c;
    if (c == '\n')
      break;
  }
  if (n == 0 && ferror(f))
    return false;
  /* A terminal can deliver more input after an end of file. */
  if (c == EOF)
    clearerr(f);
  *count = n;
  return true;
}

static bool file_write(void *state, const uint8_t *buf, size_t len) {
  FILE *f = ((file_state *)state)->file;
  return fwrite(buf, 1, len, f) == len && fflush(f) == 0;
}

static void file_close(void *state) {
  file_state *fs = state;
  if (fs->close_file)
    fclose(fs->file);
  free(fs);
}

static const scheme_port_ops FILE_OPS = {file_read, file_write, NULL,
                                         file_close};

scheme_status scheme_make_file_port(scheme_gc *gc, FILE *file, unsigned flags,
                                    bool close_file, scheme_value *out) {
  file_state *fs = malloc(sizeof(*fs));
  if (fs == NULL) {
    if (close_file)
      fclose(file);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  fs->file = file;
  fs->close_file = close_file;
  return scheme_make_port(gc, &FILE_OPS, fs, flags, out);
}

scheme_status scheme_open_file(scheme_gc *gc, const char *path, unsigned flags,
                               scheme_value *out) {
  FILE *f = fopen(path, flags & SCHEME_PORT_INPUT ? "rb" : "wb");
  if (f == NULL)
    return SCHEME_ERROR_FILE;
  return scheme_make_file_port(gc, f, flags, true, out);
}

/* An input port over a copy of len bytes, filled in by the caller. */
static scheme_status open_memory_input(scheme_gc *gc, size_t len,
                                       unsigned flags, scheme_value *out) {
  scheme_value port;
  scheme_status s = make_port(gc, NULL, NULL, SCHEME_PORT_INPUT | flags, &port);
  if (s != SCHEME_OK)
    return s;
  if (!reserve(gc, port_of(port), len, true))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  port_of(port)->len = len;
  *out = port;
  return SCHEME_OK;
}

scheme_status scheme_open_input_utf8(scheme_gc *gc, const uint8_t *s,
                                     size_t len, scheme_value *out) {
  scheme_value port;
  scheme_status st = open_memory_input(gc, len, 0, &port);
  if (st == SCHEME_OK) {
    if (len > 0)
      memcpy(port_of(port)->buffer, s, len);
    *out = port;
  }
  return st;
}

scheme_status scheme_open_input_string(scheme_gc *gc, scheme_value string,
                                       scheme_value *out) {
  if (!scheme_is_string(string))
    return SCHEME_ERROR_WRONG_TYPE;
  SCHEME_GC_PROTECT(gc, string);
  scheme_value port;
  scheme_status s =
      open_memory_input(gc, scheme_string_utf8_length(string), 0, &port);
  SCHEME_GC_UNPROTECT(gc, string);
  if (s == SCHEME_OK) {
    scheme_string_to_utf8(string, port_of(port)->buffer);
    *out = port;
  }
  return s;
}

scheme_status scheme_open_input_bytevector(scheme_gc *gc,
                                           scheme_value bytevector,
                                           scheme_value *out) {
  if (!scheme_is_bytevector(bytevector))
    return SCHEME_ERROR_WRONG_TYPE;
  SCHEME_GC_PROTECT(gc, bytevector);
  size_t len = scheme_bytevector_length(bytevector);
  scheme_value port;
  scheme_status s = open_memory_input(gc, len, SCHEME_PORT_BINARY, &port);
  SCHEME_GC_UNPROTECT(gc, bytevector);
  if (s == SCHEME_OK) {
    if (len > 0)
      memcpy(port_of(port)->buffer, scheme__bytevector_of(bytevector)->bytes,
             len);
    *out = port;
  }
  return s;
}

scheme_status scheme_open_output_string(scheme_gc *gc, scheme_value *out) {
  return make_port(gc, NULL, NULL, SCHEME_PORT_OUTPUT, out);
}

scheme_status scheme_open_output_bytevector(scheme_gc *gc, scheme_value *out) {
  return make_port(gc, NULL, NULL, SCHEME_PORT_OUTPUT | SCHEME_PORT_BINARY,
                   out);
}

/* Checks for an output port that collects its output. */
static bool is_collecting(scheme_value v, bool binary) {
  return scheme_is_output_port(v) && scheme__port_of(v)->ops == NULL &&
         scheme_is_binary_port(v) == binary;
}

scheme_status scheme_get_output_string(scheme_gc *gc, scheme_value port,
                                       scheme_value *out) {
  if (!is_collecting(port, false))
    return SCHEME_ERROR_WRONG_TYPE;
  SCHEME_GC_PROTECT(gc, port);
  const scheme__port *p = port_of(port);
  bool ok = scheme_make_string_utf8(gc, p->buffer, p->len, out);
  SCHEME_GC_UNPROTECT(gc, port);
  return status_of(ok);
}

scheme_status scheme_get_output_bytevector(scheme_gc *gc, scheme_value port,
                                           scheme_value *out) {
  if (!is_collecting(port, true))
    return SCHEME_ERROR_WRONG_TYPE;
  SCHEME_GC_PROTECT(gc, port);
  scheme_value bv;
  bool ok = scheme_make_bytevector(gc, port_of(port)->len, 0, &bv);
  SCHEME_GC_UNPROTECT(gc, port);
  if (!ok)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (port_of(port)->len > 0)
    memcpy(scheme__bytevector_of(bv)->bytes, port_of(port)->buffer,
           port_of(port)->len);
  *out = bv;
  return SCHEME_OK;
}

scheme_status scheme_close_port(scheme_gc *gc, scheme_value port) {
  (void)gc;
  if (!scheme_is_port(port))
    return SCHEME_ERROR_WRONG_TYPE;
  scheme__port *p = port_of(port);
  if (!p->open)
    return SCHEME_OK;
  scheme_status s = SCHEME_OK;
  if (p->flags & SCHEME_PORT_OUTPUT)
    s = flush(p);
  p->open = false;
  if (p->ops != NULL && p->ops->close != NULL)
    p->ops->close(p->state);
  p->state = NULL;
  return s;
}

void scheme__port_finalize(scheme__port *p) {
  if (p->open) {
    if (p->flags & SCHEME_PORT_OUTPUT)
      flush(p);
    if (p->ops != NULL && p->ops->close != NULL)
      p->ops->close(p->state);
    p->open = false;
  }
  scheme_lexer_free(p->lexer);
  free(p->buffer);
}

static scheme_status read_char(scheme_gc *gc, scheme_value port, bool peek,
                               scheme_value *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, false);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  unicode_codepoint cp;
  int size;
  s = next_char(gc, p, &cp, &size);
  if (s != SCHEME_OK)
    return s;
  if (size == 0) {
    *out = scheme_eof();
    return SCHEME_OK;
  }
  if (!peek)
    consume_char(p, cp, size);
  *out = scheme_make_char(cp);
  return SCHEME_OK;
}

scheme_status scheme_read_char(scheme_gc *gc, scheme_value port,
                               scheme_value *out) {
  return read_char(gc, port, false, out);
}

scheme_status scheme_peek_char(scheme_gc *gc, scheme_value port,
                               scheme_value *out) {
  return read_char(gc, port, true, out);
}

/* Bytes collected for a result, counted toward the heap meanwhile. */
typedef struct {
  scheme_gc *gc;
  uint8_t *data;
  size_t len;
  size_t cap;
} bytes;

static bool append_bytes(bytes *b, const uint8_t *data, size_t n) {
  if (b->cap - b->len < n) {
    size_t cap = b->cap != 0 ? b->cap : 64;
    while (cap - b->len < n) {
      if (cap > SIZE_MAX / 2)
        return false;
      cap *= 2;
    }
    if (!scheme__gc_charge(b->gc, cap - b->cap))
      return false;
    uint8_t *p = realloc(b->data, cap);
    if (p == NULL) {
      scheme__gc_release(b->gc, NULL, cap - b->cap);
      return false;
    }
    b->data = p;
    b->cap = cap;
  }
  memcpy(b->data + b->len, data, n);
  b->len += n;
  return true;
}

static void free_bytes(bytes *b) { scheme__gc_release(b->gc, b->data, b->cap); }

static bool append_codepoint(bytes *b, unicode_codepoint cp) {
  uint8_t buf[4];
  int n = unicode_encode_utf8(cp, buf);
  return append_bytes(b, buf, (size_t)n);
}

/*
 * Reads up to limit characters, or a line if line is set, and returns them
 * as a string, or the end-of-file object if there are none.
 */
static scheme_status read_text(scheme_gc *gc, scheme_value port, size_t limit,
                               bool line, scheme_value *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, false);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  /* Growing the text may collect, which frees ports nothing roots. */
  SCHEME_GC_PROTECT(gc, port);
  bytes text = {gc, NULL, 0, 0};
  bool any = false;
  for (size_t i = 0; s == SCHEME_OK && i < limit; i++) {
    unicode_codepoint cp;
    int size;
    s = next_char(gc, p, &cp, &size);
    if (s != SCHEME_OK || size == 0)
      break;
    consume_char(p, cp, size);
    any = true;
    if (line && cp == '\r') {
      s = next_char(gc, p, &cp, &size);
      if (s == SCHEME_OK && size > 0 && cp == '\n')
        consume_char(p, cp, size);
      break;
    }
    if (line && cp == '\n')
      break;
    if (!append_codepoint(&text, cp))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (s == SCHEME_OK) {
    if (any || limit == 0) {
      s = status_of(scheme_make_string_utf8(gc, text.data, text.len, out));
    } else {
      *out = scheme_eof();
    }
  }
  free_bytes(&text);
  SCHEME_GC_UNPROTECT(gc, port);
  return s;
}

scheme_status scheme_read_line(scheme_gc *gc, scheme_value port,
                               scheme_value *out) {
  return read_text(gc, port, SIZE_MAX, true, out);
}

scheme_status scheme_read_string(scheme_gc *gc, scheme_value port, size_t k,
                                 scheme_value *out) {
  return read_text(gc, port, k, false, out);
}

static scheme_status is_ready(scheme_value port, bool binary, bool *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, binary);
  if (s != SCHEME_OK)
    return s;
  const scheme__port *p = port_of(port);
  if (p->len > p->pos || p->ops == NULL)
    *out = true;
  else
    *out = p->ops->is_ready != NULL && p->ops->is_ready(p->state);
  return SCHEME_OK;
}

scheme_status scheme_char_ready(scheme_gc *gc, scheme_value port, bool *out) {
  (void)gc;
  return is_ready(port, false, out);
}

scheme_status scheme_u8_ready(scheme_gc *gc, scheme_value port, bool *out) {
  (void)gc;
  return is_ready(port, true, out);
}

/* Makes at least one byte available; *eof is set if there is none. */
static scheme_status next_byte(scheme_gc *gc, scheme__port *p, bool *eof) {
  *eof = false;
  while (p->pos == p->len) {
    scheme_status s = fill(gc, p, eof);
    if (s != SCHEME_OK || *eof)
      return s;
  }
  return SCHEME_OK;
}

static scheme_status read_u8(scheme_gc *gc, scheme_value port, bool peek,
                             scheme_value *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, true);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  bool eof;
  s = next_byte(gc, p, &eof);
  if (s != SCHEME_OK)
    return s;
  if (eof) {
    *out = scheme_eof();
    return SCHEME_OK;
  }
  *out = scheme_make_fixnum(p->buffer[p->pos]);
  if (!peek)
    p->pos++;
  return SCHEME_OK;
}

scheme_status scheme_read_u8(scheme_gc *gc, scheme_value port,
                             scheme_value *out) {
  return read_u8(gc, port, false, out);
}

scheme_status scheme_peek_u8(scheme_gc *gc, scheme_value port,
                             scheme_value *out) {
  return read_u8(gc, port, true, out);
}

/* Copies up to n bytes to dst, stopping only at the end of input. */
static scheme_status take_bytes(scheme_gc *gc, scheme__port *p, uint8_t *dst,
                                size_t n, size_t *taken) {
  *taken = 0;
  while (*taken < n) {
    bool eof;
    scheme_status s = next_byte(gc, p, &eof);
    if (s != SCHEME_OK)
      return s;
    if (eof)
      break;
    size_t chunk = p->len - p->pos;
    if (chunk > n - *taken)
      chunk = n - *taken;
    memcpy(dst + *taken, p->buffer + p->pos, chunk);
    p->pos += chunk;
    *taken += chunk;
  }
  return SCHEME_OK;
}

scheme_status scheme_read_bytevector(scheme_gc *gc, scheme_value port, size_t k,
                                     scheme_value *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, true);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  SCHEME_GC_PROTECT(gc, port);
  bytes data = {gc, NULL, 0, 0};
  while (s == SCHEME_OK && data.len < k) {
    bool eof;
    s = next_byte(gc, p, &eof);
    if (s != SCHEME_OK || eof)
      break;
    size_t chunk = p->len - p->pos;
    if (chunk > k - data.len)
      chunk = k - data.len;
    if (!append_bytes(&data, p->buffer + p->pos, chunk))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    else
      p->pos += chunk;
  }
  if (s == SCHEME_OK) {
    if (data.len == 0 && k > 0) {
      *out = scheme_eof();
    } else {
      scheme_value bv;
      if (scheme_make_bytevector(gc, data.len, 0, &bv)) {
        if (data.len > 0)
          memcpy(scheme__bytevector_of(bv)->bytes, data.data, data.len);
        *out = bv;
      } else {
        s = SCHEME_ERROR_OUT_OF_MEMORY;
      }
    }
  }
  free_bytes(&data);
  SCHEME_GC_UNPROTECT(gc, port);
  return s;
}

scheme_status scheme_read_bytevector_into(scheme_gc *gc, scheme_value port,
                                          scheme_value bytevector, size_t start,
                                          size_t end, scheme_value *out) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, true);
  if (s != SCHEME_OK)
    return s;
  if (!scheme_is_bytevector(bytevector))
    return SCHEME_ERROR_WRONG_TYPE;
  if (start > end || end > scheme_bytevector_length(bytevector))
    return SCHEME_ERROR_OUT_OF_RANGE;
  size_t taken;
  s = take_bytes(gc, port_of(port),
                 scheme__bytevector_of(bytevector)->bytes + start, end - start,
                 &taken);
  if (s != SCHEME_OK)
    return s;
  *out = taken == 0 && end > start ? scheme_eof()
                                   : scheme_make_fixnum((intptr_t)taken);
  return SCHEME_OK;
}

scheme_status scheme_write_char(scheme_gc *gc, scheme_value port,
                                unicode_codepoint c) {
  scheme_status s = check(port, SCHEME_PORT_OUTPUT, false);
  if (s != SCHEME_OK)
    return s;
  uint8_t buf[4];
  int n = unicode_encode_utf8(c, buf);
  assert(n > 0);
  return put_bytes(gc, port_of(port), buf, (size_t)n);
}

scheme_status scheme_write_string(scheme_gc *gc, scheme_value port,
                                  scheme_value string, size_t start,
                                  size_t end) {
  scheme_status s = check(port, SCHEME_PORT_OUTPUT, false);
  if (s != SCHEME_OK)
    return s;
  if (!scheme_is_string(string))
    return SCHEME_ERROR_WRONG_TYPE;
  if (start > end || end > scheme_string_length(string))
    return SCHEME_ERROR_OUT_OF_RANGE;
  /* Writing may collect, which moves the string. */
  SCHEME_GC_PROTECT(gc, string);
  uint8_t buf[256];
  size_t n = 0;
  for (size_t i = start; s == SCHEME_OK && i < end; i++) {
    if (sizeof(buf) - n < 4) {
      s = put_bytes(gc, port_of(port), buf, n);
      n = 0;
    }
    n += (size_t)unicode_encode_utf8(scheme_string_ref(string, i), buf + n);
  }
  if (s == SCHEME_OK)
    s = put_bytes(gc, port_of(port), buf, n);
  SCHEME_GC_UNPROTECT(gc, string);
  return s;
}

scheme_status scheme_write_utf8(scheme_gc *gc, scheme_value port,
                                const uint8_t *s, size_t len) {
  scheme_status st = check(port, SCHEME_PORT_OUTPUT, false);
  if (st != SCHEME_OK)
    return st;
  assert(unicode_is_valid_utf8(s, len));
  return put_bytes(gc, port_of(port), s, len);
}

scheme_status scheme_write_u8(scheme_gc *gc, scheme_value port, uint8_t byte) {
  scheme_status s = check(port, SCHEME_PORT_OUTPUT, true);
  if (s != SCHEME_OK)
    return s;
  return put_bytes(gc, port_of(port), &byte, 1);
}

scheme_status scheme_write_bytevector(scheme_gc *gc, scheme_value port,
                                      scheme_value bytevector, size_t start,
                                      size_t end) {
  scheme_status s = check(port, SCHEME_PORT_OUTPUT, true);
  if (s != SCHEME_OK)
    return s;
  if (!scheme_is_bytevector(bytevector))
    return SCHEME_ERROR_WRONG_TYPE;
  if (start > end || end > scheme_bytevector_length(bytevector))
    return SCHEME_ERROR_OUT_OF_RANGE;
  /* In pieces, since writing may collect, which moves the bytevector. */
  SCHEME_GC_PROTECT(gc, bytevector);
  uint8_t buf[256];
  for (size_t i = start; s == SCHEME_OK && i < end;) {
    size_t n = end - i < sizeof(buf) ? end - i : sizeof(buf);
    memcpy(buf, scheme__bytevector_of(bytevector)->bytes + i, n);
    s = put_bytes(gc, port_of(port), buf, n);
    i += n;
  }
  SCHEME_GC_UNPROTECT(gc, bytevector);
  return s;
}

scheme_status scheme_newline(scheme_gc *gc, scheme_value port) {
  return scheme_write_char(gc, port, '\n');
}

scheme_status scheme_flush_output_port(scheme_gc *gc, scheme_value port) {
  (void)gc;
  if (!scheme_is_output_port(port))
    return SCHEME_ERROR_WRONG_TYPE;
  if (!scheme__port_of(port)->open)
    return SCHEME_ERROR_CLOSED_PORT;
  return flush(port_of(port));
}

/*
 * Counts the change in the memory of the port's lexer, which is there
 * whether or not it stays within the limit.
 */
static bool count_lexer(scheme_gc *gc, scheme__port *p) {
  size_t size = scheme_lexer_memory_size(p->lexer);
  bool ok = true;
  if (size < p->lexer_size) {
    scheme__gc_release(gc, NULL, p->lexer_size - size);
  } else if (size > p->lexer_size) {
    ok = scheme__gc_try_account(gc, size - p->lexer_size);
    if (!ok)
      scheme__gc_account(gc, size - p->lexer_size);
  }
  p->lexer_size = size;
  return ok;
}

/* Makes the lexer of a port if it has none. */
static scheme_status ensure_lexer(scheme_gc *gc, scheme__port *p) {
  if (p->lexer != NULL)
    return SCHEME_OK;
  if ((p->lexer = scheme_lexer_new()) == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return count_lexer(gc, p) ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

scheme_status scheme__port_begin_read(scheme_gc *gc, scheme_value port,
                                      scheme_lexer **lexer) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, false);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  s = ensure_lexer(gc, p);
  if (s != SCHEME_OK)
    return s;
  scheme_lexer_restart(p->lexer, p->position, p->after_cr, p->at_start);
  p->fed = 0;
  p->chunk = BUFFER_SIZE;
  *lexer = p->lexer;
  return SCHEME_OK;
}

scheme_status scheme__port_fold_case(scheme_gc *gc, scheme_value port) {
  scheme_status s = check(port, SCHEME_PORT_INPUT, false);
  if (s != SCHEME_OK)
    return s;
  scheme__port *p = port_of(port);
  s = ensure_lexer(gc, p);
  if (s != SCHEME_OK)
    return s;
  scheme_lexer_set_fold_case(p->lexer, true);
  return SCHEME_OK;
}

scheme_status scheme__port_next_token(scheme_gc *gc, scheme_value port,
                                      scheme_token *tok) {
  scheme__port *p = port_of(port);
  for (;;) {
    *tok = scheme_lexer_next(p->lexer);
    if (!count_lexer(gc, p))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    if (tok->type != SCHEME_TOKEN_INCOMPLETE)
      return SCHEME_OK;
    if (p->len - p->pos == p->fed) {
      bool eof;
      scheme_status s = fill(gc, p, &eof);
      if (s != SCHEME_OK)
        return s;
      if (eof) {
        scheme_lexer_finish(p->lexer);
        continue;
      }
    }
    /* Growing chunks keep rescanning a long token linear overall. */
    size_t n = p->len - p->pos - p->fed;
    if (n > p->chunk)
      n = p->chunk;
    /* What the lexer took counts as fed, even if its memory does not fit. */
    bool fed = scheme_lexer_feed(p->lexer, p->buffer + p->pos + p->fed, n);
    if (fed)
      p->fed += n;
    if (!count_lexer(gc, p) || !fed)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    if (p->chunk <= SIZE_MAX / 2)
      p->chunk *= 2;
  }
}

void scheme__port_end_read(scheme_value port) {
  scheme__port *p = port_of(port);
  size_t pending;
  scheme_lexer_pending_input(p->lexer, &pending);
  assert(pending <= p->fed);
  size_t end = p->pos + (p->fed - pending);
  if (p->at_start && end - p->pos >= sizeof(BOM) &&
      memcmp(p->buffer + p->pos, BOM, sizeof(BOM)) == 0) {
    p->pos += sizeof(BOM);
    p->at_start = false;
  }
  while (p->pos < end) {
    unicode_codepoint cp;
    int n = unicode_decode_utf8(p->buffer + p->pos, end - p->pos, &cp);
    if (n <= 0) {
      cp = 0xFFFD;
      n = 1;
    }
    consume_char(p, cp, n);
  }
}
