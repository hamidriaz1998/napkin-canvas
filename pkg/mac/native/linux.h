#ifndef NAPKIN_LINUX_H
#define NAPKIN_LINUX_H

#ifdef __linux__

#include <stdint.h>

// window -> gl
void *nkw_display(void);            // struct wl_display*, NULL without a window
void *nkw_surface(void);            // struct wl_surface*
void *nkw_symbol(const char *name); // from the dlopened libwayland-client
// gl -> window
int  nkg_attach(void);              // 1 when frames can be shown with GL on nkw_surface()
void nkg_resize(uint32_t w, uint32_t h);              // px
uint32_t nkg_drawable(uint32_t *w, uint32_t *h);      // texture number for the next frame, 0 for none
int  nkg_present(void);             // copies it to the surface and swaps, never blocks on vsync
void nkg_detach(void);              // before the surface goes

#endif

#endif
