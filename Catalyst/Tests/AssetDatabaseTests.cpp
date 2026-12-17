// Regression checks for stable asset identity (AssetGuid / AssetDatabase) and
// GUID-backed material texture links. Run with Tests/RunAssetDatabaseTests.ps1.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>

#include "../Resources/Material.h"
#include "../Scene/AssetDatabase.h"

namespace fs = std::filesystem;

static int g_checks = 0;
static void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) throw std::runtime_error(message);
}

static void WriteFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << content;
}

static bool SamePath(const std::wstring& a, const fs::path& b) {
    std::error_code ec;
    return !a.empty() && fs::equivalent(fs::path(a), b, ec) && !ec;
}

static void TestGuidFormat() {
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i) {
        const AssetGuid guid = AssetGuid::Generate();
        Check(guid.IsValid(), "Generated GUID is empty");
        const std::string text = guid.ToString();
        Check(text.size() == 36 && text[8] == '-' && text[13] == '-' && text[18] == '-' && text[23] == '-', "GUID format is not 8-4-4-4-12");
        Check(text[14] == '4', "GUID is not version 4");
        Check(text[19] == '8' || text[19] == '9' || text[19] == 'a' || text[19] == 'b', "GUID variant bits wrong");
        Check(AssetGuid::Parse(text) == guid, "GUID does not round-trip through text");
        seen.insert(text);
    }
    Check(seen.size() == 1000, "Generated GUIDs collided");

    const AssetGuid parsed = AssetGuid::Parse("{0123456789ABCDEF0123456789abcdef}");
    Check(parsed.ToString() == "01234567-89ab-cdef-0123-456789abcdef", "Parse rejects braces/uppercase/no dashes");
    Check(!AssetGuid::Parse("").IsValid(), "Empty text parsed as a GUID");
    Check(!AssetGuid::Parse("0123456789abcdef0123456789abcde").IsValid(), "Short GUID accepted");
    Check(!AssetGuid::Parse("0123456789abcdef0123456789abcdef0").IsValid(), "Long GUID accepted");
    Check(!AssetGuid::Parse("0123456789abcdef0123456789abcdeg").IsValid(), "Non-hex GUID accepted");
    Check(AssetGuid{}.ToString().empty(), "Invalid GUID should print as empty");
}

static void TestDatabase(const fs::path& root) {
    AssetDatabase& db = AssetDatabase::Get();
    db.SetReadOnly(false);

    const fs::path assets = root / "Assets";
    const fs::path rock = assets / "Meshes" / "Rock.catalystactor";
    const fs::path albedo = assets / "Textures" / "albedo.png";
    WriteFile(rock, "mesh");
    WriteFile(albedo, "png");

    db.Open(assets.wstring());
    Check(db.TrackedCount() == 2, "Scan did not track every asset");
    Check(fs::exists(AssetDatabase::MetaPathFor(rock)) && fs::exists(AssetDatabase::MetaPathFor(albedo)), "Scan did not write sidecars");

    const AssetGuid rockGuid = db.GuidForPath(rock.wstring());
    Check(rockGuid.IsValid(), "No GUID for tracked asset");
    Check(ReadAssetMetaFile(AssetDatabase::MetaPathFor(rock)) == rockGuid, "Sidecar GUID differs from database");
    Check(SamePath(db.PathForGuid(rockGuid), rock), "GUID does not resolve to its file");

    // Identity survives a rescan / editor restart.
    db.Close();
    db.Open(assets.wstring());
    Check(db.GuidForPath(rock.wstring()) == rockGuid, "GUID changed across rescans");

    // Editor rename moves the sidecar and keeps the GUID; the old path still
    // resolves for anything holding it in memory.
    const fs::path renamedRock = assets / "Meshes" / "Boulder.catalystactor";
    fs::rename(rock, renamedRock);
    db.OnPathMoved(rock.wstring(), renamedRock.wstring());
    Check(fs::exists(AssetDatabase::MetaPathFor(renamedRock)) && !fs::exists(AssetDatabase::MetaPathFor(rock)), "Rename left the sidecar behind");
    Check(SamePath(db.PathForGuid(rockGuid), renamedRock), "GUID lost after rename");
    Check(db.GuidForPath(rock.wstring()) == rockGuid, "Old path no longer maps after rename");

    // Folder move: sidecars travel inside the folder, index is remapped.
    const fs::path movedFolder = assets / "Art" / "Meshes";
    fs::create_directories(movedFolder.parent_path());
    fs::rename(assets / "Meshes", movedFolder);
    db.OnPathMoved((assets / "Meshes").wstring(), movedFolder.wstring());
    const fs::path rockInArt = movedFolder / "Boulder.catalystactor";
    Check(SamePath(db.PathForGuid(rockGuid), rockInArt), "GUID lost after folder move");
    Check(db.GuidForPath(renamedRock.wstring()) == rockGuid, "Pre-move path no longer maps after folder move");

    // Moved in Explorer without the sidecar: the orphan is adopted on rescan.
    const AssetGuid albedoGuid = db.GuidForPath(albedo.wstring());
    const fs::path externallyMoved = assets / "Elsewhere" / "albedo.png";
    fs::create_directories(externallyMoved.parent_path());
    fs::rename(albedo, externallyMoved);
    Check(SamePath(db.PathForGuid(albedoGuid), externallyMoved), "Orphaned sidecar was not adopted by the moved file");
    Check(fs::exists(AssetDatabase::MetaPathFor(externallyMoved)) && !fs::exists(AssetDatabase::MetaPathFor(albedo)), "Adopted sidecar was not moved next to its file");

    // Copied together with its sidecar: the copy gets a new identity.
    const fs::path copy = assets / "Elsewhere" / "albedo copy.png";
    fs::copy_file(externallyMoved, copy);
    fs::copy_file(AssetDatabase::MetaPathFor(externallyMoved), AssetDatabase::MetaPathFor(copy));
    db.Rescan();
    const AssetGuid copyGuid = db.GuidForPath(copy.wstring());
    Check(copyGuid.IsValid() && copyGuid != albedoGuid, "Copied asset kept the original's GUID");
    Check(db.GuidForPath(externallyMoved.wstring()) == albedoGuid, "Original lost its GUID to the copy");

    // Same, but found on a cold start (editor closed when the copy was made):
    // the copy sorts before the original ("a copy" < "a.png"), so this only
    // passes if the original is picked by age rather than by name.
    const fs::path coldCopy = assets / "Elsewhere" / "albedo - Copy.png";
    fs::copy_file(externallyMoved, coldCopy);
    fs::copy_file(AssetDatabase::MetaPathFor(externallyMoved), AssetDatabase::MetaPathFor(coldCopy));
    db.Close();
    db.Open(assets.wstring());
    Check(db.GuidForPath(externallyMoved.wstring()) == albedoGuid, "Cold scan gave the original's GUID to a copy");
    Check(db.GuidForPath(coldCopy.wstring()) != albedoGuid, "Cold scan left two files sharing a GUID");

    // Ambiguous orphan: two files with the same name both lost their sidecar.
    // Adopting would be a guess, so both get fresh GUIDs.
    const fs::path twinA = assets / "A" / "twin.png";
    const fs::path twinB = assets / "B" / "twin.png";
    WriteFile(twinA, "a");
    db.Rescan();
    const AssetGuid twinGuid = db.GuidForPath(twinA.wstring());
    const fs::path twinMovedA = assets / "C" / "twin.png";
    const fs::path twinMovedB = assets / "D" / "twin.png";
    fs::create_directories(twinMovedA.parent_path());
    fs::rename(twinA, twinMovedA);
    WriteFile(twinMovedB, "b");
    db.Rescan();
    Check(db.GuidForPath(twinMovedA.wstring()) != twinGuid && db.GuidForPath(twinMovedB.wstring()) != twinGuid, "Ambiguous orphan was adopted");
    (void)twinB;

    // Delete removes the sidecar and forgets the GUID.
    fs::remove(copy);
    db.OnPathDeleted(copy.wstring(), false);
    Check(!fs::exists(AssetDatabase::MetaPathFor(copy)), "Delete left the sidecar behind");
    Check(db.PathForGuid(copyGuid).empty(), "Deleted asset still resolves");

    // Files outside the root, and sidecars themselves, get no GUID.
    const fs::path outside = root / "outside.png";
    WriteFile(outside, "x");
    Check(!db.GuidForPath(outside.wstring()).IsValid(), "File outside Assets got a GUID");
    Check(!db.GuidForPath(AssetDatabase::MetaPathFor(rockInArt).wstring()).IsValid(), "Sidecar got its own GUID");

    // Read-only (player) mode never writes.
    const fs::path fresh = assets / "New" / "fresh.png";
    WriteFile(fresh, "x");
    db.SetReadOnly(true);
    Check(!db.GuidForPath(fresh.wstring()).IsValid(), "Read-only database created a GUID");
    Check(!fs::exists(AssetDatabase::MetaPathFor(fresh)), "Read-only database wrote a sidecar");
    Check(SamePath(db.PathForGuid(rockGuid), rockInArt), "Read-only database cannot resolve existing GUIDs");
    db.SetReadOnly(false);
}

static void TestMaterialLinks(const fs::path& root) {
    AssetDatabase& db = AssetDatabase::Get();
    const fs::path assets = root / "Assets";
    db.Close();
    db.Open(assets.wstring());

    const fs::path texture = assets / "Textures" / "brick.png";
    const fs::path materialPath = assets / "Materials" / "Brick.catalystmat";
    WriteFile(texture, "png");

    Material material;
    material.albedoPath = "../Textures/brick.png";
    Check(material.SaveToFile(materialPath.wstring()), "Material save failed");

    Material loaded;
    Check(loaded.LoadFromFile(materialPath.wstring()), "Material load failed");
    const AssetGuid textureGuid = db.GuidForPath(texture.wstring());
    Check(textureGuid.IsValid() && loaded.albedoGuid == textureGuid, "Material did not save the texture GUID");

    // Move the texture (editor move) and the material: the relative path in
    // the material is now wrong twice over, but the GUID still resolves.
    const fs::path movedTexture = assets / "Textures" / "Walls" / "brick_wall.png";
    fs::create_directories(movedTexture.parent_path());
    fs::rename(texture, movedTexture);
    db.OnPathMoved(texture.wstring(), movedTexture.wstring());

    const fs::path movedMaterial = assets / "Deep" / "Folder" / "Brick.catalystmat";
    fs::create_directories(movedMaterial.parent_path());
    fs::rename(materialPath, movedMaterial);

    Material relinked;
    Check(relinked.LoadFromFile(movedMaterial.wstring()), "Moved material failed to load");
    Check(SamePath(relinked.ResolveLinkedTexturePath(relinked.albedoPath), movedTexture), "Material texture link broke after moving both files");

    // A material whose texture is missing keeps the GUID on re-save.
    const AssetGuid ghost = AssetGuid::Generate();
    Material missing;
    missing.normalPath = "gone.png";
    missing.normalGuid = ghost;
    const fs::path missingPath = assets / "Materials" / "Missing.catalystmat";
    Check(missing.SaveToFile(missingPath.wstring()), "Material save failed");
    Material missingLoaded;
    Check(missingLoaded.LoadFromFile(missingPath.wstring()) && missingLoaded.normalGuid == ghost, "Unresolvable texture GUID was dropped on save");
}

int main() {
    const fs::path root = fs::temp_directory_path() / "catalyst-asset-db-test";
    try {
        std::error_code ec;
        fs::remove_all(root, ec);
        TestGuidFormat();
        TestDatabase(root / "ProjectA");
        TestMaterialLinks(root / "ProjectB");
        AssetDatabase::Get().Close();
        fs::remove_all(root, ec);
        std::cout << "Asset database checks passed (" << g_checks << " checks).\n";
        return 0;
    } catch (const std::exception& exception) {
        AssetDatabase::Get().Close();
        std::cerr << "FAILED: " << exception.what() << "\n";
        return 1;
    }
}
