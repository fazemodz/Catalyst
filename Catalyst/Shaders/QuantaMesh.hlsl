#include "PBR.hlsli"
// ==========================================
// QUANTA MESH SHADER
// ==========================================

cbuffer GlobalBufferData : register(b0) {
    float4x4 viewProj;
    float4x4 lightSpaceMatrix;
    float3 lightDir;
    float lightIntensity;
    float3 cameraPos;
    float padding;
    float4 shadowParams;   // x: uv texel, y: world texel, z: enabled, w: spare
    float4 lightColor;
    float4 skyZenith;
    float4 skyHorizon;
    float4 environmentParams;
};

cbuffer MaterialConstants : register(b1) {
    float4 materialColor;
    float metallic;
    float roughness;
    uint albedoIndex;
    uint normalIndex;
    uint metallicIndex;
    uint roughnessIndex;
    float2 padding2;
};

cbuffer InstanceData : register(b2) {
    uint globalInstanceID;
};

struct ObjectData {
    float4x4 worldMatrix;
    float4 colorOverride;
    float3 center;
    float radius;
    uint indexCount;
    uint startIndexLocation;
    int baseVertexLocation;
    uint albedoIndex;
    uint normalIndex;
    uint metallicIndex;
    uint roughnessIndex;
    float roughnessScale;
    uint debugMeshletSize;
    float metallicScale;
    uint aoIndex;
    uint padding;
};

StructuredBuffer<ObjectData> ObjectBuffer : register(t0);
Texture2D BindlessTextures[1024] : register(t0, space1);
Texture2D ShadowMap : register(t7);
SamplerState LinearSampler : register(s0);
SamplerState EnvironmentSampler : register(s2);
// Comparison sampler: the hardware does the depth test and bilinear-filters the
// result, so one tap already returns a 2x2 average rather than a hard bit.
SamplerComparisonState ShadowSampler : register(s1);

struct VS_IN {
    float3 pos : POSITION;
    float4 color : COLOR;
    float2 uv : TEXCOORD;
    float2 normal : NORMAL;    // octahedral, see PackedVertex in Mesh.h
    float2 tangent : TANGENT;  // octahedral
};

// Unfolds the octahedral pair back into a unit vector.
float3 OctahedralDecode(float2 encoded) {
    float3 n = float3(encoded.x, encoded.y, 1.0f - abs(encoded.x) - abs(encoded.y));
    float fold = saturate(-n.z);
    n.x += (n.x >= 0.0f) ? -fold : fold;
    n.y += (n.y >= 0.0f) ? -fold : fold;
    return normalize(n);
}

struct PS_IN {
    float4 pos : SV_POSITION;
    float4 worldPos : POSITION;
    float4 color : COLOR;
    float2 uv : TEXCOORD;
    float3 normal : NORMAL;
    float3 tangent : TANGENT;
    nointerpolation uint instanceID : BLENDINDICES;
};

PS_IN VSMain(VS_IN input) {
    PS_IN output;

    ObjectData obj = ObjectBuffer[globalInstanceID & 0xFFFFu];

    float4 worldPos = mul(float4(input.pos, 1.0f), obj.worldMatrix);
    output.pos = mul(worldPos, viewProj);
    output.worldPos = worldPos;

    output.color = obj.colorOverride * materialColor;
    output.uv = input.uv;
    // Cofactor matrix gives inverse-transpose without a matrix inverse per vertex.
    float3x3 m = (float3x3)obj.worldMatrix;
    float3x3 cofactors = float3x3(cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]));
    float determinantSign = dot(m[0], cofactors[0]) < 0.0f ? -1.0f : 1.0f;
    output.normal = SafeNormalize(mul(OctahedralDecode(input.normal), cofactors) * determinantSign, float3(0, 1, 0));
    output.tangent = mul(OctahedralDecode(input.tangent), (float3x3)obj.worldMatrix);

    output.instanceID = globalInstanceID;

    return output;
}

// Percentage-closer filtering against the directional light's depth map.
// Returns 1 in full light, 0 in full shadow.
float ShadowCalculation(float3 worldPos, float3 normal) {
    float lit = 1.0f;

    if (shadowParams.z >= 0.5f) {
        // Normal-offset bias. Moving the lookup off the surface along its own
        // normal scales with how slanted the surface is relative to the light,
        // which clears acne at grazing angles without the peter-panning that a
        // large constant depth bias causes.
        float slant = saturate(1.0f - dot(normal, -normalize(lightDir)));
        float3 offsetPos = worldPos + normal * (shadowParams.y * (1.0f + 2.0f * slant));

        float4 lightClip = mul(float4(offsetPos, 1.0f), lightSpaceMatrix);
        float3 projected = (lightClip.w > 0.0f) ? (lightClip.xyz / lightClip.w) : float3(2.0f, 2.0f, 2.0f);

        // Outside the map there is nothing to be occluded by. The sampler's
        // white border answers "lit" anyway, but this keeps it explicit.
        bool inside = lightClip.w > 0.0f &&
                      abs(projected.x) <= 1.0f && abs(projected.y) <= 1.0f &&
                      projected.z >= 0.0f && projected.z <= 1.0f;

        if (inside) {
            float2 shadowUv = float2(projected.x * 0.5f + 0.5f, -projected.y * 0.5f + 0.5f);
            float compareDepth = projected.z;

            // 3x3 hardware-filtered taps, so a 6x6 effective kernel.
            float sum = 0.0f;
            [unroll]
            for (int y = -1; y <= 1; ++y) {
                [unroll]
                for (int x = -1; x <= 1; ++x) {
                    float2 offset = float2(x, y) * shadowParams.x;
                    sum += ShadowMap.SampleCmpLevelZero(ShadowSampler, shadowUv + offset, compareDepth);
                }
            }
            lit = sum / 9.0f;
        }
    }

    return lit;
}

// Target 1 is the raytracing G-buffer. Pipelines that bind a single render
// target simply discard it, so one shader serves both the plain and the
// G-buffer PSO variants.
struct PS_OUT {
    float4 color     : SV_TARGET0;
    float4 indirect  : SV_TARGET1;
    float4 gbuffer   : SV_TARGET2; // xyz: world normal * 0.5 + 0.5, w: roughness
    float4 worldPos  : SV_TARGET3; // xyz: world position (full float precision)
};

// Cheap integer hash spread over the colour wheel so neighbouring meshlets
// never land on the same hue.
float3 MeshletDebugColor(uint meshletIndex) {
    uint h = meshletIndex * 2654435761u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    const float hue = float(h & 0xFFFFu) / 65535.0f;
    const float3 phase = float3(0.0f, 2.0943951f, 4.1887902f);
    return saturate(0.55f + 0.45f * cos(6.2831853f * hue + phase));
}

float3 SampleEnvironment(float3 direction, float mip) {
    float3 tint = lerp(skyHorizon.rgb, skyZenith.rgb, saturate(direction.y * 0.5f + 0.5f));
    if (environmentParams.x < 0.0f) return max(tint, 0.0f);
    float2 uv = float2(atan2(direction.z, abs(direction.x) + abs(direction.z) < 1e-6f ? 1e-6f : direction.x) / (2.0f * PI) + 0.5f,
                       acos(clamp(direction.y, -1.0f, 1.0f)) / PI);
    return max(BindlessTextures[(uint)environmentParams.x].SampleLevel(EnvironmentSampler, uv,
        clamp(mip, 0.0f, environmentParams.y)).rgb * tint, 0.0f);
}

float3 EnvironmentLighting(float3 n, float3 v, float3 baseColor, float metallic, float roughness) {
    float3 f0 = lerp(0.04f.xxx, baseColor, metallic);
    float NoV = max(saturate(dot(n, v)), 1e-4f);
    float3 diffuse = 0.0f;
    float3 specular = 0.0f;
    const uint samples = 16;
    // Integrate the actual environment, using mip filtering to control variance.
    [loop] for (uint i = 0; i < samples; ++i) {
        float2 xi = Hammersley(i, samples);
        float phi = 2.0f * PI * xi.y;
        float3 l = ToWorld(float3(sqrt(xi.x) * cos(phi), sqrt(xi.x) * sin(phi), sqrt(1.0f - xi.x)), n);
        float3 h = SafeNormalize(v + l, n);
        diffuse += SampleEnvironment(l, max(environmentParams.y - 3.0f, 0.0f)) *
            (1.0f - FresnelSchlick(dot(v, h), f0)) * (1.0f - metallic) * baseColor;

        h = SampleGGX(xi, roughness, n);
        l = reflect(-v, h);
        float NoL = saturate(dot(n, l));
        float NoH = max(saturate(dot(n, h)), 1e-4f);
        float VoH = max(saturate(dot(v, h)), 1e-4f);
        if (NoL > 0.0f) {
            float pdf = DistributionGGX(NoH, roughness) * NoH / (4.0f * VoH);
            // Approximate equirectangular texel solid angle; poles are clamped by the sampler.
            float resolution = exp2(environmentParams.y);
            float mip = 0.5f * log2(max(resolution * resolution / (float(samples) * pdf * 4.0f * PI), 1.0f));
            float weight = 4.0f * VisibilitySmith(NoV, NoL, roughness) * NoL * VoH / NoH;
            specular += SampleEnvironment(l, mip) * FresnelSchlick(VoH, f0) * weight;
        }
    }
    float rayBlend = saturate(environmentParams.w) * (1.0f - roughness);
    return (diffuse + specular * (1.0f - rayBlend)) / float(samples);
}

PS_OUT PSMain(PS_IN input, uint primitiveId : SV_PrimitiveID) {
    ObjectData obj = ObjectBuffer[input.instanceID & 0xFFFFu];
    float4 albedo = BindlessTextures[obj.albedoIndex].Sample(LinearSampler, input.uv);
    albedo.rgb = SRGBToLinear(albedo.rgb) * input.color.rgb;
    albedo.a *= input.color.a;
    float3 normal = SafeNormalize(input.normal, float3(0, 1, 0));
    float3 tangent = SafeNormalize(input.tangent - normal * dot(input.tangent, normal), ToWorld(float3(1, 0, 0), normal));
    float3 bitangent = cross(normal, tangent);
    // Recover mirrored UV handedness; the packed mesh format has no tangent.w.
    float3 dpdx = ddx(input.worldPos.xyz), dpdy = ddy(input.worldPos.xyz);
    float2 duvdx = ddx(input.uv), duvdy = ddy(input.uv);
    float uvDet = duvdx.x * duvdy.y - duvdx.y * duvdy.x;
    float3 uvBitangent = (dpdy * duvdx.x - dpdx * duvdy.x) * (uvDet < 0.0f ? -1.0f : 1.0f);
    if (abs(uvDet) > 1e-8f && dot(bitangent, uvBitangent) < 0.0f) bitangent = -bitangent;
    float3 sampledNormal = BindlessTextures[obj.normalIndex].Sample(LinearSampler, input.uv).xyz * 2.0f - 1.0f;
    float3 shadingNormal = SafeNormalize(mul(sampledNormal, float3x3(tangent, bitangent, normal)), normal);
    float roughnessValue = clamp(BindlessTextures[obj.roughnessIndex].Sample(LinearSampler, input.uv).r * obj.roughnessScale, 0.045f, 1.0f);
    float metallicValue = saturate(BindlessTextures[obj.metallicIndex].Sample(LinearSampler, input.uv).r * obj.metallicScale);
    float ao = saturate(BindlessTextures[obj.aoIndex].Sample(LinearSampler, input.uv).r);
    float3 viewDir = SafeNormalize(cameraPos - input.worldPos.xyz, shadingNormal);
    float diff = saturate(dot(shadingNormal, -lightDir));
    float3 direct = DirectBRDF(shadingNormal, viewDir, -lightDir, albedo.rgb, metallicValue, roughnessValue) *
        max(lightIntensity, 0.0f) * lightColor.rgb * ShadowCalculation(input.worldPos.xyz, normal);
    float3 indirect = EnvironmentLighting(shadingNormal, viewDir, albedo.rgb, metallicValue, roughnessValue) * ao;
    if (obj.debugMeshletSize > 0) {
        direct = MeshletDebugColor(input.instanceID >> 16) * (0.45f + 0.55f * diff);
        indirect = 0.0f;
    }
    PS_OUT output;
    output.color = float4(environmentParams.z > 0.5f ? direct : DisplayColor(direct + indirect), albedo.a);
    output.indirect = float4(indirect, 1.0f);
    output.gbuffer = float4(shadingNormal * 0.5f + 0.5f, roughnessValue);
    output.worldPos = float4(input.worldPos.xyz, PackSurfaceF0(lerp(0.04f.xxx, albedo.rgb, metallicValue)));
    return output;
}
