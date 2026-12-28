/*
 * The module of hash tables as SRFI 125 and SRFI 69 describe them, and of
 * comparators as SRFI 128 does, for hosts that link it statically; its
 * shared object hash-tables.so serves the command line.
 */
#ifndef SCHEME_HASH_TABLES_H
#define SCHEME_HASH_TABLES_H

struct scheme_module;

/** The module, which provides (srfi 128), (srfi 125) and (srfi 69). */
const struct scheme_module *scheme_hash_tables(void);

#endif
