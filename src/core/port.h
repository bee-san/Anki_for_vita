/* Formatted output for the engine: newlib's on the Vita, libc's on the host. */
#ifndef AFV_PORT_H
#define AFV_PORT_H

#include <stdarg.h>
#include <stdio.h>

#define afv_snprintf snprintf
#define afv_vsnprintf vsnprintf

#endif
