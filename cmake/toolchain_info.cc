#include <version>

static_assert(__cpp_lib_string_view >= 201803L);

#define LUX_STRINGIFY_IMPL(x) #x
#define LUX_STRINGIFY(x) LUX_STRINGIFY_IMPL(x)

#ifdef _LIBCPP_VERSION
#define LUX_STDLIB "libc++"
#define LUX_STDLIB_VERSION LUX_STRINGIFY(_LIBCPP_VERSION)
#else
#ifdef _MSVC_STL_VERSION
#define LUX_STDLIB "MSVC STL"
#define LUX_STDLIB_VERSION LUX_STRINGIFY(_MSVC_STL_VERSION)
#else
#ifdef _GLIBCXX_RELEASE
#define LUX_STDLIB "libstdc++"
#define LUX_STDLIB_VERSION LUX_STRINGIFY(_GLIBCXX_RELEASE)
#else
#define LUX_STDLIB "unknown"
#define LUX_STDLIB_VERSION "0"
#endif
#endif
#endif

#ifdef __ENVIRONMENT_OS_VERSION_MIN_REQUIRED__
#define LUX_MIN_OS LUX_STRINGIFY(__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__)
#else
#ifdef __ANDROID_API__
#define LUX_MIN_OS LUX_STRINGIFY(__ANDROID_API__)
#else
#define LUX_MIN_OS ""
#endif
#endif

extern const char* const kLuxToolchainInfo;
const char* const kLuxToolchainInfo =
    "LUX_TOOLCHAIN_INFO|stdlib=" LUX_STDLIB
    "|stdlib_version=" LUX_STDLIB_VERSION
    "|cplusplus=" LUX_STRINGIFY(__cplusplus) "|min_os=" LUX_MIN_OS "|";
