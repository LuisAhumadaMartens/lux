#include <jni.h>

#include "jni_runtime.h"

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm,
                                             [[maybe_unused]] void* reserved) {
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    return JNI_ERR;
  }
  if (!antumbra::android::InitialiseRuntime(vm, env) ||
      !antumbra::android::RegisterPlayerBindings(env) ||
      !antumbra::android::RegisterTrackBindings(env) ||
      !antumbra::android::RegisterAdBindings(env) ||
      !antumbra::android::RegisterAdTimeMappingBindings(env) ||
      !antumbra::android::RegisterSignalBindings(env) ||
      !antumbra::android::RegisterUiBindings(env) ||
      !antumbra::android::RegisterThemeBindings(env)) {
    if (env->ExceptionCheck() != JNI_FALSE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }
    return JNI_ERR;
  }
  return JNI_VERSION_1_6;
}
