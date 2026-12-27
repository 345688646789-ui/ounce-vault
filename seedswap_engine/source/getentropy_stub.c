#include <stddef.h>
#include <errno.h>
int _getentropy_r(void *r, void *buf, size_t n){ (void)r;(void)buf;(void)n; errno=ENOSYS; return -1; }
