#ifndef PACKAGE_MANAGER_TEXT_H
#define PACKAGE_MANAGER_TEXT_H
#include <stddef.h>
#include <stdint.h>
/* Allocated Unicode scalar array; invalid UTF-8 is rejected. */
int pm_text_decode(const char *text, uint32_t **out, size_t *count);
/* Complete padded frame. Returns occupied cells (routing ignores padding). */
size_t pm_text_window(const unsigned char *cells, size_t count, size_t pan,
                      size_t width, unsigned char *frame);
#endif
