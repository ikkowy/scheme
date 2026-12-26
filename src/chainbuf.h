/*
 * Growable byte buffer made of a chain of blocks.
 *
 * Each block is twice the size of the previous one. Blocks are never moved,
 * so appending never copies existing data. The content is addressed as one
 * contiguous range of offsets; a range may span several blocks.
 *
 * Shrinking keeps the block holding the new end and one spare block after
 * it, and releases the rest. The spare block avoids repeated allocation when
 * the size moves back and forth across a block boundary.
 */

#ifndef SCHEME_CHAINBUF_H
#define SCHEME_CHAINBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct chainbuf chainbuf;

/** Creates an empty buffer. Returns NULL on allocation failure. */
chainbuf *chainbuf_new(void);

/** Releases the buffer and all its blocks. Accepts NULL. */
void chainbuf_free(chainbuf *b);

/**
 * Appends bytes to the end of the buffer.
 *
 * @return false on allocation failure, in which case the content is
 *         unchanged.
 */
bool chainbuf_append(chainbuf *b, const uint8_t *data, size_t len);

/** Appends a single byte. Returns false on allocation failure. */
bool chainbuf_append_byte(chainbuf *b, uint8_t byte);

/** Returns the number of bytes stored. */
size_t chainbuf_size(const chainbuf *b);

/** Returns the number of bytes the allocated blocks can hold. */
size_t chainbuf_capacity(const chainbuf *b);

/** The bytes the buffer occupies, including its own structure. */
size_t chainbuf_memory_size(const chainbuf *b);

/**
 * Discards all content after the first @p size bytes.
 *
 * @p size must not exceed chainbuf_size(). Offsets at or beyond @p size
 * become invalid.
 */
void chainbuf_truncate(chainbuf *b, size_t size);

/**
 * Copies a range of the buffer's content.
 *
 * @param b       Buffer to read from.
 * @param offset  Start of the range.
 * @param len     Number of bytes; @p offset + @p len must not exceed
 *                chainbuf_size().
 * @param dst     Receives @p len bytes.
 */
void chainbuf_read(const chainbuf *b, size_t offset, size_t len, uint8_t *dst);

#endif
