#include "PBR.hlsli"
// Hardware raytracing via DXR 1.1 inline RayQuery.
//
// Reads the raster G-buffer (depth + world normal/roughness), traces one shadow
// ray and one reflection ray per pixel, and writes two screen-space targets that
// the post-process composite folds into the lit image.
//
// Requires shader model 6.5, so this is the one shader the engine does not
// compile at runtime with FXC. Rebuild it with:
//   dxc -T cs_6_5 -E CSMain Shaders/Raytrace.hlsl -Fo Shaders/Raytrace.cso

struct InstanceShading {
    float3 baseColor;
    float  reflectivity;
    uint   vertexBufferIndex;   // slots into MeshBuffers[]
    uint   indexBufferIndex;
    uint2  padding;
};

// Vertex is { float3 position; float4 color; float2 uv; float3 normal; float3 tangent; }
static const uint kVertexStride = 32;
static const uint kVertexNormalOffset = 24;

RaytracingAccelerationStructure Scene    : register(t0);
Texture2D<float4>               Environment : register(t1);
SamplerState EnvironmentSampler : register(s0);
Texture2D<float4>               GBuffer  : register(t2); // xyz: normal*0.5+0.5, w: roughness
Texture2D<float4>               Positions : register(t3); // xyz: world position, w: 1 where geometry was drawn
StructuredBuffer<InstanceShading> Instances : register(t4);

// Bindless mesh geometry: two raw buffers per mesh (vertices then indices), so a
// reflection hit can read the triangle it actually landed on.
ByteAddressBuffer MeshBuffers[] : register(t0, space1);

RWTexture2D<float>  ShadowMask  : register(u0);
RWTexture2D<float4> Reflections : register(u1);

cbuffer RayConstants : register(b0) {
    float4x4 invViewProj;
    float4   cameraPos;          // xyz
    float4   lightDir;           // xyz normalised, w: surface bias
    float4   outputSize;         // xy: pixels, z: reflection max distance, w: reflection intensity
    float4   skyZenith;          // rgb
    float4   skyHorizon;         // rgb
    float4   aoParams;           // x: radius, y: sample count, z: strength, w: enabled
    float4   shadowParams;       // x: softness, y: sample count, z: shadows on, w: reflections on
    float4   lightColor; // rgb: linear tint, w: intensity
};

// Cheap integer hash, used to decorrelate the ambient-occlusion sample
// directions per pixel. The seed deliberately does not include a frame counter:
// a stable pattern is far less distracting than one that boils frame to frame.
uint HashUint(uint value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

float NextRandom(inout uint state) {
    state = HashUint(state);
    return float(state & 0x00FFFFFFu) / float(0x01000000u);
}

// Cosine-weighted direction in the hemisphere around `normal`, which matches the
// cosine term in the occlusion integral so no extra weighting is needed.
float3 CosineHemisphere(float3 normal, float u1, float u2) {
    const float radius = sqrt(u1);
    const float phi    = 6.28318530718f * u2;

    const float3 helper  = abs(normal.x) > 0.9f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 tangent = normalize(cross(normal, helper));
    const float3 bitan   = cross(normal, tangent);

    return normalize(tangent * (radius * cos(phi)) +
                     bitan   * (radius * sin(phi)) +
                     normal  * sqrt(max(0.0f, 1.0f - u1)));
}

// Vogel (sunflower) disk. Uniform random sampling clumps badly at low sample
// counts, which is what made the penumbra grainy; this spreads the samples
// evenly and the per-pixel `rotation` decorrelates neighbours so whatever error
// is left is high frequency and averages out under a small blur.
float2 VogelDisk(uint sampleIndex, uint sampleCount, float rotation) {
    const float goldenAngle = 2.39996322973f;
    const float radius = sqrt((float(sampleIndex) + 0.5f) / float(sampleCount));
    const float theta  = float(sampleIndex) * goldenAngle + rotation;
    return float2(radius * cos(theta), radius * sin(theta));
}

float3 SampleSky(float3 direction) {
    const float t = saturate(direction.y * 0.5f + 0.5f);
    float3 tint = lerp(skyHorizon.rgb, skyZenith.rgb, t);
    if (skyZenith.w < 0.5f) return tint;
    float2 uv = float2(atan2(direction.z, abs(direction.x) + abs(direction.z) < 1e-6f ? 1e-6f : direction.x) / (2.0f * PI) + 0.5f,
        acos(clamp(direction.y, -1.0f, 1.0f)) / PI);
    return max(Environment.SampleLevel(EnvironmentSampler, uv, 0).rgb * tint, 0.0f);
}

// World position comes straight from the raster pass. Reconstructing it from
// the depth buffer was not viable: with a 0.1..5000 depth range the error is
// larger than any ray bias that still lets contact shadows land.
bool LoadWorldPosition(uint2 pixel, out float3 worldPosition) {
    const float4 stored = Positions.Load(int3(pixel, 0));
    worldPosition = stored.xyz;
    return stored.w > 0.5f; // w == 0 means the raster pass never wrote this pixel
}

// Decode the actual PackedVertex layout used by Mesh.cpp (SNORM16 octahedral).
float3 LoadPackedNormal(uint bufferIndex, uint vertexIndex) {
    uint bits = MeshBuffers[NonUniformResourceIndex(bufferIndex)].Load(vertexIndex * kVertexStride + kVertexNormalOffset);
    float2 e = max(float2(int(bits << 16) >> 16, int(bits) >> 16) / 32767.0f, -1.0f);
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    float fold = saturate(-n.z);
    n.xy += float2(n.x >= 0.0f ? -fold : fold, n.y >= 0.0f ? -fold : fold);
    return SafeNormalize(n, float3(0, 1, 0));
}

float3 LoadHitNormal(uint vertexBufferIndex, uint indexBufferIndex, uint primitiveIndex,
                     float2 barycentrics, float3x4 worldToObject) {
    uint3 indices = MeshBuffers[NonUniformResourceIndex(indexBufferIndex)].Load3(primitiveIndex * 12);
    float3 objectNormal = LoadPackedNormal(vertexBufferIndex, indices.x) * (1.0f - barycentrics.x - barycentrics.y) +
        LoadPackedNormal(vertexBufferIndex, indices.y) * barycentrics.x + LoadPackedNormal(vertexBufferIndex, indices.z) * barycentrics.y;
    return SafeNormalize(mul(objectNormal, (float3x3)worldToObject), float3(0, 1, 0));
}

bool TraceOccluded(float3 origin, float3 direction, float minDistance, float maxDistance) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = direction;
    ray.TMin      = minDistance;
    ray.TMax      = maxDistance;

    // Any hit occludes, so the search can stop at the first one.
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
    while (query.Proceed()) {}
    return query.CommittedStatus() != COMMITTED_NOTHING;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 threadId : SV_DispatchThreadID) {
    const uint2 pixel = threadId.xy;
    if (pixel.x >= (uint)outputSize.x || pixel.y >= (uint)outputSize.y) {
        return;
    }

    float3 worldPosition;
    if (!LoadWorldPosition(pixel, worldPosition)) {
        // Sky: fully lit, nothing to reflect onto.
        ShadowMask[pixel]  = 1.0f;
        Reflections[pixel] = float4(0.0f, 0.0f, 0.0f, 1.0f); // alpha = ambient occlusion
        return;
    }

    const float4 packedNormal = GBuffer.Load(int3(pixel, 0));
    const float3 normal       = normalize(packedNormal.xyz * 2.0f - 1.0f);
    const float  roughness    = saturate(packedNormal.w);

    // ---- shadow ray --------------------------------------------------------
    // World position comes back from a depth buffer with a 0.1..5000 range, so
    // its absolute error grows with distance. A fixed offset is nowhere near
    // enough to escape the surface - scale the bias by the view distance and
    // start the ray there as well.
    const float surfaceBias = lightDir.w;

    const float3 toLight = normalize(-lightDir.xyz);
    const float  nDotL   = dot(normal, toLight);

    // Soften the terminator rather than cutting it off: a hard nDotL <= 0 test
    // leaves a visible stair-stepped line along curved surfaces.
    const float facing = smoothstep(0.0f, 0.25f, nDotL);

    float shadow = 1.0f;   // fully lit when shadow tracing is switched off
    if (shadowParams.z > 0.5f && facing > 0.0f) {
        shadow = 0.0f;
        const float3 origin = worldPosition + normal * surfaceBias;
        const uint  shadowSamples = (uint)max(1.0f, shadowParams.y);
        const float softness      = max(0.0f, shadowParams.x);

        if (shadowSamples == 1 || softness <= 0.0001f) {
            shadow = TraceOccluded(origin, toLight, surfaceBias, 1e4f) ? 0.0f : 1.0f;
        } else {
            // Basis around the light direction so samples spread across its disk.
            const float3 helper  = abs(toLight.x) > 0.9f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
            const float3 tangent = normalize(cross(toLight, helper));
            const float3 bitan   = cross(toLight, tangent);

            uint randomState = HashUint(pixel.x * 0x9E3779B9u ^ pixel.y * 0x85EBCA6Bu);
            const float rotation = NextRandom(randomState) * 6.28318530718f;

            uint lit = 0;
            for (uint sampleIndex = 0; sampleIndex < shadowSamples; ++sampleIndex) {
                const float2 disk = VogelDisk(sampleIndex, shadowSamples, rotation) * softness;
                const float3 direction = normalize(toLight + tangent * disk.x + bitan * disk.y);
                if (!TraceOccluded(origin, direction, surfaceBias, 1e4f)) {
                    ++lit;
                }
            }
            shadow = float(lit) / float(shadowSamples);
        }
        // No extra cosine term: the BRDF already accounts for surface facing.
    }
    ShadowMask[pixel] = shadow;

    // ---- reflection radiance: GGX importance samples with Fresnel weighting --
    float3 reflectedColor = 0.0f;
    float blend = shadowParams.w > 0.5f ? (1.0f - roughness) * saturate(outputSize.w) : 0.0f;
    if (blend > 0.0f) {
        float3 v = SafeNormalize(cameraPos.xyz - worldPosition, normal);
        float NoV = max(saturate(dot(normal, v)), 1e-4f);
        float3 f0 = UnpackSurfaceF0(Positions.Load(int3(pixel, 0)).w);
        const uint reflectionSamples = 4;
        [loop] for (uint i = 0; i < reflectionSamples; ++i) {
            float3 h = SampleGGX(Hammersley(i, reflectionSamples), roughness, normal);
            float3 l = reflect(-v, h);
            float NoL = saturate(dot(normal, l));
            if (NoL <= 0.0f) continue;
            RayDesc ray;
            ray.Origin = worldPosition + normal * surfaceBias;
            ray.Direction = l;
            ray.TMin = surfaceBias;
            ray.TMax = outputSize.z;
            RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
            query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
            while (query.Proceed()) {}
            float3 radiance = SampleSky(l);
            if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
                InstanceShading hit = Instances[query.CommittedInstanceID()];
                float3 hitPosition = ray.Origin + l * query.CommittedRayT();
                float3 hitNormal = LoadHitNormal(hit.vertexBufferIndex, hit.indexBufferIndex,
                    query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), query.CommittedWorldToObject3x4());
                if (dot(hitNormal, -l) < 0.0f) hitNormal = -hitNormal;
                bool blocked = TraceOccluded(hitPosition + hitNormal * surfaceBias, toLight, surfaceBias, 1e4f);
                radiance = DirectBRDF(hitNormal, -l, toLight, hit.baseColor, saturate(hit.reflectivity), 0.5f) *
                    lightColor.rgb * lightColor.w * (blocked ? 0.0f : 1.0f);
                radiance += hit.baseColor * (1.0f - saturate(hit.reflectivity)) * SampleSky(hitNormal);
            }
            float NoH = max(saturate(dot(normal, h)), 1e-4f);
            float VoH = max(saturate(dot(v, h)), 1e-4f);
            reflectedColor += radiance * FresnelSchlick(VoH, f0) *
                (4.0f * VisibilitySmith(NoV, NoL, roughness) * NoL * VoH / NoH);
        }
        reflectedColor *= blend / float(reflectionSamples);
    }

    // ---- ambient occlusion -------------------------------------------------
    // Short cosine-weighted rays around the normal. Packed into the alpha of the
    // reflection target so no third render target is needed; the composite
    // blurs it on the way in to hide the sampling noise.
    float ambientOcclusion = 1.0f;
    const uint aoSamples = (uint)max(1.0f, aoParams.y);
    if (aoParams.w > 0.5f && aoParams.z > 0.001f && aoParams.x > 0.0f) {
        uint randomState = HashUint(pixel.x * 73856093u ^ pixel.y * 19349663u);
        const float jitter = NextRandom(randomState);
        uint occluded = 0;
        for (uint sampleIndex = 0; sampleIndex < aoSamples; ++sampleIndex) {
            // Stratified in u1 so the samples cover the hemisphere evenly
            // instead of clumping the way pure random pairs do.
            const float u1 = frac((float(sampleIndex) + jitter) / float(aoSamples));
            const float u2 = NextRandom(randomState);
            const float3 sampleDirection = CosineHemisphere(normal, u1, u2);
            if (TraceOccluded(worldPosition + normal * surfaceBias, sampleDirection,
                              surfaceBias, aoParams.x)) {
                ++occluded;
            }
        }
        ambientOcclusion = 1.0f - (float(occluded) / float(aoSamples));
    }

    Reflections[pixel] = float4(reflectedColor, ambientOcclusion);
}
