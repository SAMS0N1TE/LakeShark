/* The common C calls the board does not offer, compiled into the app that uses
   them (lap_c.c): no API number needed, and nothing to include on the board, the
   standard headers have them all. The simulator's compiler has most of its own;
   this declares the five it lacks. docs/C_CALLS.md is the whole list. */
#ifndef LAP_C_H
#define LAP_C_H
#include <stddef.h>
#ifdef _WIN32
size_t strlcpy(char *out, const char *in, size_t cap);
size_t strlcat(char *out, const char *in, size_t cap);
char *strsep(char **at, const char *set);
char *strndup(const char *s, size_t n);
char *stpcpy(char *out, const char *in);
#endif
#endif
