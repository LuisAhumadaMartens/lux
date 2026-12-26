#include <jni.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "jni_runtime.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

namespace antumbra::android {

namespace {

constexpr jsize kStitchedDoubleCount = 4;
constexpr jsize kServerGuidedDoubleCount = 5;
constexpr jsize kClientSideDoubleCount = 1;
constexpr jsize kAdBreakDoubleCount = 6;
constexpr jsize kRestrictionIntCount = 1;
constexpr jsize kRestrictionDoubleCount = 1;

constexpr jint kHasSkipControlOffset = 1;
constexpr jint kHasSkipControlDuration = 2;
constexpr jint kRestrictSkip = 4;
constexpr jint kRestrictJump = 8;
constexpr jint kHasResumeOffset = 16;

lux_handle ToHandle(jlong handle) { return static_cast<lux_handle>(handle); }

uint8_t Bit(jint flags, jint bit) { return (flags & bit) != 0 ? 1 : 0; }

struct BreakInput {
  std::string ids;
  std::vector<jint> id_sizes;
  std::vector<jint> flags;
  std::vector<jdouble> values;
};

bool ReadBreaks(JNIEnv* env, jbyteArray ids, jintArray id_sizes,
                jdoubleArray values, jintArray flags, jsize stride,
                BreakInput* input) {
  if (!CheckArrayLength(env, id_sizes, 0)) {
    return false;
  }
  const jsize count = env->GetArrayLength(id_sizes);
  if (!CheckArrayLength(env, values, count * stride) ||
      (flags != nullptr && !CheckArrayLength(env, flags, count)) ||
      !CopyBytes(env, ids, &input->ids)) {
    return false;
  }
  input->id_sizes.resize(static_cast<std::size_t>(count));
  input->flags.resize(static_cast<std::size_t>(count));
  input->values.resize(static_cast<std::size_t>(count) *
                       static_cast<std::size_t>(stride));
  if (count > 0) {
    env->GetIntArrayRegion(id_sizes, 0, count, input->id_sizes.data());
    env->GetDoubleArrayRegion(values, 0, count * stride, input->values.data());
    if (flags != nullptr) {
      env->GetIntArrayRegion(flags, 0, count, input->flags.data());
    }
  }
  return env->ExceptionCheck() == JNI_FALSE;
}

jboolean Accepted(JNIEnv* env, lux_status status, uint8_t accepted) {
  if (!Check(env, status)) {
    return JNI_FALSE;
  }
  return accepted != 0 ? JNI_TRUE : JNI_FALSE;
}

jboolean SetStitchedAdBreaks(JNIEnv* env, jclass, jlong handle, jbyteArray ids,
                             jintArray id_sizes, jdoubleArray values,
                             jintArray flags) {
  BreakInput input;
  if (!CheckArrayLength(env, flags, 0) ||
      !ReadBreaks(env, ids, id_sizes, values, flags, kStitchedDoubleCount,
                  &input)) {
    return JNI_FALSE;
  }
  std::vector<lux_stitched_ad_break> breaks(input.id_sizes.size());
  for (std::size_t index = 0; index < breaks.size(); ++index) {
    const std::size_t base = index * kStitchedDoubleCount;
    lux_stitched_ad_break& value = breaks[index];
    value.struct_size = sizeof(value);
    value.id_size = static_cast<uint32_t>(input.id_sizes[index]);
    value.start = input.values[base];
    value.duration = input.values[base + 1];
    value.skip_control_offset = input.values[base + 2];
    value.skip_control_duration = input.values[base + 3];
    value.has_skip_control_offset =
        Bit(input.flags[index], kHasSkipControlOffset);
    value.has_skip_control_duration =
        Bit(input.flags[index], kHasSkipControlDuration);
    value.restrict_skip = Bit(input.flags[index], kRestrictSkip);
    value.restrict_jump = Bit(input.flags[index], kRestrictJump);
  }
  uint8_t accepted = 0;
  const lux_status status = lux_player_set_stitched_ad_breaks(
      ToHandle(handle), breaks.empty() ? nullptr : breaks.data(), breaks.size(),
      input.ids.data(), input.ids.size(), &accepted);
  return Accepted(env, status, accepted);
}

jboolean SetServerGuidedAdBreaks(JNIEnv* env, jclass, jlong handle,
                                 jbyteArray ids, jintArray id_sizes,
                                 jdoubleArray values, jintArray flags) {
  BreakInput input;
  if (!CheckArrayLength(env, flags, 0) ||
      !ReadBreaks(env, ids, id_sizes, values, flags, kServerGuidedDoubleCount,
                  &input)) {
    return JNI_FALSE;
  }
  std::vector<lux_server_guided_ad_break> breaks(input.id_sizes.size());
  for (std::size_t index = 0; index < breaks.size(); ++index) {
    const std::size_t base = index * kServerGuidedDoubleCount;
    lux_server_guided_ad_break& value = breaks[index];
    value.struct_size = sizeof(value);
    value.id_size = static_cast<uint32_t>(input.id_sizes[index]);
    value.content_start = input.values[base];
    value.duration = input.values[base + 1];
    value.resume_offset = input.values[base + 2];
    value.skip_control_offset = input.values[base + 3];
    value.skip_control_duration = input.values[base + 4];
    value.has_resume_offset = Bit(input.flags[index], kHasResumeOffset);
    value.has_skip_control_offset =
        Bit(input.flags[index], kHasSkipControlOffset);
    value.has_skip_control_duration =
        Bit(input.flags[index], kHasSkipControlDuration);
    value.restrict_skip = Bit(input.flags[index], kRestrictSkip);
    value.restrict_jump = Bit(input.flags[index], kRestrictJump);
  }
  uint8_t accepted = 0;
  const lux_status status = lux_player_set_server_guided_ad_breaks(
      ToHandle(handle), breaks.empty() ? nullptr : breaks.data(), breaks.size(),
      input.ids.data(), input.ids.size(), &accepted);
  return Accepted(env, status, accepted);
}

jboolean SetClientSideAdBreaks(JNIEnv* env, jclass, jlong handle,
                               jbyteArray ids, jintArray id_sizes,
                               jdoubleArray values) {
  BreakInput input;
  if (!ReadBreaks(env, ids, id_sizes, values, nullptr, kClientSideDoubleCount,
                  &input)) {
    return JNI_FALSE;
  }
  std::vector<lux_client_side_ad_break> breaks(input.id_sizes.size());
  for (std::size_t index = 0; index < breaks.size(); ++index) {
    lux_client_side_ad_break& value = breaks[index];
    value.struct_size = sizeof(value);
    value.id_size = static_cast<uint32_t>(input.id_sizes[index]);
    value.content_start = input.values[index];
  }
  uint8_t accepted = 0;
  const lux_status status = lux_player_set_client_side_ad_breaks(
      ToHandle(handle), breaks.empty() ? nullptr : breaks.data(), breaks.size(),
      input.ids.data(), input.ids.size(), &accepted);
  return Accepted(env, status, accepted);
}

jboolean ReportClientSideAdBreak(JNIEnv* env, jclass, jlong handle,
                                 jbyteArray id, jdouble time) {
  std::string text;
  if (!CopyBytes(env, id, &text)) {
    return JNI_FALSE;
  }
  uint8_t accepted = 0;
  const lux_status status = lux_player_report_client_side_ad_break(
      ToHandle(handle), text.data(), text.size(), time, &accepted);
  return Accepted(env, status, accepted);
}

jint AdBreakCount(JNIEnv* env, jclass, jlong handle) {
  std::size_t count = 0;
  if (!Check(env, lux_player_ad_break_count(ToHandle(handle), &count))) {
    return 0;
  }
  return static_cast<jint>(count);
}

void WriteAdBreak(JNIEnv* env, const lux_ad_break& value, jdoubleArray doubles,
                  jintArray flags) {
  const std::array<jdouble, kAdBreakDoubleCount> values = {
      value.start,
      value.end,
      value.content_start,
      value.content_resume,
      value.skip_control_offset,
      value.skip_control_duration};
  const jint bits =
      (value.has_skip_control_offset != 0 ? kHasSkipControlOffset : 0) |
      (value.has_skip_control_duration != 0 ? kHasSkipControlDuration : 0) |
      (value.restrict_skip != 0 ? kRestrictSkip : 0) |
      (value.restrict_jump != 0 ? kRestrictJump : 0);
  env->SetDoubleArrayRegion(doubles, 0, kAdBreakDoubleCount, values.data());
  env->SetIntArrayRegion(flags, 0, 1, &bits);
}

jbyteArray AdBreak(JNIEnv* env, jclass, jlong handle, jint index,
                   jdoubleArray doubles, jintArray flags) {
  if (index < 0 || !CheckArrayLength(env, doubles, kAdBreakDoubleCount) ||
      !CheckArrayLength(env, flags, 1)) {
    ThrowStatus(env, LUX_STATUS_INVALID_ARGUMENT);
    return nullptr;
  }
  lux_ad_break value{};
  value.struct_size = sizeof(value);
  jbyteArray id = ReadSized(env, [&](char* output, std::size_t* size) {
    return lux_player_ad_break_at(ToHandle(handle),
                                  static_cast<std::size_t>(index), &value,
                                  output, size);
  });
  if (id != nullptr) {
    WriteAdBreak(env, value, doubles, flags);
  }
  return id;
}

jbyteArray CurrentAdBreak(JNIEnv* env, jclass, jlong handle,
                          jdoubleArray doubles, jintArray flags) {
  if (!CheckArrayLength(env, doubles, kAdBreakDoubleCount) ||
      !CheckArrayLength(env, flags, 1)) {
    return nullptr;
  }
  lux_ad_break value{};
  value.struct_size = sizeof(value);
  uint8_t available = 0;
  jbyteArray id = ReadSized(env, [&](char* output, std::size_t* size) {
    return lux_player_get_current_ad_break(ToHandle(handle), &value, output,
                                           size, &available);
  });
  if (id == nullptr || available == 0) {
    return nullptr;
  }
  WriteAdBreak(env, value, doubles, flags);
  return id;
}

jbyteArray PollAdRestriction(JNIEnv* env, jclass, jlong handle, jintArray ints,
                             jdoubleArray doubles) {
  if (!CheckArrayLength(env, ints, kRestrictionIntCount) ||
      !CheckArrayLength(env, doubles, kRestrictionDoubleCount)) {
    return nullptr;
  }
  lux_ad_restriction value{};
  value.struct_size = sizeof(value);
  uint8_t available = 0;
  jbyteArray id = ReadSized(env, [&](char* output, std::size_t* size) {
    return lux_player_poll_ad_restriction(ToHandle(handle), &value, output,
                                          size, &available);
  });
  if (id == nullptr || available == 0) {
    return nullptr;
  }
  const auto kind = static_cast<jint>(value.kind);
  env->SetIntArrayRegion(ints, 0, kRestrictionIntCount, &kind);
  env->SetDoubleArrayRegion(doubles, 0, kRestrictionDoubleCount,
                            &value.requested);
  return id;
}

}

bool RegisterAdBindings(JNIEnv* env) {
  jclass bindings = env->FindClass("cat/lux/core/LuxNative");
  if (bindings == nullptr) {
    return false;
  }
  const JNINativeMethod methods[] = {
      {"setStitchedAdBreaks", "(J[B[I[D[I)Z",
       reinterpret_cast<void*>(&SetStitchedAdBreaks)},
      {"setServerGuidedAdBreaks", "(J[B[I[D[I)Z",
       reinterpret_cast<void*>(&SetServerGuidedAdBreaks)},
      {"setClientSideAdBreaks", "(J[B[I[D)Z",
       reinterpret_cast<void*>(&SetClientSideAdBreaks)},
      {"reportClientSideAdBreak", "(J[BD)Z",
       reinterpret_cast<void*>(&ReportClientSideAdBreak)},
      {"adBreakCount", "(J)I", reinterpret_cast<void*>(&AdBreakCount)},
      {"adBreak", "(JI[D[I)[B", reinterpret_cast<void*>(&AdBreak)},
      {"currentAdBreak", "(J[D[I)[B", reinterpret_cast<void*>(&CurrentAdBreak)},
      {"pollAdRestriction", "(J[I[D)[B",
       reinterpret_cast<void*>(&PollAdRestriction)},
  };
  const jint result = env->RegisterNatives(
      bindings, methods, static_cast<jint>(std::size(methods)));
  env->DeleteLocalRef(bindings);
  return result == JNI_OK;
}

}
