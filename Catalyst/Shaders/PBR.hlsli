#ifndef CATALYST_PBR_HLSLI
#define CATALYST_PBR_HLSLI

// Cook-Torrance GGX / Smith visibility / Schlick Fresnel.
// Reference: https://google.github.io/filament/main/filament.html
static const float PI = 3.14159265359f;

float3 SafeNormalize(float3 v, float3 fallback) {
    float lengthSquared = dot(v, v);
    return lengthSquared > 1e-12f ? v * rsqrt(max(lengthSquared, 1e-12f)) : fallback;
}

float3 SRGBToLinear(float3 c) {
    return lerp(pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f), c / 12.92f, c <= 0.04045f);
}

float3 DisplayColor(float3 hdr) {
    hdr = max(hdr, 0.0f);
    float3 c = saturate((hdr * (2.51f * hdr + 0.03f)) / (hdr * (2.43f * hdr + 0.59f) + 0.14f));
    return lerp(1.055f * pow(c, 1.0f / 2.4f) - 0.055f, 12.92f * c, c <= 0.0031308f);
}

float3 FresnelSchlick(float cosine, float3 f0) {
    return f0 + (1.0f - f0) * pow(1.0f - saturate(cosine), 5.0f);
}

float DistributionGGX(float NoH, float roughness) {
    float a = max(roughness * roughness, 0.002025f);
    float a2 = a * a;
    float d = NoH * NoH * (a2 - 1.0f) + 1.0f;
    return a2 / max(PI * d * d, 1e-12f);
}

float VisibilitySmith(float NoV, float NoL, float roughness) {
    float a = max(roughness * roughness, 0.002025f);
    float a2 = a * a;
    float gv = NoL * sqrt(NoV * NoV * (1.0f - a2) + a2);
    float gl = NoV * sqrt(NoL * NoL * (1.0f - a2) + a2);
    return 0.5f / max(gv + gl, 1e-6f);
}

float3 DirectBRDF(float3 n, float3 v, float3 l, float3 baseColor, float metallic, float roughness) {
    float NoL = saturate(dot(n, l));
    float NoV = max(saturate(dot(n, v)), 1e-4f);
    float3 h = SafeNormalize(v + l, n);
    float3 f = FresnelSchlick(dot(v, h), lerp(0.04f.xxx, baseColor, metallic));
    float3 diffuse = (1.0f - f) * (1.0f - metallic) * baseColor / PI;
    float3 specular = DistributionGGX(saturate(dot(n, h)), roughness) * VisibilitySmith(NoV, NoL, roughness) * f;
    return (diffuse + specular) * NoL;
}

float3 ToWorld(float3 local, float3 n) {
    float3 helper = abs(n.z) < 0.999f ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 t = normalize(cross(helper, n));
    return t * local.x + cross(n, t) * local.y + n * local.z;
}

float2 Hammersley(uint i, uint count) {
    return float2((float(i) + 0.5f) / float(count), float(uint(reversebits(i))) * 2.3283064365386963e-10f);
}

float3 SampleGGX(float2 xi, float roughness, float3 n) {
    float a = max(roughness * roughness, 0.002025f);
    float cosTheta = sqrt((1.0f - xi.y) / (1.0f + (a * a - 1.0f) * xi.y));
    float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    float phi = 2.0f * PI * xi.x;
    return ToWorld(float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta), n);
}

// F0 RGB8 + 1 fits exactly in R32_FLOAT, including the all-white endpoint.
// Zero is reserved for background pixels in the world-position target.
float PackSurfaceF0(float3 f0) {
    uint3 c = (uint3)round(saturate(f0) * 255.0f);
    return float(c.x | (c.y << 8) | (c.z << 16)) + 1.0f;
}
float3 UnpackSurfaceF0(float stored) {
    uint c = (uint)(stored - 1.0f);
    return float3(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u) / 255.0f;
}

#endif
