/*
 * The module of JSON as SRFI 180 describes it, for hosts that link it
 * statically; its shared object json.so serves the command line.
 */
#ifndef SCHEME_JSON_H
#define SCHEME_JSON_H

struct scheme_module;

/** The module, which provides the library (srfi 180). */
const struct scheme_module *scheme_json(void);

#endif
