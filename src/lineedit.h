/*
 * Line editing facade.
 *
 * Hides the underlying line editing library behind a small, stable
 * interface. Lines are UTF-8; the caller must have set the LC_CTYPE locale
 * to a UTF-8 locale with setlocale().
 *
 * Editing, prompts and history apply only when standard input is a
 * terminal. Otherwise lines are passed through byte for byte.
 */

#ifndef SCHEME_LINEEDIT_H
#define SCHEME_LINEEDIT_H

#include <stddef.h>

/**
 * Reads a line from standard input.
 *
 * Interactive input may lose bytes that are not valid UTF-8.
 *
 * @param prompt  Shown before the line on a terminal.
 * @param len     Receives the length of the line in bytes; the line may
 *                contain NUL bytes.
 * @return The line without its trailing newline, to be released with
 *         free(), or NULL at end of input.
 */
char *lineedit_read(const char *prompt, size_t *len);

/** Adds a line to the history. */
void lineedit_add_history(const char *line);

#endif
