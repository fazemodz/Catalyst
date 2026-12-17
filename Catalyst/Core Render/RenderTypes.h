#pragma once
#include <directxmath.h>
#include <cstdint>

// Used by the Shadow & Preview Passes
struct ConstantBufferData {
    DirectX::XMMATRIX wvpMatrix;
    DirectX::XMMATRIX worldMatrix;
    DirectX::XMMATRIX lightSpaceMatrix; 
    DirectX::XMFLOAT4 colorOverride;
    DirectX::XMFLOAT3 lightDir;
    float lightIntensity;
    DirectX::XMFLOAT3 cameraPos;
    float visualizationMode;
    float metallicFactor;
    float roughnessFactor;
    float enableReflections;
    float padding; 
};

// --- QUANTA MESH DATA ---

// The massive array sent to the GPU Compute Shader
struct ObjectData {
    DirectX::XMMATRIX worldMatrix;
    DirectX::XMFLOAT4 colorOverride;
    DirectX::XMFLOAT3 center;
    float radius;
    uint32_t indexCount;
    uint32_t startIndexLocation;
    int32_t baseVertexLocation;
    uint32_t albedoIndex;
    uint32_t normalIndex;
    uint32_t metallicIndex;
    uint32_t roughnessIndex;
    float roughnessScale;   // multiplies the sampled roughness; 1 = fully rough
    uint32_t debugMeshletSize;  // triangles per meshlet, or 0 for normal shading
    float metallicScale;
    uint32_t aoIndex;
    uint32_t padding;
};

// Material-specific data (The "Unreal-style" property block)
struct MaterialConstants {
    DirectX::XMFLOAT4 materialColor;
    float metallic;
    float roughness;
    uint32_t albedoIndex;
    uint32_t normalIndex;
    uint32_t metallicIndex;
    uint32_t roughnessIndex;
    DirectX::XMFLOAT4 padding;
};

// Global environment data for the Quanta graphics pass
struct GlobalBufferData {
    DirectX::XMMATRIX viewProj;
    DirectX::XMMATRIX lightSpaceMatrix;
    DirectX::XMFLOAT3 lightDir;
    float lightIntensity;
    DirectX::XMFLOAT3 cameraPos;
    float padding;

    // x: one shadow texel in UV, for spreading the PCF taps.
    // y: one shadow texel in world units, which is the scale the normal-offset
    //    bias has to work in to kill acne without detaching contact shadows.
    // z: 1 when a shadow map is bound, 0 to skip sampling entirely.
    // w: spare.
    DirectX::XMFLOAT4 shadowParams;
    DirectX::XMFLOAT4 lightColor;
    DirectX::XMFLOAT4 skyZenith;
    DirectX::XMFLOAT4 skyHorizon;
    // x: HDR descriptor (-1 for gradient), y: max mip, z: HDR output, w: DXR reflection blend
    DirectX::XMFLOAT4 environmentParams;
};

static_assert(sizeof(ObjectData) == 144, "ObjectData must match both Quanta shaders");
static_assert(sizeof(GlobalBufferData) == 240, "GlobalBufferData must match QuantaMesh.hlsl");

// The exact structure DirectX 12 expects inside an ExecuteIndirect buffer
struct DrawIndexedArgs {
    uint32_t IndexCountPerInstance;
    uint32_t InstanceCount;
    uint32_t StartIndexLocation;
    int32_t BaseVertexLocation;
    uint32_t StartInstanceLocation;
};
