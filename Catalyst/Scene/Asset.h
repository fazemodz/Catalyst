#pragma once
#include <string>
#include <vector>

#include "AssetDatabase.h"

class Mesh;
class Texture;

enum class AssetType { Mesh, TextureHDR };

struct Asset {
    // Runtime handle only. Built-in primitives use fixed ids 0-3; everything
    // backed by a file is identified on disk by `guid` (see AssetDatabase).
    int id = -1;
    AssetGuid guid;
    std::string name;
    std::string sourcePath;
    
    AssetType type = AssetType::Mesh;

    Mesh* mesh = nullptr;
  
    Texture* albedoMap = nullptr;
    Texture* normalMap = nullptr;
    Texture* metallicMap = nullptr;
    Texture* roughnessMap = nullptr;
    Texture* aoMap = nullptr;
    
    Texture* hdrTexture = nullptr;

    float metallicFactor = 0.0f;
    float roughnessFactor = 0.5f;
    bool enableReflections = false;

    bool useVirtualGeometry = false;
    bool debugVisualizer = false;
};