#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include "../Resources/Material.h"

using Microsoft::WRL::ComPtr;
static void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
static void HR(HRESULT result) { Check(SUCCEEDED(result), "Direct3D operation failed"); }
static bool Near(float a, float b, float tolerance = 0.0001f) { return std::abs(a - b) <= tolerance; }

int main() {
    try {
        const auto path = std::filesystem::temp_directory_path() / "catalyst-lighting-test.catalystmat";
        Material original;
        original.metallicFactor = 0.75f;
        original.roughnessFactor = 0.23f;
        original.metallicPath = "textures/metal mask.png";
        original.baseColor = {0.1f, 0.2f, 0.3f, 1.0f};
        Check(original.SaveToFile(path.wstring()), "Material save failed");
        Material loaded;
        Check(loaded.LoadFromFile(path.wstring()), "Material load failed");
        Check(Near(loaded.metallicFactor, 0.75f) && Near(loaded.roughnessFactor, 0.23f), "PBR factors lost on save/reload");
        Check(loaded.metallicPath == original.metallicPath && Near(loaded.baseColor.y, 0.2f), "Material texture/color roundtrip failed");
        { std::ofstream file(path); file << R"({"version":2,"textures":{"roughness":"rough.png"}})"; }
        Check(loaded.LoadFromFile(path.wstring()), "Legacy material rejected");
        Check(loaded.metallicFactor == 0 && loaded.roughnessFactor == 1 && loaded.metallicPath.empty(), "Legacy defaults or reload reset failed");
        { std::ofstream file(path); file << R"({"metallicFactor":-2,"roughnessFactor":5})"; }
        Check(loaded.LoadFromFile(path.wstring()) && loaded.metallicFactor == 0 && loaded.roughnessFactor == 1, "Material factors were not clamped");
        { std::ofstream file(path); file << "not json"; }
        Check(!loaded.LoadFromFile(path.wstring()), "Invalid material accepted");
        std::filesystem::remove(path);
        std::cout << "Material persistence and compatibility checks passed.\n";

        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &device, nullptr, &context));
        ComPtr<ID3DBlob> shader, errors;
        HRESULT compiled = D3DCompileFromFile(L"Tests/LightingMath.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            "CSMain", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
        if (errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer());
        HR(compiled);
        ComPtr<ID3D11ComputeShader> compute;
        HR(device->CreateComputeShader(shader->GetBufferPointer(), shader->GetBufferSize(), nullptr, &compute));
        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = 17 * 16;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = 16;
        ComPtr<ID3D11Buffer> result, staging;
        HR(device->CreateBuffer(&desc, nullptr, &result));
        ComPtr<ID3D11UnorderedAccessView> uav;
        HR(device->CreateUnorderedAccessView(result.Get(), nullptr, &uav));
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        HR(device->CreateBuffer(&desc, nullptr, &staging));
        auto* view = uav.Get();
        context->CSSetUnorderedAccessViews(0, 1, &view, nullptr);
        context->CSSetShader(compute.Get(), nullptr, 0);
        context->Dispatch(1, 1, 1);
        context->CopyResource(staging.Get(), result.Get());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        HR(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        const auto* values = static_cast<const DirectX::XMFLOAT4*>(mapped.pData);
        for (int i = 0; i < 17; ++i) {
            Check(std::isfinite(values[i].x) && std::isfinite(values[i].y) && std::isfinite(values[i].z) && std::isfinite(values[i].w), "Non-finite lighting output");
        }
        for (int i = 0; i < 9; ++i) std::cout << "Result " << i << ": " << values[i].x << ", " << values[i].y << ", " << values[i].z << ", " << values[i].w << "\n";
        Check(Near(values[0].x, 0.214041f), "sRGB conversion failed");
        Check(Near(values[1].x, 0.04f) && Near(values[2].x, 1), "Fresnel endpoints failed");
        Check(values[3].x == 0, "Back-facing surface receives direct light");
        Check(values[4].x > 0 && values[4].y == 0 && values[4].z == 0, "Metal has white specular or diffuse leakage");
        Check(values[5].x > values[5].y * 100, "Roughness does not broaden highlights");
        Check(values[6].x == 1 && values[6].y == 1 && values[6].z == 1 && values[6].w == 16777216, "F0 white endpoint packing failed");
        Check(Near(values[7].x, 0.04f, 1.0f / 255) && Near(values[7].y, 0.5f, 1.0f / 255), "F0 material packing failed");
        Check(values[8].x == 0 && values[8].y == 0 && values[8].z <= 1, "Display transform range failed");
        for (int i = 9; i < 17; ++i) {
            std::cout << "White furnace " << i - 9 << ": " << values[i].x << ", " << values[i].y << ", " << values[i].z << ", " << values[i].w << '\n';
            Check(values[i].x > 0 && values[i].x <= 1.025f, "BRDF creates energy in white furnace");
        }
        context->Unmap(staging.Get(), 0);
        std::cout << "All lighting shader checks passed on WARP.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
