/* Configuration of Android-sdr, instead of the one that ./configure writes: only the library, only arm64, programs in memory. */
#define TCC_VERSION "0.9.28rc"
#define TCC_TARGET_ARM64 1
#define ONE_SOURCE 1
#define CONFIG_TCCDIR "/nonexistent"
#define CONFIG_TCC_PREDEFS 1
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_BCHECK 0
