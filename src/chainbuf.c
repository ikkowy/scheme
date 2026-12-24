#include "chainbuf.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define FIRST_BLOCK_SIZE ((size_t)1024)

/* Block k holds FIRST_BLOCK_SIZE << k bytes. 48 blocks hold about 2^58
 * bytes, more than any real address space, so a fixed table suffices. */
#define MAX_BLOCKS 48

struct chainbuf {
    uint8_t *blocks[MAX_BLOCKS];
    size_t block_count;
    size_t size;
};

static size_t block_size(size_t k)
{
    return FIRST_BLOCK_SIZE << k;
}

/* Offset at which block k starts: FIRST_BLOCK_SIZE * (2^k - 1). */
static size_t block_start(size_t k)
{
    return block_size(k) - FIRST_BLOCK_SIZE;
}

/* Index of the block containing offset; the inverse of block_start. */
static size_t block_of(size_t offset)
{
    size_t q = offset / FIRST_BLOCK_SIZE + 1;
    size_t k = 0;
    while (q >>= 1)
        k++;
    return k;
}

chainbuf *chainbuf_new(void)
{
    return calloc(1, sizeof(chainbuf));
}

void chainbuf_free(chainbuf *b)
{
    if (b == NULL)
        return;
    for (size_t k = 0; k < b->block_count; k++)
        free(b->blocks[k]);
    free(b);
}

bool chainbuf_append(chainbuf *b, const uint8_t *data, size_t len)
{
    size_t old_size = b->size;

    while (len > 0) {
        if (b->size == chainbuf_capacity(b)) {
            uint8_t *block = NULL;
            if (b->block_count < MAX_BLOCKS)
                block = malloc(block_size(b->block_count));
            if (block == NULL) {
                chainbuf_truncate(b, old_size);
                return false;
            }
            b->blocks[b->block_count++] = block;
        }

        size_t k = block_of(b->size);
        size_t used = b->size - block_start(k);
        size_t n = block_size(k) - used;
        if (n > len)
            n = len;

        memcpy(b->blocks[k] + used, data, n);
        b->size += n;
        data += n;
        len -= n;
    }
    return true;
}

bool chainbuf_append_byte(chainbuf *b, uint8_t byte)
{
    return chainbuf_append(b, &byte, 1);
}

size_t chainbuf_size(const chainbuf *b)
{
    return b->size;
}

size_t chainbuf_capacity(const chainbuf *b)
{
    return block_start(b->block_count);
}

void chainbuf_truncate(chainbuf *b, size_t size)
{
    assert(size <= b->size);
    b->size = size;

    size_t keep = block_of(size) + 2;
    while (b->block_count > keep)
        free(b->blocks[--b->block_count]);
}

void chainbuf_read(const chainbuf *b, size_t offset, size_t len,
                   uint8_t *dst)
{
    assert(offset <= b->size && len <= b->size - offset);

    while (len > 0) {
        size_t k = block_of(offset);
        size_t pos = offset - block_start(k);
        size_t n = block_size(k) - pos;
        if (n > len)
            n = len;

        memcpy(dst, b->blocks[k] + pos, n);
        dst += n;
        offset += n;
        len -= n;
    }
}
