#ifndef XENO_WASM_STRING_SHIM_H
#define XENO_WASM_STRING_SHIM_H

#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);

#endif /* XENO_WASM_STRING_SHIM_H */
