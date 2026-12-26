Texture2D<float4> source_image : register(t0, space2);
SamplerState source_sampler : register(s0, space2);

cbuffer VideoEffectParams : register(b0, space3) {
  float4 extent;
  float4 backdrop;
  float4 parameters[4];
};

struct PixelInput {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

float4 main(PixelInput input) : SV_Target0 {
  float4 pixel = source_image.SampleLevel(source_sampler, input.uv, 0.0);
  float swap_amount = saturate(parameters[0].x);
  float gain = parameters[0].y;
  float fade = saturate(parameters[0].z);
  float split = parameters[0].w;
  if (input.position.x >= extent.x * split) {
    return pixel;
  }
  float3 mixed = saturate(lerp(pixel.rgb, pixel.bgr, swap_amount) * gain);
  return float4(lerp(mixed, backdrop.rgb, fade), pixel.a);
}
