#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

// A stable, location-independent identity for a file under a project's Assets/
// folder. References that are saved to disk (scenes, materials) store the GUID
// next to the path, and resolve the GUID first on load, so renaming or moving a
// file no longer breaks whatever points at it.
struct AssetGuid {
    uint64_t hi = 0;
    uint64_t lo = 0;

    bool IsValid() const { return hi != 0 || lo != 0; }

    // Random version-4 GUID.
    static AssetGuid Generate();
    // Accepts 32 hex digits with or without dashes and braces; invalid input
    // returns an empty (invalid) GUID.
    static AssetGuid Parse(std::string_view text);
    // Lowercase 8-4-4-4-12 form, or "" for an invalid GUID.
    std::string ToString() const;

    friend bool operator==(const AssetGuid& a, const AssetGuid& b) { return a.hi == b.hi && a.lo == b.lo; }
    friend bool operator!=(const AssetGuid& a, const AssetGuid& b) { return !(a == b); }
};

struct AssetGuidHash {
    size_t operator()(const AssetGuid& guid) const noexcept {
        return static_cast<size_t>(guid.hi ^ (guid.lo * 0x9E3779B97F4A7C15ull));
    }
};

// Maps asset GUIDs to their current file paths for one Assets/ root.
//
// Each tracked file `Foo.png` has a sidecar `Foo.png.catalystmeta` holding its
// GUID. The sidecar is the source of truth: a file moved together with its
// sidecar keeps its identity no matter how it was moved. When a file turns up
// without a sidecar and exactly one orphaned sidecar with the same file name
// exists elsewhere (the file was moved in Explorer without it), the orphan is
// adopted, so the common case of an external move still keeps references alive.
//
// The player build is read-only: it never writes or moves sidecars, it only
// reads the ones the editor packaged.
class AssetDatabase {
public:
    static constexpr const wchar_t* kMetaExtension = L".catalystmeta";

    static AssetDatabase& Get();

    static bool IsMetaFile(const std::filesystem::path& path);
    static std::filesystem::path MetaPathFor(const std::filesystem::path& assetPath);

    // Points the database at an Assets/ folder. Rescans only if the root changed.
    void Open(const std::wstring& assetsRoot);
    void Rescan();
    void Close();
    std::wstring Root() const;

    void SetReadOnly(bool readOnly);
    bool IsReadOnly() const;

    // GUID for a file under the root, creating its sidecar on first use (unless
    // read-only). Paths renamed through OnPathMoved this session still resolve.
    // Files outside the root, folders, and missing files return an invalid GUID.
    AssetGuid GuidForPath(const std::wstring& path);
    // Current absolute path for a GUID, or "" if it is unknown. A miss triggers
    // at most one rescan per second to pick up files added outside the editor.
    std::wstring PathForGuid(const AssetGuid& guid);

    // Call after a file or folder was renamed/moved on disk. Moves a file's
    // sidecar along with it and remaps tracked entries.
    void OnPathMoved(const std::wstring& oldPath, const std::wstring& newPath);
    // Call after a file or folder was deleted. Removes a file's sidecar.
    void OnPathDeleted(const std::wstring& path, bool wasFolder);

    size_t TrackedCount() const;

private:
    AssetDatabase();

    static std::wstring NormalizePath(const std::wstring& path);
    static std::wstring KeyFor(const std::wstring& normalizedPath);

    bool IsUnderRootLocked(const std::wstring& normalizedPath) const;
    void RescanLocked();
    void RegisterLocked(const AssetGuid& guid, const std::wstring& normalizedPath);
    void UnregisterKeyLocked(const std::wstring& key);
    std::wstring FollowAliasesLocked(const std::wstring& normalizedPath) const;
    AssetGuid GuidForPathLocked(const std::wstring& normalizedPath);
    bool WriteMetaLocked(const std::filesystem::path& assetPath, const AssetGuid& guid) const;

    mutable std::mutex m_mutex;
    std::wstring m_root;      // normalized absolute
    std::wstring m_rootKey;
    bool m_readOnly = false;

    std::unordered_map<AssetGuid, std::wstring, AssetGuidHash> m_pathByGuid;
    std::unordered_map<std::wstring, AssetGuid> m_guidByKey;
    // Old path key -> new normalized path, for paths renamed this session while
    // something in memory still holds the old path.
    std::unordered_map<std::wstring, std::wstring> m_aliases;

    std::chrono::steady_clock::time_point m_lastMissRescan{};
};

// Reads the GUID from a sidecar file; invalid GUID if missing or malformed.
AssetGuid ReadAssetMetaFile(const std::filesystem::path& metaPath);
