#include <jni.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "jni_runtime.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

namespace antumbra::android {

namespace {

void ThemeRegister(JNIEnv* env, [[maybe_unused]] jclass owner, jlong player,
                   jbyteArray bundle, jbyteArray digest, jint flags) {
  std::string bundle_bytes;
  std::string digest_text;
  if (!CopyBytes(env, bundle, &bundle_bytes) ||
      (digest != nullptr && !CopyBytes(env, digest, &digest_text))) {
    return;
  }
  lux_theme_registration registration{};
  registration.struct_size = sizeof(registration);
  registration.flags = static_cast<uint32_t>(flags);
  registration.bundle = reinterpret_cast<const uint8_t*>(bundle_bytes.data());
  registration.bundle_size = bundle_bytes.size();
  registration.expected_digest =
      digest == nullptr ? nullptr : digest_text.data();
  registration.expected_digest_size = digest_text.size();
  uint8_t registered = 0;
  const lux_status status = lux_theme_register(static_cast<lux_handle>(player),
                                               &registration, &registered);
  if (status != LUX_STATUS_UNSUPPORTED) {
    Check(env, status);
  }
}

jbyteArray ThemeReadReport(JNIEnv* env, [[maybe_unused]] jclass owner,
                           jlong player) {
  std::size_t size = 0;
  if (lux_theme_read_report(static_cast<lux_handle>(player), nullptr, &size) ==
      LUX_STATUS_UNSUPPORTED) {
    return nullptr;
  }
  return ReadSized(env, [&](char* output, std::size_t* capacity) {
    return lux_theme_read_report(static_cast<lux_handle>(player), output,
                                 capacity);
  });
}

}

bool RegisterThemeBindings(JNIEnv* env) {
  jclass bindings = env->FindClass("cat/lux/core/LuxThemeNative");
  if (bindings == nullptr) {
    return false;
  }
  const std::array methods = {
      JNINativeMethod{.name = "register",
                      .signature = "(J[B[BI)V",
                      .fnPtr = reinterpret_cast<void*>(&ThemeRegister)},
      JNINativeMethod{.name = "readReport",
                      .signature = "(J)[B",
                      .fnPtr = reinterpret_cast<void*>(&ThemeReadReport)},
  };
  const jint result = env->RegisterNatives(bindings, methods.data(),
                                           static_cast<jint>(methods.size()));
  env->DeleteLocalRef(bindings);
  return result == JNI_OK;
}

}
