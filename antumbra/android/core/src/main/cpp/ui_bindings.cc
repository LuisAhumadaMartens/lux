#include <jni.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "jni_runtime.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

namespace antumbra::android {

namespace {

constexpr std::size_t kViewSectionCount = LUX_UI_SECTION_MODES + 1;
constexpr jsize kFrameLongCount = 2 + kViewSectionCount;
constexpr jsize kEffectLongCount = 4;
constexpr auto kFrameSize =
    static_cast<uint32_t>(offsetof(lux_ui_frame, section_versions) +
                          (kViewSectionCount * sizeof(uint64_t)));

lux_handle ToPlayer(jlong handle) { return static_cast<lux_handle>(handle); }

lux_ui_handle ToUi(jlong ui) { return static_cast<lux_ui_handle>(ui); }

jlong UiCreate(JNIEnv* env, [[maybe_unused]] jclass owner, jlong player,
               jint layout, jboolean right_to_left) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  config.layout = static_cast<uint32_t>(layout);
  config.right_to_left = right_to_left == JNI_TRUE ? 1U : 0U;
  lux_ui_handle ui = 0;
  if (!Check(env, lux_ui_create(ToPlayer(player), &config, &ui))) {
    return 0;
  }
  return static_cast<jlong>(ui);
}

void UiDestroy(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui) {
  const lux_status status = lux_ui_destroy(ToUi(ui));
  if (status != LUX_STATUS_INVALID_HANDLE) {
    Check(env, status);
  }
}

void UiDispatch(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui, jint kind,
                jint argument, jdouble value) {
  lux_ui_intent intent{};
  intent.struct_size = sizeof(intent);
  intent.kind = static_cast<uint32_t>(kind);
  intent.argument = argument;
  intent.value = value;
  Check(env, lux_ui_dispatch(ToUi(ui), &intent));
}

jboolean UiDispatchKey(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                       jbyteArray key) {
  std::string name;
  if (!CopyBytes(env, key, &name)) {
    return JNI_FALSE;
  }
  uint8_t handled = 0;
  Check(env, lux_ui_dispatch_key(ToUi(ui), name.data(), name.size(), &handled));
  return handled != 0 ? JNI_TRUE : JNI_FALSE;
}

void UiNotifyPresentation(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                          jint presentation) {
  Check(env, lux_ui_notify_presentation(ToUi(ui),
                                        static_cast<uint32_t>(presentation)));
}

void UiReportPresentationAvailable(JNIEnv* env, [[maybe_unused]] jclass owner,
                                   jlong ui, jint presentation,
                                   jboolean available) {
  Check(env, lux_ui_report_presentation_available(
                 ToUi(ui), static_cast<uint32_t>(presentation),
                 available == JNI_TRUE ? 1U : 0U));
}

void UiReportGamut(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                   jint gamut) {
  Check(env, lux_ui_report_gamut(ToUi(ui), static_cast<uint32_t>(gamut)));
}

void UiReportContexts(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                      jint scheme, jint contrast, jint density, jint motion,
                      jint dynamic_range) {
  lux_ui_contexts contexts{};
  contexts.struct_size = sizeof(contexts);
  contexts.scheme = static_cast<uint32_t>(scheme);
  contexts.contrast = static_cast<uint32_t>(contrast);
  contexts.density = static_cast<uint32_t>(density);
  contexts.motion = static_cast<uint32_t>(motion);
  contexts.dynamic_range = static_cast<uint32_t>(dynamic_range);
  Check(env, lux_ui_report_contexts(ToUi(ui), &contexts));
}

void UiReportAdEvent(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                     jint type, jint flags, jint pod_position, jint pod_size,
                     jdouble position_seconds, jdouble skip_offset_seconds) {
  lux_ui_ad_event event{};
  event.struct_size = sizeof(event);
  event.type = static_cast<uint32_t>(type);
  event.flags = static_cast<uint32_t>(flags);
  event.pod_position = static_cast<uint32_t>(pod_position);
  event.pod_size = static_cast<uint32_t>(pod_size);
  event.position_seconds = position_seconds;
  event.skip_offset_seconds = skip_offset_seconds;
  Check(env, lux_ui_report_ad_event(ToUi(ui), &event));
}

void UiTakeFrame(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                 jlongArray output) {
  if (!CheckArrayLength(env, output, kFrameLongCount)) {
    return;
  }
  lux_ui_frame frame{};
  frame.struct_size = kFrameSize;
  if (!Check(env, lux_ui_take_frame(ToUi(ui), &frame))) {
    return;
  }
  std::array<jlong, kFrameLongCount> values{};
  values[0] = static_cast<jlong>(frame.changed_sections);
  values[1] = static_cast<jlong>(frame.now_us);
  const std::span versions(frame.section_versions);
  for (std::size_t index = 0; index < kViewSectionCount; ++index) {
    values.at(2 + index) = static_cast<jlong>(versions[index]);
  }
  env->SetLongArrayRegion(output, 0, kFrameLongCount, values.data());
}

jbyteArray UiReadSection(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                         jint section) {
  return ReadSized(env, [&](char* output, std::size_t* size) {
    return lux_ui_read_section(ToUi(ui), static_cast<uint32_t>(section), output,
                               size);
  });
}

jbyteArray UiPollEffect(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                        jlongArray output) {
  if (!CheckArrayLength(env, output, kEffectLongCount)) {
    return nullptr;
  }
  lux_ui_effect effect{};
  effect.struct_size = sizeof(effect);
  uint8_t available = 0;
  jbyteArray text = ReadSized(env, [&](char* buffer, std::size_t* size) {
    return lux_ui_poll_effect(ToUi(ui), &effect, buffer, size, &available);
  });
  if (text == nullptr || available == 0) {
    return nullptr;
  }
  const std::array<jlong, kEffectLongCount> values{
      static_cast<jlong>(effect.kind), static_cast<jlong>(effect.sequence),
      static_cast<jlong>(effect.presentation),
      static_cast<jlong>(effect.enabled)};
  env->SetLongArrayRegion(output, 0, kEffectLongCount, values.data());
  return text;
}

jlong UiGetTime(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui) {
  int64_t now_us = 0;
  Check(env, lux_ui_get_time(ToUi(ui), &now_us));
  return static_cast<jlong>(now_us);
}

jint UiRegisterControl(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                       jbyteArray name, jbyteArray label_key,
                       jbyteArray icon_token, jint slot) {
  std::string name_text;
  std::string label_text;
  std::string icon_text;
  if (!CopyBytes(env, name, &name_text) ||
      !CopyBytes(env, label_key, &label_text) ||
      !CopyBytes(env, icon_token, &icon_text)) {
    return 0;
  }
  uint32_t control_id = 0;
  Check(env, lux_ui_register_control(
                 ToUi(ui), name_text.data(), name_text.size(),
                 label_text.data(), label_text.size(), icon_text.data(),
                 icon_text.size(), static_cast<uint32_t>(slot), &control_id));
  return static_cast<jint>(control_id);
}

void UiUpdateControl(JNIEnv* env, [[maybe_unused]] jclass owner, jlong ui,
                     jbyteArray name, jint visible, jint enabled,
                     jint pressed) {
  std::string name_text;
  if (!CopyBytes(env, name, &name_text)) {
    return;
  }
  Check(env, lux_ui_update_control(ToUi(ui), name_text.data(), name_text.size(),
                                   static_cast<uint32_t>(visible),
                                   static_cast<uint32_t>(enabled),
                                   static_cast<uint32_t>(pressed)));
}

}

bool RegisterUiBindings(JNIEnv* env) {
  jclass bindings = env->FindClass("cat/lux/core/LuxUiNative");
  if (bindings == nullptr) {
    return false;
  }
  const auto methods = std::to_array<JNINativeMethod>({
      {.name = "create",
       .signature = "(JIZ)J",
       .fnPtr = reinterpret_cast<void*>(&UiCreate)},
      {.name = "destroy",
       .signature = "(J)V",
       .fnPtr = reinterpret_cast<void*>(&UiDestroy)},
      {.name = "dispatch",
       .signature = "(JIID)V",
       .fnPtr = reinterpret_cast<void*>(&UiDispatch)},
      {.name = "dispatchKey",
       .signature = "(J[B)Z",
       .fnPtr = reinterpret_cast<void*>(&UiDispatchKey)},
      {.name = "notifyPresentation",
       .signature = "(JI)V",
       .fnPtr = reinterpret_cast<void*>(&UiNotifyPresentation)},
      {.name = "reportPresentationAvailable",
       .signature = "(JIZ)V",
       .fnPtr = reinterpret_cast<void*>(&UiReportPresentationAvailable)},
      {.name = "reportGamut",
       .signature = "(JI)V",
       .fnPtr = reinterpret_cast<void*>(&UiReportGamut)},
      {.name = "reportContexts",
       .signature = "(JIIIII)V",
       .fnPtr = reinterpret_cast<void*>(&UiReportContexts)},
      {.name = "reportAdEvent",
       .signature = "(JIIIIDD)V",
       .fnPtr = reinterpret_cast<void*>(&UiReportAdEvent)},
      {.name = "takeFrame",
       .signature = "(J[J)V",
       .fnPtr = reinterpret_cast<void*>(&UiTakeFrame)},
      {.name = "readSection",
       .signature = "(JI)[B",
       .fnPtr = reinterpret_cast<void*>(&UiReadSection)},
      {.name = "pollEffect",
       .signature = "(J[J)[B",
       .fnPtr = reinterpret_cast<void*>(&UiPollEffect)},
      {.name = "getTime",
       .signature = "(J)J",
       .fnPtr = reinterpret_cast<void*>(&UiGetTime)},
      {.name = "registerControl",
       .signature = "(J[B[B[BI)I",
       .fnPtr = reinterpret_cast<void*>(&UiRegisterControl)},
      {.name = "updateControl",
       .signature = "(J[BIII)V",
       .fnPtr = reinterpret_cast<void*>(&UiUpdateControl)},
  });
  const jint result = env->RegisterNatives(bindings, methods.data(),
                                           static_cast<jint>(methods.size()));
  env->DeleteLocalRef(bindings);
  return result == JNI_OK;
}

}
