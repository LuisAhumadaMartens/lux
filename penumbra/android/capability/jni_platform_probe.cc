#include "penumbra/android/jni_platform_probe.h"

#include <jni.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/android/callback_registry.h"
#include "penumbra/android/jni_scoped_env.h"
#include "penumbra/android/platform_probe.h"
#include "penumbra/android/probe_report.h"

namespace penumbra::android {
namespace {

absl::Status Unattached() {
  return absl::UnavailableError("cannot attach the thread to the Java VM");
}

absl::Status CheckCall(JNIEnv* env, std::string_view call) {
  if (env->ExceptionCheck() == JNI_FALSE) {
    return absl::OkStatus();
  }
  env->ExceptionDescribe();
  env->ExceptionClear();
  return absl::UnavailableError(std::string("platform probe failed: ") +
                                std::string(call));
}

jbyteArray ToBytes(JNIEnv* env, std::string_view text) {
  const auto size = static_cast<jsize>(text.size());
  jbyteArray bytes = env->NewByteArray(size);
  if (bytes != nullptr && size > 0) {
    env->SetByteArrayRegion(bytes, 0, size,
                            reinterpret_cast<const jbyte*>(text.data()));
  }
  return bytes;
}

CallbackRegistry<JniPlatformProbe>& Probes() {
  static auto* const registry = new CallbackRegistry<JniPlatformProbe>();
  return *registry;
}

void OnPlatformChanged(JNIEnv*, jobject, jlong handle) {
  if (const std::shared_ptr<JniPlatformProbe> probe = Probes().Find(handle)) {
    probe->Dispatch();
  }
}

}

absl::StatusOr<std::shared_ptr<JniPlatformProbe>> JniPlatformProbe::Create(
    JNIEnv* env, jobject probe) {
  if (env == nullptr || probe == nullptr) {
    return absl::InvalidArgumentError("a Java probe is required");
  }
  JavaVM* vm = nullptr;
  if (env->GetJavaVM(&vm) != JNI_OK) {
    return absl::UnavailableError("no Java VM");
  }
  jclass type = env->GetObjectClass(probe);
  Methods methods;
  const std::array<std::pair<jmethodID*, std::pair<const char*, const char*>>,
                   7>
      wanted = {{
          {&methods.describe_decoders, {"describeDecoders", "()[B"}},
          {&methods.describe_device, {"describeDevice", "()[B"}},
          {&methods.video_support, {"videoSupport", "([B[BIID[II)I"}},
          {&methods.describe_display, {"describeDisplay", "()[I"}},
          {&methods.describe_audio_output, {"describeAudioOutput", "()[I"}},
          {&methods.start_observing, {"startObserving", "(J)V"}},
          {&methods.stop_observing, {"stopObserving", "()V"}},
      }};
  for (const auto& [target, signature] : wanted) {
    *target = env->GetMethodID(type, signature.first, signature.second);
    if (absl::Status status = CheckCall(env, signature.first); !status.ok()) {
      env->DeleteLocalRef(type);
      return status;
    }
  }
  const JNINativeMethod native = {const_cast<char*>("nativeOnPlatformChanged"),
                                  const_cast<char*>("(J)V"),
                                  reinterpret_cast<void*>(&OnPlatformChanged)};
  const jint registered = env->RegisterNatives(type, &native, 1);
  env->DeleteLocalRef(type);
  if (absl::Status status = CheckCall(env, "RegisterNatives"); !status.ok()) {
    return status;
  }
  if (registered != JNI_OK) {
    return absl::UnavailableError("cannot register the change callback");
  }
  jobject global = env->NewGlobalRef(probe);
  if (global == nullptr) {
    return absl::ResourceExhaustedError("cannot hold the Java probe");
  }
  auto created = std::shared_ptr<JniPlatformProbe>(
      new JniPlatformProbe(vm, global, methods));
  created->callback_id_ = Probes().Add(created);
  return created;
}

JniPlatformProbe::JniPlatformProbe(JavaVM* vm, jobject probe,
                                   const Methods& methods)
    : vm_(vm), probe_(probe), methods_(methods) {}

JniPlatformProbe::~JniPlatformProbe() {
  Probes().Remove(callback_id_);
  SetPlatformChangeListener(nullptr);
  const ScopedEnv scoped(vm_);
  if (scoped.get() != nullptr) {
    scoped.get()->DeleteGlobalRef(probe_);
  }
}

absl::StatusOr<std::string> JniPlatformProbe::CallText(jmethodID method) const {
  const ScopedEnv scoped(vm_);
  JNIEnv* env = scoped.get();
  if (env == nullptr) {
    return Unattached();
  }
  auto* bytes = static_cast<jbyteArray>(env->CallObjectMethod(probe_, method));
  if (absl::Status status = CheckCall(env, "describe platform"); !status.ok()) {
    return status;
  }
  if (bytes == nullptr) {
    return absl::UnavailableError("no platform report");
  }
  std::string report(static_cast<size_t>(env->GetArrayLength(bytes)), '\0');
  env->GetByteArrayRegion(bytes, 0, static_cast<jsize>(report.size()),
                          reinterpret_cast<jbyte*>(report.data()));
  return report;
}

absl::StatusOr<std::vector<DecoderDescription>> JniPlatformProbe::ListDecoders()
    const {
  const absl::StatusOr<std::string> report =
      CallText(methods_.describe_decoders);
  if (!report.ok()) {
    return report.status();
  }
  return ParseDecoderReport(*report);
}

absl::StatusOr<DeviceProfile> JniPlatformProbe::DescribeDevice() const {
  const absl::StatusOr<std::string> report = CallText(methods_.describe_device);
  if (!report.ok()) {
    return report.status();
  }
  return ParseDeviceReport(*report);
}

absl::StatusOr<VideoSupport> JniPlatformProbe::QueryVideoSupport(
    const VideoFormatQuery& query) const {
  const ScopedEnv scoped(vm_);
  JNIEnv* env = scoped.get();
  if (env == nullptr) {
    return Unattached();
  }
  jbyteArray name = ToBytes(env, query.decoder_name);
  if (absl::Status status = CheckCall(env, "NewByteArray"); !status.ok()) {
    return status;
  }
  jbyteArray mime = ToBytes(env, query.mime_type);
  if (absl::Status status = CheckCall(env, "NewByteArray"); !status.ok()) {
    return status;
  }
  const std::vector<jint> listed(query.profiles.begin(), query.profiles.end());
  const auto count = static_cast<jsize>(listed.size());
  jintArray profiles = env->NewIntArray(count);
  if (absl::Status status = CheckCall(env, "NewIntArray"); !status.ok()) {
    return status;
  }
  if (profiles == nullptr) {
    return absl::ResourceExhaustedError("cannot pass the profiles");
  }
  if (count > 0) {
    env->SetIntArrayRegion(profiles, 0, count, listed.data());
  }
  const jint bits = env->CallIntMethod(
      probe_, methods_.video_support, name, mime,
      static_cast<jint>(query.width), static_cast<jint>(query.height),
      static_cast<jdouble>(query.frame_rate), profiles,
      static_cast<jint>(query.level));
  if (absl::Status status = CheckCall(env, "videoSupport"); !status.ok()) {
    return status;
  }
  return ParseVideoSupport(bits);
}

absl::StatusOr<std::vector<int32_t>> JniPlatformProbe::CallIntArray(
    jmethodID method) const {
  const ScopedEnv scoped(vm_);
  JNIEnv* env = scoped.get();
  if (env == nullptr) {
    return Unattached();
  }
  auto* array = static_cast<jintArray>(env->CallObjectMethod(probe_, method));
  if (absl::Status status = CheckCall(env, "describe output"); !status.ok()) {
    return status;
  }
  if (array == nullptr) {
    return absl::UnavailableError("no output report");
  }
  std::vector<jint> values(static_cast<size_t>(env->GetArrayLength(array)));
  env->GetIntArrayRegion(array, 0, static_cast<jsize>(values.size()),
                         values.data());
  return std::vector<int32_t>(values.begin(), values.end());
}

absl::StatusOr<DisplayDescription> JniPlatformProbe::DescribeDisplay() const {
  const absl::StatusOr<std::vector<int32_t>> report =
      CallIntArray(methods_.describe_display);
  if (!report.ok()) {
    return report.status();
  }
  return ParseDisplayReport(*report);
}

absl::StatusOr<AudioOutputDescription> JniPlatformProbe::DescribeAudioOutput()
    const {
  const absl::StatusOr<std::vector<int32_t>> report =
      CallIntArray(methods_.describe_audio_output);
  if (!report.ok()) {
    return report.status();
  }
  return ParseAudioReport(*report);
}

void JniPlatformProbe::SetPlatformChangeListener(
    std::function<void()> listener) {
  const bool observe = static_cast<bool>(listener);
  {
    const std::scoped_lock lock(listener_mutex_);
    listener_ = std::move(listener);
  }
  const ScopedEnv scoped(vm_);
  JNIEnv* env = scoped.get();
  if (env == nullptr) {
    return;
  }
  if (observe) {
    env->CallVoidMethod(probe_, methods_.start_observing,
                        static_cast<jlong>(callback_id_));
    static_cast<void>(CheckCall(env, "startObserving"));
  } else {
    env->CallVoidMethod(probe_, methods_.stop_observing);
    static_cast<void>(CheckCall(env, "stopObserving"));
  }
}

void JniPlatformProbe::Dispatch() {
  std::function<void()> listener;
  {
    const std::scoped_lock lock(listener_mutex_);
    listener = listener_;
  }
  if (listener) {
    listener();
  }
}

}
