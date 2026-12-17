#include "../Shaders/PBR.hlsli"
RWStructuredBuffer<float4> Results : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    float3 n = float3(0, 0, 1);
    Results[0] = float4(SRGBToLinear(0.5f.xxx), 1);
    Results[1] = float4(FresnelSchlick(1, 0.04f.xxx), 1);
    Results[2] = float4(FresnelSchlick(0, 0.04f.xxx), 1);
    Results[3] = float4(DirectBRDF(n, n, -n, 1.0f.xxx, 0, 0.5f), 1);
    Results[4] = float4(DirectBRDF(n, n, n, float3(1, 0, 0), 1, 0.5f), 1);
    Results[5] = float4(DistributionGGX(1, 0.1f), DistributionGGX(1, 0.9f),
                        DistributionGGX(0, 0), VisibilitySmith(0, 0, 0));
    Results[5].z = Hammersley(1, 16384).y;
    Results[5].w = Hammersley(3, 16384).y;
    Results[6] = float4(UnpackSurfaceF0(PackSurfaceF0(1.0f.xxx)), PackSurfaceF0(1.0f.xxx));
    Results[7] = float4(UnpackSurfaceF0(PackSurfaceF0(float3(0.04f, 0.5f, 0.9f))), 1);
    Results[8] = float4(DisplayColor(float3(-1, 0, 100)), 1);
    // White furnace: integrate outgoing radiance under a unit environment.
    // The BRDF must not create energy, including at grazing view angles.
    [loop] for (uint scenario = 0; scenario < 8; ++scenario) {
        float metallic = scenario & 1u;
        float roughness = (scenario & 2u) ? 0.9f : 0.35f;
        float3 v = (scenario & 4u) ? normalize(float3(1, 0, 0.1f)) : n;
        float3 integral = 0;
        float3 debugSum = 0;
        const uint count = 16384;
        [loop] for (uint i = 0; i < count; ++i) {
            float2 xi = Hammersley(i, count);
            float phi = 2.0f * PI * xi.y;
            float z = xi.x;
            float r = sqrt(1.0f - z * z);
            float3 l = float3(r * cos(phi), r * sin(phi), z);
            debugSum += float3(DistributionGGX(sqrt((1.0f+z)*0.5f), roughness) * VisibilitySmith(1,z,roughness) * z * 2.0f * PI, dot(n, SafeNormalize(v+l,n)), dot(n,l));
            integral += DirectBRDF(n, v, l, 1.0f.xxx, metallic, roughness);
        }
        Results[9 + scenario] = float4(integral.x * (2.0f * PI / float(count)), debugSum / float(count));
    }
}
