#ifndef ANTUMBRA_ANDROID_JNI_RUNTIME_H_
#define ANTUMBRA_ANDROID_JNI_RUNTIME_H_

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "umbra/c_api/abi.h"

namespace antumbra::android {

bool InitialiseRuntime(JavaVM* vm, JNIEnv* env);

JNIEnv* CurrentEnv();

jmethodID RunnableRunMethod();

void ThrowStatus(JNIEnv* env, lux_status status);

bool Check(JNIEnv* env, lux_status status);

bool ClearPendingException(JNIEnv* env);

jobject NewTrackedGlobalRef(JNIEnv* env, jobject object);

void DeleteTrackedGlobalRef(JNIEnv* env, jobject object);

int64_t LiveGlobalReferences();

bool CopyBytes(JNIEnv* env, jbyteArray array, std::string* output);

jbyteArray NewBytes(JNIEnv* env, const char* data, std::size_t size);

bool CheckArrayLength(JNIEnv* env, jarray array, jsize minimum);

inline constexpr int kMaxSizedAttempts = 4;

template <typename Call>
jbyteArray ReadSized(JNIEnv* env, Call call) {
  std::string buffer;
  for (int attempt = 0; attempt < kMaxSizedAttempts; ++attempt) {
    std::size_t size = buffer.size();
    const lux_status status =
        call(buffer.empty() ? nullptr : buffer.data(), &size);
    if (status == LUX_STATUS_OK) {
      return NewBytes(env, buffer.data(), size);
    }
    if (status != LUX_STATUS_BUFFER_TOO_SMALL) {
      ThrowStatus(env, status);
      return nullptr;
    }
    buffer.assign(size, '\0');
  }
  ThrowStatus(env, LUX_STATUS_BUFFER_TOO_SMALL);
  return nullptr;
}

bool RegisterPlayerBindings(JNIEnv* env);

bool RegisterTrackBindings(JNIEnv* env);

bool RegisterAdBindings(JNIEnv* env);

bool RegisterAdTimeMappingBindings(JNIEnv* env);

bool RegisterSignalBindings(JNIEnv* env);

bool RegisterUiBindings(JNIEnv* env);

bool RegisterThemeBindings(JNIEnv* env);

}

#endif
