/* Implementation of the line editing facade using libedit. */

#define _POSIX_C_SOURCE 200809L

#include "lineedit.h"

/* <editline/readline.h> uses FILE without including <stdio.h> itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <editline/readline.h>

/* libedit drops invalid UTF-8, so non-interactive input bypasses it. */
static char *read_raw(size_t *len)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n < 0) {
        free(line);
        return NULL;
    }
    if (n > 0 && line[n - 1] == '\n')
        line[--n] = '\0';
    *len = (size_t)n;
    return line;
}

char *lineedit_read(const char *prompt, size_t *len)
{
    if (!isatty(STDIN_FILENO))
        return read_raw(len);

    char *line = readline(prompt);
    if (line != NULL)
        *len = strlen(line);
    return line;
}

void lineedit_add_history(const char *line)
{
    if (isatty(STDIN_FILENO))
        add_history(line);
}
