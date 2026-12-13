#ifndef LSSIM_CARTO_CARD_H
#define LSSIM_CARTO_CARD_H

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>

DIR *carto_opendir(const char *path);
int carto_stat(const char *path, struct stat *st);
int carto_open(const char *path, int flags);
ssize_t carto_read(int fd, void *out, size_t n);
int carto_close(int fd);

#define opendir carto_opendir
#define stat(p,s) carto_stat(p,s)
#define open(...) carto_open(__VA_ARGS__)
#define read carto_read
#define close carto_close

#endif
