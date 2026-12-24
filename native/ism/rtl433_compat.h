/* Included before every file of rtl_433 (-include): the library must not end the process, print or read the clock. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Calls fn(arg).  If rtl_433 calls exit() inside, fn is abandoned there and this returns 0; 1 = fn finished. */
int ism_guard(void (*fn)(void *), void *arg);
__attribute__((noreturn)) void ism_exit(void);

/* The clock that rtl_433 sees (only secplus_v1.c reads it): the time of the signal. */
void ism_set_clock(double unix_time);
int ism_gettimeofday(struct timeval *tv);

/* Forgets what two decoders (secplus_v1.c, ikea_sparsnas.c) keep in static variables. */
void ism_reset_statics(void);

#ifdef __cplusplus
}
#else
#define exit(code) ism_exit()
#define fprintf(...) (0)
#define gettimeofday(tv, tz) ism_gettimeofday(tv)
#endif
