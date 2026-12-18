// ACES filmic (Narkowicz fit). Output is linear; the sRGB target applies the OETF.
[[vk::binding(0, 0)]] vk::SampledTexture2D<float4> gHdr;
float3 aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }
float4 main([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target { return float4(aces(gHdr.Sample(uv).rgb), 1.0); }
