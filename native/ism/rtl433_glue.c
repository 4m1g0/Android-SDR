/* The C side of the wrapper of rtl_433: see rtl433_compat.h. */
#include <setjmp.h>
#include <string.h>

/* These two decoders have static variables: they are compiled here, unmodified, so that a new instance can clear them. */
#include "../third_party/rtl_433/src/devices/ikea_sparsnas.c"
#define output_fields secplus_v1_output_fields
#include "../third_party/rtl_433/src/devices/secplus_v1.c"

static jmp_buf guard_env;
static double guard_clock;

int ism_guard(void (*fn)(void *), void *arg)
{
    if (setjmp(guard_env))
        return 0;
    fn(arg);
    return 1;
}

void ism_exit(void)
{
    longjmp(guard_env, 1);      /* rtl_433 only runs inside ism_guard() */
}

void ism_set_clock(double unix_time)
{
    guard_clock = unix_time;
}

int ism_gettimeofday(struct timeval *tv)
{
    tv->tv_sec  = (time_t)guard_clock;
    tv->tv_usec = (suseconds_t)((guard_clock - (double)tv->tv_sec) * 1e6);
    return 0;
}

void ism_reset_statics(void)
{
    ikea_sparsnas_sensor_id = 0;
    memset(cached_result, 0, sizeof(cached_result));
    memset(&cached_tv, 0, sizeof(cached_tv));
}
