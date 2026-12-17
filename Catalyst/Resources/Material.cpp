#include "Material.h"
#include "Json.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <regex>
#include <sstream>

namespace fs = std::filesystem;

namespace {

std::string UnescapeJsonString(const std::string& value) {
    std::string unescaped;
    unescaped.reserve(value.size());

    bool escaped = false;
    for (char ch : value) {
        if (!escaped) {
            if (ch == '\\') {
                escaped = true;
            } else {
                unescaped += ch;
            }
            continue;
        }

        switch (ch) {
        case '\\':
            unescaped += '\\';
            break;
        case '"':
            unescaped += '"';
            break;
        case 'n':
            unescaped += '\n';
            break;
        case 'r':
            unescaped += '\r';
            break;
        case 't':
            unescaped += '\t';
            break;
        default:
            unescaped += ch;
            break;
        }

        escaped = false;
    }

    if (escaped) {
        unescaped += '\\';
    }

    return unescaped;
}

std::string ExtractJsonString(const std::string& content, const char* key) {
    const std::regex pattern(
        std::string("\"") + key + "\"\\s*:\\s*\"((?:\\\\.|[^\"])*)\"",
        std::regex_constants::icase);
    std::smatch match;
    if (!std::regex_search(content, match, pattern) || match.size() < 2) {
        return "";
    }

    return UnescapeJsonString(match[1].str());
}

bool ExtractJsonFloat4(const std::string& content, const char* key, DirectX::XMFLOAT4& outValue) {
    const std::string numberPattern = R"((-?(?:(?:\d+\.?\d*)|(?:\.\d+))(?:[eE][+-]?\d+)?))";
    const std::regex pattern(
        std::string("\"") + key + "\"\\s*:\\s*\\[\\s*" +
        numberPattern + "\\s*,\\s*" +
        numberPattern + "\\s*,\\s*" +
        numberPattern + "\\s*,\\s*" +
        numberPattern + "\\s*\\]",
        std::regex_constants::icase);

    std::smatch match;
    if (!std::regex_search(content, match, pattern) || match.size() < 5) {
        return false;
    }

    try {
        outValue = {
            std::stof(match[1].str()),
            std::stof(match[2].str()),
            std::stof(match[3].str()),
            std::stof(match[4].str())
        };
        return true;
    } catch (...) {
        return false;
    }
}

std::string NormalizeLinkedPath(const std::string& path) {
    std::string normalized = path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    return normalized;
}

// Points `linkedPath` at wherever the texture with `guid` lives now, relative
// to the material's folder. Leaves the path alone if the GUID is unknown.
void RelinkByGuid(const AssetGuid& guid, const fs::path& materialFolder, std::string& linkedPath) {
    if (!guid.IsValid()) {
        return;
    }
    const std::wstring currentPath = AssetDatabase::Get().PathForGuid(guid);
    if (currentPath.empty()) {
        return;
    }
    try {
        std::error_code ec;
        const fs::path relative = fs::relative(fs::path(currentPath), materialFolder, ec);
        if (!ec && !relative.empty()) {
            linkedPath = relative.generic_string();
        }
    } catch (...) {
        // Unrepresentable in the narrow path string; keep the stored path.
    }
}

// GUID to save for a linked texture: looked up from the path when the file is
// in the project, otherwise whatever was loaded, so a GUID is never dropped
// just because the texture is missing right now.
std::string LinkedTextureGuid(const std::string& linkedPath, const AssetGuid& loadedGuid, const fs::path& materialFolder) {
    if (linkedPath.empty()) {
        return "";
    }
    AssetGuid guid;
    try {
        const fs::path linked(linkedPath);
        const fs::path resolved = linked.is_absolute() ? linked : materialFolder / linked;
        guid = AssetDatabase::Get().GuidForPath(resolved.lexically_normal().wstring());
    } catch (...) {
    }
    return (guid.IsValid() ? guid : loadedGuid).ToString();
}
}

bool Material::LoadFromFile(const std::wstring& filepath) {
    sourcePath = filepath;
    name = fs::path(filepath).stem().string();
    baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
    albedoPath.clear();
    normalPath.clear();
    roughnessPath.clear();
    metallicPath.clear();
    albedoGuid = {};
    normalGuid = {};
    roughnessGuid = {};
    metallicGuid = {};
    metallicFactor = 0.0f;
    roughnessFactor = 1.0f;
    albedoTexture = nullptr;
    normalTexture = nullptr;
    roughnessTexture = nullptr;
    metallicTexture = nullptr;

    std::ifstream file(fs::path(filepath), std::ios::binary);
    if (!file.is_open()) {
        return false;
    }

    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Json::Value root;
    if (!Json::Parser(content).Parse(root) || root.type != Json::ValueType::Object) return false;
    auto factor = [&](const char* key, float fallback) {
        float value = Json::GetNumber(root, key, fallback);
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    metallicFactor = factor("metallicFactor", 0.0f);
    roughnessFactor = factor("roughnessFactor", 1.0f);
    DirectX::XMFLOAT4 parsedBaseColor;
    if (ExtractJsonFloat4(content, "baseColor", parsedBaseColor) ||
        ExtractJsonFloat4(content, "color", parsedBaseColor)) {
        baseColor = parsedBaseColor;
    }
    albedoPath = NormalizeLinkedPath(ExtractJsonString(content, "albedo"));
    normalPath = NormalizeLinkedPath(ExtractJsonString(content, "normal"));
    roughnessPath = NormalizeLinkedPath(ExtractJsonString(content, "roughness"));
    metallicPath = NormalizeLinkedPath(ExtractJsonString(content, "metallic"));

    albedoGuid = AssetGuid::Parse(ExtractJsonString(content, "albedoGuid"));
    normalGuid = AssetGuid::Parse(ExtractJsonString(content, "normalGuid"));
    roughnessGuid = AssetGuid::Parse(ExtractJsonString(content, "roughnessGuid"));
    metallicGuid = AssetGuid::Parse(ExtractJsonString(content, "metallicGuid"));
    const fs::path materialFolder = fs::path(filepath).parent_path();
    RelinkByGuid(albedoGuid, materialFolder, albedoPath);
    RelinkByGuid(normalGuid, materialFolder, normalPath);
    RelinkByGuid(roughnessGuid, materialFolder, roughnessPath);
    RelinkByGuid(metallicGuid, materialFolder, metallicPath);

    std::error_code ec;
    lastWriteTime = fs::last_write_time(filepath, ec);
    if (ec) {
        lastWriteTime = {};
    }

    return true;
}

bool Material::SaveToFile(const std::wstring& filepath) const {
    std::error_code ec;
    fs::create_directories(fs::path(filepath).parent_path(), ec);

    std::ofstream file(fs::path(filepath), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }

    file << "{\n";
    file << "  \"type\": \"CatalystMaterial\",\n";
    file << "  \"version\": 4,\n";
    file << "  \"baseColor\": [" << baseColor.x << ", " << baseColor.y << ", " << baseColor.z << ", " << baseColor.w << "],\n";
    file << "  \"metallicFactor\": " << metallicFactor << ",\n";
    file << "  \"roughnessFactor\": " << roughnessFactor << ",\n";
    file << "  \"textures\": {\n";
    file << "    \"albedo\": \"" << Json::Escape(NormalizeLinkedPath(albedoPath)) << "\",\n";
    file << "    \"normal\": \"" << Json::Escape(NormalizeLinkedPath(normalPath)) << "\",\n";
    file << "    \"metallic\": \"" << Json::Escape(NormalizeLinkedPath(metallicPath)) << "\",\n";
    file << "    \"roughness\": \"" << Json::Escape(NormalizeLinkedPath(roughnessPath)) << "\",\n";
    const fs::path materialFolder = fs::path(filepath).parent_path();
    file << "    \"albedoGuid\": \"" << LinkedTextureGuid(albedoPath, albedoGuid, materialFolder) << "\",\n";
    file << "    \"normalGuid\": \"" << LinkedTextureGuid(normalPath, normalGuid, materialFolder) << "\",\n";
    file << "    \"metallicGuid\": \"" << LinkedTextureGuid(metallicPath, metallicGuid, materialFolder) << "\",\n";
    file << "    \"roughnessGuid\": \"" << LinkedTextureGuid(roughnessPath, roughnessGuid, materialFolder) << "\"\n";
    file << "  }\n";
    file << "}\n";
    file.flush();
    return file.good();
}

std::wstring Material::ResolveLinkedTexturePath(const std::string& linkedPath) const {
    if (linkedPath.empty() || sourcePath.empty()) {
        return L"";
    }

    fs::path linked(linkedPath);
    fs::path resolved = linked.is_absolute() ? linked : fs::path(sourcePath).parent_path() / linked;
    return resolved.lexically_normal().wstring();
}
