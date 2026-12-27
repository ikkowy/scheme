/*
 * Ports: sources of input and sinks of output, either textual or binary.
 *
 * Textual ports carry UTF-8. Reading decodes it and turns each invalid byte
 * into U+FFFD. Ports buffer their data; output reaches its destination when
 * the buffer fills, on scheme_flush_output_port() and on closing; output
 * that fails to be written is dropped.
 *
 * A port that is collected without being closed is closed then, but its
 * output may be lost if flushing fails.
 */

#ifndef SCHEME_PORT_H
#define SCHEME_PORT_H

#include "gc.h"
#include "lexer.h"

#include <stdio.h>

enum { SCHEME_PORT_INPUT = 1, SCHEME_PORT_OUTPUT = 2, SCHEME_PORT_BINARY = 4 };

/**
 * Callbacks that connect a port to a source or sink of bytes. They must not
 * use the heap, since they may run during a collection.
 */
typedef struct {
  /**
   * Reads at least one and at most cap bytes into buf and sets *count, or
   * sets it to zero at the end of input. Needed for input ports.
   *
   * @return false if reading failed.
   */
  bool (*read)(void *state, uint8_t *buf, size_t cap, size_t *count);

  /**
   * Writes all len bytes. Needed for output ports.
   *
   * @return false if writing failed.
   */
  bool (*write)(void *state, const uint8_t *buf, size_t len);

  /** Whether reading would not block. May be NULL. */
  bool (*is_ready)(void *state);

  /** Releases the state when the port is closed. May be NULL. */
  void (*close)(void *state);
} scheme_port_ops;

typedef struct {
  scheme__object header;
  uint8_t flags;
  bool open;
  const scheme_port_ops *ops;
  void *state;
  /* Unread input from pos to len, or output collected so far. */
  uint8_t *buffer;
  size_t pos;
  size_t len;
  size_t cap;
  /* Created on the first read of a datum; lexer_size of it is counted. */
  scheme_lexer *lexer;
  size_t lexer_size;
  /* Bytes after pos fed to the lexer, and the size of the next chunk. */
  size_t fed;
  size_t chunk;
  /* Where the next character of textual input is. */
  scheme_lexer_position position;
  bool after_cr;
  bool at_start;
} scheme__port;

static inline bool scheme_is_port(scheme_value v) {
  return scheme__is_object(v) && scheme__object_of(v)->type == SCHEME_TYPE_PORT;
}

static inline const scheme__port *scheme__port_of(scheme_value v) {
  assert(scheme_is_port(v));
  return (const scheme__port *)scheme__object_of(v);
}

static inline bool scheme_is_input_port(scheme_value v) {
  return scheme_is_port(v) &&
         (scheme__port_of(v)->flags & SCHEME_PORT_INPUT) != 0;
}

static inline bool scheme_is_output_port(scheme_value v) {
  return scheme_is_port(v) &&
         (scheme__port_of(v)->flags & SCHEME_PORT_OUTPUT) != 0;
}

static inline bool scheme_is_binary_port(scheme_value v) {
  return scheme_is_port(v) &&
         (scheme__port_of(v)->flags & SCHEME_PORT_BINARY) != 0;
}

static inline bool scheme_is_textual_port(scheme_value v) {
  return scheme_is_port(v) && !scheme_is_binary_port(v);
}

static inline bool scheme_is_input_port_open(scheme_value v) {
  return scheme_is_input_port(v) && scheme__port_of(v)->open;
}

static inline bool scheme_is_output_port_open(scheme_value v) {
  return scheme_is_output_port(v) && scheme__port_of(v)->open;
}

/**
 * Makes a port over ops and state. flags must name exactly one of
 * SCHEME_PORT_INPUT and SCHEME_PORT_OUTPUT. If making the port fails, the
 * state is released with ops->close.
 */
scheme_status scheme_make_port(scheme_gc *gc, const scheme_port_ops *ops,
                               void *state, unsigned flags, scheme_value *out);

/**
 * Makes a port over file. If close_file is set, closing the port closes
 * the file, and failing to make the port closes it, too.
 */
scheme_status scheme_make_file_port(scheme_gc *gc, FILE *file, unsigned flags,
                                    bool close_file, scheme_value *out);

/**
 * Opens the file at path for input or output; output replaces an existing
 * file. A file that cannot be opened yields SCHEME_ERROR_FILE.
 */
scheme_status scheme_open_file(scheme_gc *gc, const char *path, unsigned flags,
                               scheme_value *out);

/** A textual input port over a copy of the UTF-8 text. */
scheme_status scheme_open_input_utf8(scheme_gc *gc, const uint8_t *s,
                                     size_t len, scheme_value *out);

/** A textual input port over a copy of string. */
scheme_status scheme_open_input_string(scheme_gc *gc, scheme_value string,
                                       scheme_value *out);

/** A binary input port over a copy of bytevector. */
scheme_status scheme_open_input_bytevector(scheme_gc *gc,
                                           scheme_value bytevector,
                                           scheme_value *out);

/** A textual output port that collects its output. */
scheme_status scheme_open_output_string(scheme_gc *gc, scheme_value *out);

/** A binary output port that collects its output. */
scheme_status scheme_open_output_bytevector(scheme_gc *gc, scheme_value *out);

/** The output collected so far by a port from scheme_open_output_string. */
scheme_status scheme_get_output_string(scheme_gc *gc, scheme_value port,
                                       scheme_value *out);

/** The output collected so far by scheme_open_output_bytevector. */
scheme_status scheme_get_output_bytevector(scheme_gc *gc, scheme_value port,
                                           scheme_value *out);

/** Closes a port; closing it again has no effect. Flushes output first. */
scheme_status scheme_close_port(scheme_gc *gc, scheme_value port);

/** The next character, or the end-of-file object. */
scheme_status scheme_read_char(scheme_gc *gc, scheme_value port,
                               scheme_value *out);

/** Like scheme_read_char, but leaves the character in the port. */
scheme_status scheme_peek_char(scheme_gc *gc, scheme_value port,
                               scheme_value *out);

/**
 * The characters up to the next end of line, which is consumed but not
 * included, or the end-of-file object.
 */
scheme_status scheme_read_line(scheme_gc *gc, scheme_value port,
                               scheme_value *out);

/** Up to k characters as a string, or the end-of-file object. */
scheme_status scheme_read_string(scheme_gc *gc, scheme_value port, size_t k,
                                 scheme_value *out);

/** Whether a character can be read without blocking. */
scheme_status scheme_char_ready(scheme_gc *gc, scheme_value port, bool *out);

/** The next byte as a fixnum, or the end-of-file object. */
scheme_status scheme_read_u8(scheme_gc *gc, scheme_value port,
                             scheme_value *out);

scheme_status scheme_peek_u8(scheme_gc *gc, scheme_value port,
                             scheme_value *out);

scheme_status scheme_u8_ready(scheme_gc *gc, scheme_value port, bool *out);

/** Up to k bytes as a bytevector, or the end-of-file object. */
scheme_status scheme_read_bytevector(scheme_gc *gc, scheme_value port, size_t k,
                                     scheme_value *out);

/**
 * Reads bytes into bytevector from index start up to end and returns their
 * number, or the end-of-file object.
 */
scheme_status scheme_read_bytevector_into(scheme_gc *gc, scheme_value port,
                                          scheme_value bytevector, size_t start,
                                          size_t end, scheme_value *out);

scheme_status scheme_write_char(scheme_gc *gc, scheme_value port,
                                unicode_codepoint c);

/** Writes the characters of string from index start up to end. */
scheme_status scheme_write_string(scheme_gc *gc, scheme_value port,
                                  scheme_value string, size_t start,
                                  size_t end);

/**
 * Writes len bytes of valid UTF-8 to a textual port. Like the other
 * writing functions, it may collect, so s must not point into the heap.
 */
scheme_status scheme_write_utf8(scheme_gc *gc, scheme_value port,
                                const uint8_t *s, size_t len);

scheme_status scheme_write_u8(scheme_gc *gc, scheme_value port, uint8_t byte);

/** Writes the bytes of bytevector from index start up to end. */
scheme_status scheme_write_bytevector(scheme_gc *gc, scheme_value port,
                                      scheme_value bytevector, size_t start,
                                      size_t end);

scheme_status scheme_newline(scheme_gc *gc, scheme_value port);

scheme_status scheme_flush_output_port(scheme_gc *gc, scheme_value port);

/*
 * Reading data through the lexer. The reader calls scheme__port_begin_read,
 * then scheme__port_next_token for each token, then scheme__port_end_read,
 * which consumes exactly the input the returned tokens cover.
 */

scheme_status scheme__port_begin_read(scheme_gc *gc, scheme_value port,
                                      scheme_lexer **lexer);

scheme_status scheme__port_next_token(scheme_gc *gc, scheme_value port,
                                      scheme_token *tok);

void scheme__port_end_read(scheme_value port);

/** Makes the reader fold case on an input port, as #!fold-case does. */
scheme_status scheme__port_fold_case(scheme_gc *gc, scheme_value port);

/**
 * Makes room for n more bytes of output, without collecting, in an output
 * port held in memory; other ports pass their output on and need none.
 * Returns false if memory ran out.
 */
bool scheme__port_try_reserve(scheme_gc *gc, scheme_value port, size_t n);

/** Whether output to the port stays in memory, which grows it. */
bool scheme__port_in_memory(scheme_value port);

/** Closes the port without flushing; for the collector. */
void scheme__port_finalize(scheme__port *port);

#endif
