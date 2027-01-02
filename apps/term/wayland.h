#ifndef TERM_WAYLAND_H
#define TERM_WAYLAND_H

#include <stddef.h>
#include <stdint.h>

struct wl_registry;
void term_global(struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
void term_devices(void);
void term_devices_close(void);
void term_bell(void);
void primary_set(char *text);
char *primary_get(size_t *length);
#endif
