#include "AssetDatabase.h"

#include "Json.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <random>
#include <unordered_set>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace fs = std::filesystem;

namespace {

int HexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::wstring LowerCopy(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

bool StartsWith(const std::wstring& value, const std::wstring& prefix) {
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

bool IsRegularFile(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec;
}

bool IsDirectory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec) && !ec;
}

bool Exists(const fs::path& path) {
    std::error_code ec;
    return fs::exists(path, ec) && !ec;
}

// Creation time survives renames and moves but is reset by a copy, so the
// oldest claimant of a duplicated GUID is the original.
uint64_t CreationTime(const fs::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return UINT64_MAX;
    }
    return (static_cast<uint64_t>(data.ftCreationTime.dwHighDateTime) << 32) | data.ftCreationTime.dwLowDateTime;
}

} // namespace

// ---------------------------------------------------------------------------
// AssetGuid

AssetGuid AssetGuid::Generate() {
    static std::mutex generatorMutex;
    static std::random_device device;
    static std::mt19937_64 engine([] {
        std::seed_seq seed{device(), device(), device(), device(), device(), device(), device(), device()};
        return std::mt19937_64(seed);
    }());

    AssetGuid guid;
    {
        std::lock_guard<std::mutex> lock(generatorMutex);
        // Mix fresh device entropy into every GUID so two editor processes
        // started at the same moment never share a sequence.
        guid.hi = engine() ^ (static_cast<uint64_t>(device()) << 32);
        guid.lo = engine() ^ static_cast<uint64_t>(device());
    }
    guid.hi = (guid.hi & ~0x000000000000F000ull) | 0x0000000000004000ull; // version 4
    guid.lo = (guid.lo & ~0xC000000000000000ull) | 0x8000000000000000ull; // RFC 4122 variant
    return guid;
}

AssetGuid AssetGuid::Parse(std::string_view text) {
    uint64_t parts[2] = {0, 0};
    int digits = 0;
    for (char ch : text) {
        if (ch == '-' || ch == '{' || ch == '}' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        const int value = HexValue(ch);
        if (value < 0 || digits >= 32) {
            return {};
        }
        uint64_t& part = parts[digits / 16];
        part = (part << 4) | static_cast<uint64_t>(value);
        ++digits;
    }
    if (digits != 32) {
        return {};
    }
    return AssetGuid{parts[0], parts[1]};
}

std::string AssetGuid::ToString() const {
    if (!IsValid()) {
        return "";
    }
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%08llx-%04llx-%04llx-%04llx-%012llx",
                  static_cast<unsigned long long>(hi >> 32),
                  static_cast<unsigned long long>((hi >> 16) & 0xFFFFull),
                  static_cast<unsigned long long>(hi & 0xFFFFull),
                  static_cast<unsigned long long>(lo >> 48),
                  static_cast<unsigned long long>(lo & 0xFFFFFFFFFFFFull));
    return buffer;
}

AssetGuid ReadAssetMetaFile(const fs::path& metaPath) {
    std::ifstream file(metaPath, std::ios::binary);
    if (!file.is_open()) {
        return {};
    }
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Json::Value root;
    if (!Json::Parser(content).Parse(root) || root.type != Json::ValueType::Object) {
        return {};
    }
    return AssetGuid::Parse(Json::GetString(root, "guid"));
}

// ---------------------------------------------------------------------------
// AssetDatabase

AssetDatabase& AssetDatabase::Get() {
    static AssetDatabase instance;
    return instance;
}

AssetDatabase::AssetDatabase() {
#ifdef CATALYST_PLAYER
    m_readOnly = true;
#endif
}

bool AssetDatabase::IsMetaFile(const fs::path& path) {
    return LowerCopy(path.extension().wstring()) == kMetaExtension;
}

fs::path AssetDatabase::MetaPathFor(const fs::path& assetPath) {
    fs::path meta = assetPath;
    meta += kMetaExtension;
    return meta;
}

std::wstring AssetDatabase::NormalizePath(const std::wstring& path) {
    if (path.empty()) {
        return L"";
    }
    std::error_code ec;
    fs::path absolute = fs::absolute(fs::path(path), ec);
    if (ec) {
        absolute = fs::path(path);
    }
    std::wstring normalized = absolute.lexically_normal().make_preferred().wstring();
    while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/')) {
        normalized.pop_back();
    }
    return normalized;
}

std::wstring AssetDatabase::KeyFor(const std::wstring& normalizedPath) {
    return LowerCopy(normalizedPath);
}

void AssetDatabase::Open(const std::wstring& assetsRoot) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::wstring normalized = NormalizePath(assetsRoot);
    if (!normalized.empty() && KeyFor(normalized) == m_rootKey) {
        return;
    }
    m_root = normalized;
    m_rootKey = KeyFor(normalized);
    m_aliases.clear();
    RescanLocked();
}

void AssetDatabase::Rescan() {
    std::lock_guard<std::mutex> lock(m_mutex);
    RescanLocked();
}

void AssetDatabase::Close() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_root.clear();
    m_rootKey.clear();
    m_pathByGuid.clear();
    m_guidByKey.clear();
    m_aliases.clear();
}

std::wstring AssetDatabase::Root() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_root;
}

void AssetDatabase::SetReadOnly(bool readOnly) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_readOnly = readOnly;
}

bool AssetDatabase::IsReadOnly() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_readOnly;
}

size_t AssetDatabase::TrackedCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pathByGuid.size();
}

bool AssetDatabase::IsUnderRootLocked(const std::wstring& normalizedPath) const {
    if (m_rootKey.empty()) {
        return false;
    }
    return StartsWith(KeyFor(normalizedPath), m_rootKey + L"\\");
}

void AssetDatabase::RegisterLocked(const AssetGuid& guid, const std::wstring& normalizedPath) {
    const std::wstring key = KeyFor(normalizedPath);

    auto byKey = m_guidByKey.find(key);
    if (byKey != m_guidByKey.end() && byKey->second != guid) {
        m_pathByGuid.erase(byKey->second);
    }
    auto byGuid = m_pathByGuid.find(guid);
    if (byGuid != m_pathByGuid.end() && KeyFor(byGuid->second) != key) {
        m_guidByKey.erase(KeyFor(byGuid->second));
    }

    m_guidByKey[key] = guid;
    m_pathByGuid[guid] = normalizedPath;
}

void AssetDatabase::UnregisterKeyLocked(const std::wstring& key) {
    auto it = m_guidByKey.find(key);
    if (it == m_guidByKey.end()) {
        return;
    }
    m_pathByGuid.erase(it->second);
    m_guidByKey.erase(it);
}

bool AssetDatabase::WriteMetaLocked(const fs::path& assetPath, const AssetGuid& guid) const {
    if (m_readOnly) {
        return false;
    }
    std::ofstream file(MetaPathFor(assetPath), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }
    file << "{\n";
    file << "  \"type\": \"CatalystAssetMeta\",\n";
    file << "  \"version\": 1,\n";
    file << "  \"guid\": \"" << guid.ToString() << "\"\n";
    file << "}\n";
    file.flush();
    return file.good();
}

void AssetDatabase::RescanLocked() {
    const std::unordered_map<std::wstring, AssetGuid> previous = std::move(m_guidByKey);
    m_pathByGuid.clear();
    m_guidByKey.clear();

    if (m_root.empty() || !IsDirectory(m_root)) {
        return;
    }

    std::vector<fs::path> assetFiles;
    std::vector<fs::path> metaFiles;
    {
        std::error_code ec;
        fs::recursive_directory_iterator it(m_root, fs::directory_options::skip_permission_denied, ec);
        const fs::recursive_directory_iterator end;
        while (!ec && it != end) {
            std::error_code entryError;
            if (it->is_regular_file(entryError) && !entryError) {
                fs::path path = it->path().lexically_normal().make_preferred();
                (IsMetaFile(path) ? metaFiles : assetFiles).push_back(std::move(path));
            }
            it.increment(ec);
        }
    }

    // Deterministic order, so duplicate resolution doesn't depend on the order
    // the file system happens to enumerate in.
    auto byKey = [](const fs::path& a, const fs::path& b) { return KeyFor(a.wstring()) < KeyFor(b.wstring()); };
    std::sort(assetFiles.begin(), assetFiles.end(), byKey);
    std::sort(metaFiles.begin(), metaFiles.end(), byKey);

    std::unordered_set<std::wstring> claimedMetaKeys;
    std::vector<fs::path> needsGuid;
    std::vector<AssetGuid> guidOrder;
    std::unordered_map<AssetGuid, std::vector<fs::path>, AssetGuidHash> claimants;

    for (const fs::path& asset : assetFiles) {
        const fs::path meta = MetaPathFor(asset);
        const AssetGuid guid = ReadAssetMetaFile(meta);
        if (!guid.IsValid()) {
            needsGuid.push_back(asset);
            continue;
        }

        claimedMetaKeys.insert(KeyFor(meta.wstring()));
        std::vector<fs::path>& owners = claimants[guid];
        if (owners.empty()) {
            guidOrder.push_back(guid);
        }
        owners.push_back(asset);
    }

    for (const AssetGuid& guid : guidOrder) {
        const std::vector<fs::path>& owners = claimants[guid];
        size_t winner = 0;
        if (owners.size() > 1) {
            // Duplicate GUID: a file was copied together with its sidecar.
            // The file that held the GUID before keeps it; on a cold scan the
            // oldest file (the original) does. Every copy gets a new identity.
            bool foundPrevious = false;
            for (size_t index = 0; index < owners.size(); ++index) {
                auto before = previous.find(KeyFor(owners[index].wstring()));
                if (before != previous.end() && before->second == guid) {
                    winner = index;
                    foundPrevious = true;
                    break;
                }
            }
            if (!foundPrevious) {
                uint64_t oldest = UINT64_MAX;
                for (size_t index = 0; index < owners.size(); ++index) {
                    const uint64_t created = CreationTime(owners[index]);
                    if (created < oldest) {
                        oldest = created;
                        winner = index;
                    }
                }
            }
        }

        RegisterLocked(guid, owners[winner].wstring());
        for (size_t index = 0; index < owners.size(); ++index) {
            if (index == winner || m_readOnly) {
                continue;
            }
            const AssetGuid fresh = AssetGuid::Generate();
            if (WriteMetaLocked(owners[index], fresh)) {
                RegisterLocked(fresh, owners[index].wstring());
            }
        }
    }

    // Sidecars whose file is gone: either the file was deleted, or it was moved
    // without its sidecar. Index them by file name so a moved file can adopt it.
    struct Orphan {
        fs::path metaPath;
        AssetGuid guid;
    };
    std::unordered_map<std::wstring, std::vector<Orphan>> orphansByName;
    for (const fs::path& meta : metaFiles) {
        if (claimedMetaKeys.count(KeyFor(meta.wstring())) != 0) {
            continue;
        }
        const fs::path asset = meta.parent_path() / meta.stem();
        if (Exists(asset)) {
            continue;
        }
        const AssetGuid guid = ReadAssetMetaFile(meta);
        if (!guid.IsValid() || m_pathByGuid.find(guid) != m_pathByGuid.end()) {
            continue;
        }
        orphansByName[LowerCopy(asset.filename().wstring())].push_back({meta, guid});
    }

    std::unordered_map<std::wstring, int> needsGuidNameCount;
    for (const fs::path& asset : needsGuid) {
        ++needsGuidNameCount[LowerCopy(asset.filename().wstring())];
    }

    for (const fs::path& asset : needsGuid) {
        const std::wstring name = LowerCopy(asset.filename().wstring());
        auto orphans = orphansByName.find(name);
        // Only adopt when the match is unambiguous on both sides; guessing
        // between two "albedo.png" files would silently swap references.
        if (orphans != orphansByName.end() && orphans->second.size() == 1 && needsGuidNameCount[name] == 1) {
            const Orphan& orphan = orphans->second.front();
            bool adopted = m_readOnly;
            if (!m_readOnly) {
                std::error_code ec;
                fs::rename(orphan.metaPath, MetaPathFor(asset), ec);
                adopted = !ec;
            }
            if (adopted) {
                RegisterLocked(orphan.guid, asset.wstring());
                orphansByName.erase(orphans);
                continue;
            }
        }

        if (!m_readOnly) {
            const AssetGuid fresh = AssetGuid::Generate();
            if (WriteMetaLocked(asset, fresh)) {
                RegisterLocked(fresh, asset.wstring());
            }
        }
    }
}

std::wstring AssetDatabase::FollowAliasesLocked(const std::wstring& normalizedPath) const {
    std::wstring current = normalizedPath;
    for (int hop = 0; hop < 16; ++hop) {
        // A path that exists again (something new was created there) means
        // the alias no longer applies.
        if (Exists(current)) {
            break;
        }
        auto it = m_aliases.find(KeyFor(current));
        if (it == m_aliases.end()) {
            break;
        }
        current = it->second;
    }
    return current;
}

AssetGuid AssetDatabase::GuidForPathLocked(const std::wstring& normalizedPath) {
    const std::wstring path = FollowAliasesLocked(normalizedPath);
    const std::wstring key = KeyFor(path);

    auto known = m_guidByKey.find(key);
    if (known != m_guidByKey.end()) {
        return known->second;
    }

    if (!IsUnderRootLocked(path) || IsMetaFile(path) || !IsRegularFile(path)) {
        return {};
    }

    const AssetGuid existing = ReadAssetMetaFile(MetaPathFor(path));
    if (existing.IsValid()) {
        auto byGuid = m_pathByGuid.find(existing);
        if (byGuid == m_pathByGuid.end() || !Exists(byGuid->second)) {
            RegisterLocked(existing, path);
            return existing;
        }
        // Otherwise another live file owns this GUID: treat as a copy below.
    }

    if (m_readOnly) {
        return {};
    }

    const AssetGuid fresh = AssetGuid::Generate();
    if (!WriteMetaLocked(path, fresh)) {
        return {};
    }
    RegisterLocked(fresh, path);
    return fresh;
}

AssetGuid AssetDatabase::GuidForPath(const std::wstring& path) {
    if (path.empty()) {
        return {};
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    return GuidForPathLocked(NormalizePath(path));
}

std::wstring AssetDatabase::PathForGuid(const AssetGuid& guid) {
    if (!guid.IsValid()) {
        return L"";
    }
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it = m_pathByGuid.find(guid);
    if (it != m_pathByGuid.end() && IsRegularFile(it->second)) {
        return it->second;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_lastMissRescan.time_since_epoch().count() == 0 || now - m_lastMissRescan >= std::chrono::seconds(1)) {
        m_lastMissRescan = now;
        RescanLocked();
        it = m_pathByGuid.find(guid);
        if (it != m_pathByGuid.end() && IsRegularFile(it->second)) {
            return it->second;
        }
    }
    return L"";
}

void AssetDatabase::OnPathMoved(const std::wstring& oldPath, const std::wstring& newPath) {
    if (oldPath.empty() || newPath.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);

    const std::wstring oldNormalized = NormalizePath(oldPath);
    const std::wstring newNormalized = NormalizePath(newPath);
    const std::wstring oldKey = KeyFor(oldNormalized);
    if (oldKey == KeyFor(newNormalized)) {
        return;
    }

    if (IsDirectory(newNormalized)) {
        // Sidecars travel inside the folder; only the index needs remapping.
        const std::wstring prefix = oldKey + L"\\";
        std::vector<std::pair<AssetGuid, std::wstring>> moved;
        for (const auto& [key, guid] : m_guidByKey) {
            if (StartsWith(key, prefix)) {
                const std::wstring& stored = m_pathByGuid[guid];
                moved.emplace_back(guid, stored);
            }
        }
        for (const auto& [guid, stored] : moved) {
            const std::wstring target = newNormalized + stored.substr(oldNormalized.size());
            if (IsUnderRootLocked(target)) {
                RegisterLocked(guid, target);
            } else {
                UnregisterKeyLocked(KeyFor(stored));
            }
            m_aliases[KeyFor(stored)] = target;
        }
        m_aliases[oldKey] = newNormalized;
        return;
    }

    if (!m_readOnly) {
        const fs::path oldMeta = MetaPathFor(oldNormalized);
        const fs::path newMeta = MetaPathFor(newNormalized);
        if (Exists(oldMeta) && !Exists(newMeta)) {
            std::error_code ec;
            fs::rename(oldMeta, newMeta, ec);
        }
    }

    auto known = m_guidByKey.find(oldKey);
    if (known != m_guidByKey.end()) {
        const AssetGuid guid = known->second;
        if (IsUnderRootLocked(newNormalized)) {
            RegisterLocked(guid, newNormalized);
        } else {
            UnregisterKeyLocked(oldKey);
        }
    } else {
        GuidForPathLocked(newNormalized);
    }
    m_aliases[oldKey] = newNormalized;
}

void AssetDatabase::OnPathDeleted(const std::wstring& path, bool wasFolder) {
    if (path.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);

    const std::wstring normalized = NormalizePath(path);
    const std::wstring key = KeyFor(normalized);

    if (wasFolder) {
        const std::wstring prefix = key + L"\\";
        std::vector<std::wstring> doomed;
        for (const auto& entry : m_guidByKey) {
            if (StartsWith(entry.first, prefix)) {
                doomed.push_back(entry.first);
            }
        }
        for (const std::wstring& doomedKey : doomed) {
            UnregisterKeyLocked(doomedKey);
        }
        return;
    }

    if (!m_readOnly) {
        std::error_code ec;
        fs::remove(MetaPathFor(normalized), ec);
    }
    UnregisterKeyLocked(key);
}
