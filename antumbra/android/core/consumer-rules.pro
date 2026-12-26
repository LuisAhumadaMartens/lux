-keepclasseswithmembernames,includedescriptorclasses class cat.lux.** {
    native <methods>;
}
-keep class cat.lux.core.Lux {
    public static int apiVersion();
}
-keep class cat.lux.core.LuxNative {
    native <methods>;
}
-keep class cat.lux.core.LuxUiNative {
    native <methods>;
}
-keep class cat.lux.core.LuxThemeNative {
    native <methods>;
}
-keep class cat.lux.core.LuxAdTimeMappingAdapter {
    boolean hasMapping();
    double contentTime(double);
    double streamTime(double);
    byte[] previousBreak(double, double[]);
}
-keep class cat.lux.core.LuxException {
    <init>(int);
}
-keep class cat.lux.port.LuxCapabilityProbe { *; }
-keep class cat.lux.port.LuxCaptionProbe { *; }
-keep class cat.lux.port.LuxAudioCodec { *; }
-keep class cat.lux.port.LuxAudioTrack { *; }
-keep class cat.lux.port.LuxVideoCodec { *; }
-keep class cat.lux.port.LuxPlaceholderSurface { *; }
-keep class cat.lux.port.LuxVsync { *; }
-keep class cat.lux.port.LuxFrameRate { *; }
