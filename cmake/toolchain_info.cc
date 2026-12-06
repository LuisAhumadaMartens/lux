#include <version>

#define LUX_STRINGIFY_IMPL(x) #x
#define LUX_STRINGIFY(x) LUX_STRINGIFY_IMPL(x)

#if defined(_LIBCPP_VERSION)
#define LUX_STDLIB "libc++"
#define LUX_STDLIB_VERSION LUX_STRINGIFY(_LIBCPP_VERSION)
#elif defined(_GLIBCXX_RELEASE)
#define LUX_STDLIB "libstdc++"
#define LUX_STDLIB_VERSION LUX_STRINGIFY(_GLIBCXX_RELEASE)
#else
#define LUX_STDLIB "unknown"
#define LUX_STDLIB_VERSION "0"
#endif

#if defined(__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__)
#define LUX_MIN_OS LUX_STRINGIFY(__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__)
#elif defined(__ANDROID_API__)
#define LUX_MIN_OS LUX_STRINGIFY(__ANDROID_API__)
#else
#define LUX_MIN_OS ""
#endif

extern const char kLuxToolchainInfo[];
const char kLuxToolchainInfo[] =
    "LUX_TOOLCHAIN_INFO|stdlib=" LUX_STDLIB
    "|stdlib_version=" LUX_STDLIB_VERSION
    "|cplusplus=" LUX_STRINGIFY(__cplusplus) "|min_os=" LUX_MIN_OS "|";
