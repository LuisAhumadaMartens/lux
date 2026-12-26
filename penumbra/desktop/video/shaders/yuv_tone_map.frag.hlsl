Texture2D<float4> luma_plane : register(t0, space2);
Texture2D<float4> first_chroma_plane : register(t1, space2);
Texture2D<float4> second_chroma_plane : register(t2, space2);
SamplerState luma_sampler : register(s0, space2);
SamplerState first_chroma_sampler : register(s1, space2);
SamplerState second_chroma_sampler : register(s2, space2);

cbuffer ConversionParams : register(b0, space3) {
  float4 scale;
  float4 bias;
  float4 matrix_row_red;
  float4 matrix_row_green;
  float4 matrix_row_blue;
  float4 chroma_transform;
  float4 layout_flags;
  float4 source_u;
  float4 source_v;
};

cbuffer ToneMapParams : register(b1, space3) {
  float4 mode;
  float4 eetf;
  float4 curve;
};

struct PixelInput {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

static const float kPqM1 = 2610.0 / 16384.0;
static const float kPqM2 = 2523.0 / 4096.0 * 128.0;
static const float kPqC1 = 3424.0 / 4096.0;
static const float kPqC2 = 2413.0 / 4096.0 * 32.0;
static const float kPqC3 = 2392.0 / 4096.0 * 32.0;
static const float kPqPeakNits = 10000.0;
static const float kHlgA = 0.17883277;
static const float kHlgB = 1.0 - (4.0 * 0.17883277);
static const float kHlgC = 0.55991073;
static const float3 kBt2020Luma = float3(0.2627, 0.6780, 0.0593);
static const float3x3 kBt2020ToBt709 = float3x3(
    1.66049100, -0.58764114, -0.07284986,
    -0.12455047, 1.13289990, -0.00834942,
    -0.01815076, -0.10057890, 1.11872966);

float3 PqToNits(float3 signal) {
  float3 power = pow(saturate(signal), 1.0 / kPqM2);
  float3 numerator = max(power - kPqC1, 0.0);
  float3 denominator = kPqC2 - (kPqC3 * power);
  return kPqPeakNits * pow(numerator / denominator, 1.0 / kPqM1);
}

float NitsToPq(float nits) {
  float power = pow(saturate(nits / kPqPeakNits), kPqM1);
  return pow((kPqC1 + (kPqC2 * power)) / (1.0 + (kPqC3 * power)), kPqM2);
}

float3 HlgInverseOetf(float3 signal) {
  float3 clamped = saturate(signal);
  float3 low = clamped * clamped / 3.0;
  float3 high = (exp((clamped - kHlgC) / kHlgA) + kHlgB) / 12.0;
  return lerp(high, low, step(clamped, 0.5));
}

float3 HlgToDisplayNits(float3 signal) {
  float3 scene = HlgInverseOetf(signal);
  float luminance = dot(kBt2020Luma, scene);
  if (luminance <= 0.0) {
    return float3(0.0, 0.0, 0.0);
  }
  return curve.y * pow(luminance, curve.z - 1.0) * scene;
}

float Bt2390Eetf(float nits) {
  float target_peak = mode.z;
  if (mode.w < 0.5) {
    return clamp(nits, 0.0, target_peak);
  }
  float source_black = eetf.x;
  float range = eetf.y;
  float max_lum = eetf.z;
  float min_lum = eetf.w;
  float knee = curve.x;
  float e1 = saturate((NitsToPq(nits) - source_black) / range);
  float e2 = e1;
  if (e1 >= knee) {
    float t = (e1 - knee) / (1.0 - knee);
    float t2 = t * t;
    float t3 = t2 * t;
    e2 = (((2.0 * t3) - (3.0 * t2) + 1.0) * knee) +
         ((t3 - (2.0 * t2) + t) * (1.0 - knee)) +
         (((-2.0 * t3) + (3.0 * t2)) * max_lum);
  }
  float lift = 1.0 - e2;
  float e3 = e2 + (min_lum * lift * lift * lift * lift);
  return min(PqToNits(float3((e3 * range) + source_black, 0.0, 0.0)).x,
             target_peak);
}

float4 main(PixelInput input) : SV_Target0 {
  float2 source_uv = float2(dot(source_u.xy, input.uv) + source_u.z,
                            dot(source_v.xy, input.uv) + source_v.z);
  float2 chroma_uv = source_uv * chroma_transform.xy + chroma_transform.zw;
  float luma = luma_plane.Sample(luma_sampler, source_uv).r;
  float4 first = first_chroma_plane.Sample(first_chroma_sampler, chroma_uv);
  float4 second = second_chroma_plane.Sample(second_chroma_sampler, chroma_uv);
  float blue_difference = first.r;
  float red_difference = lerp(second.r, first.g, layout_flags.x);
  float3 yuv = float3(luma, blue_difference, red_difference) * scale.xyz + bias.xyz;
  float3 signal = saturate(float3(dot(matrix_row_red.xyz, yuv),
                                  dot(matrix_row_green.xyz, yuv),
                                  dot(matrix_row_blue.xyz, yuv)));
  float3 display = mode.x > 1.5 ? HlgToDisplayNits(signal) : PqToNits(signal);
  if (mode.y > 3.5) {
    return float4(display, 1.0);
  }
  if (mode.y > 2.5) {
    float3 linear_light = mul(kBt2020ToBt709, display);
    float highest = max(linear_light.r, max(linear_light.g, linear_light.b));
    if (highest > 0.0) {
      linear_light *= Bt2390Eetf(highest) / highest;
    }
    return float4(linear_light * curve.w, 1.0);
  }
  if (mode.y > 1.5) {
    return float4(NitsToPq(display.r), NitsToPq(display.g), NitsToPq(display.b), 1.0);
  }
  float3 mapped = max(mul(kBt2020ToBt709, display), 0.0);
  float brightest = max(mapped.r, max(mapped.g, mapped.b));
  float target_peak = mode.z;
  if (brightest <= 0.0 || target_peak <= 0.0) {
    return float4(0.0, 0.0, 0.0, 1.0);
  }
  float toned = mode.y > 0.5 ? min(brightest, target_peak) : Bt2390Eetf(brightest);
  float3 relative = saturate(mapped * (toned / brightest / target_peak));
  return float4(pow(relative, curve.w), 1.0);
}
