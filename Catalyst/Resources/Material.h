#pragma once
#include <DirectXMath.h>
#include <filesystem>
#include <string>

#include "../Scene/AssetDatabase.h"

class Texture;

class Material {
public:
    std::string name;
    std::wstring sourcePath;
    std::filesystem::file_time_type lastWriteTime{};

    DirectX::XMFLOAT4 baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 0.0f;
    float roughnessFactor = 1.0f;

    // Linked texture paths, relative to the material file.
    std::string albedoPath;
    std::string normalPath;
    std::string roughnessPath;
    std::string metallicPath;

    // GUIDs of the linked textures as last loaded. On load a GUID that still
    // resolves overrides its path, so moving either file keeps the link.
    AssetGuid albedoGuid;
    AssetGuid normalGuid;
    AssetGuid roughnessGuid;
    AssetGuid metallicGuid;

    Texture* albedoTexture = nullptr;
    Texture* normalTexture = nullptr;
    Texture* roughnessTexture = nullptr;
    Texture* metallicTexture = nullptr;

    bool LoadFromFile(const std::wstring& filepath);
    bool SaveToFile(const std::wstring& filepath) const;

    std::wstring ResolveLinkedTexturePath(const std::string& linkedPath) const;
};
