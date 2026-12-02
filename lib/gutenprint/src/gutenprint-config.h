#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ENABLE_STATIC 1
#define HAVE_GCC_ATTRIBUTES 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_SETENV 1
#define HAVE_STDARG_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TIME_H 1
#define HAVE_UNISTD_H 1
#define STDC_HEADERS 1
#define GUTENPRINT_BASE_VERSION "5.3.4"
#define GUTENPRINT_RELEASE_VERSION "5.3.4"
#define VERSION "5.3.4"
#define PACKAGE_VERSION "5.3.4"
#define PACKAGE "gutenprint"
#define PACKAGE_NAME "Gutenprint L310"
#define PACKAGE_STRING "Gutenprint 5.3.4"
#define RELEASE_DATE "2022-06-24"
#define PKGXMLDATADIR "/littlefs/gp"
#define PKGMODULEDIR ""
#define PACKAGE_DATA_DIR "/littlefs/gp"
#define PACKAGE_LIB_DIR ""
#define PACKAGE_LOCALE_DIR ""
#define PACKAGE_BIN_DIR ""

#ifdef ESP_PLATFORM
void* l310_gp_malloc(size_t bytes);
void* l310_gp_calloc(size_t count, size_t bytes);
void* l310_gp_realloc(void* memory, size_t bytes);
void l310_gp_free(void* memory);
char* l310_gp_strdup(const char* text);
void l310_gp_yield(unsigned index);
#define L310_GP_YIELD_INDEX(index) l310_gp_yield(index)
#define malloc l310_gp_malloc
#define calloc l310_gp_calloc
#define realloc l310_gp_realloc
#define free l310_gp_free
#define strdup l310_gp_strdup
#else
#define L310_GP_YIELD_INDEX(index) ((void)0)
#endif
