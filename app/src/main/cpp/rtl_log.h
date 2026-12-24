// Force-included in librtlsdr: its messages go to logcat instead of stderr, which Android discards.
#pragma once
#include <android/log.h>
#include <stdio.h>
#define fprintf(stream, ...) __android_log_print(ANDROID_LOG_INFO, "rtlsdr", __VA_ARGS__)
