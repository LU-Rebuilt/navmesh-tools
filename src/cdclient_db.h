#pragma once
// cdclient_db.h — CDClient SQLite database accessor for navmesh geometry resolution.
//
// Opens a CDClient SQLite database and provides queries for:
//   - Zone list (ZoneTable: zoneID, zoneName)
//   - LOT → physics_asset (HKX) via ComponentsRegistry → PhysicsComponent
//   - LOT → render_asset (NIF) via ComponentsRegistry → RenderComponent
//
// Asset paths returned are relative to the client res/ directory.
// Use fdb_converter to convert cdclient.fdb to SQLite if needed.

#include <compare>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct sqlite3;

namespace navmesh {

struct ZoneInfo {
    uint32_t zone_id = 0;
    std::string zone_name;         // ZoneTable.zoneName: the .luz path under res/maps
    std::string display_name;      // ZoneTable.DisplayDescription, e.g. "Avant Gardens"
    uint32_t zone_control_lot = 0; // ZoneTable.zoneControlTemplate
};

// Resolved asset for a single LOT.
struct LotAsset {
    uint32_t lot = 0;
    std::string physics_asset;   // HKX path (empty if none)
    std::string render_asset;    // NIF path (empty if none)
    // ComponentsRegistry component_type of the physics component used:
    // 3 = SimplePhysics (solid), 40 = PhantomPhysics, 20 = RigidBodyPhantom,
    // 1 = ControllablePhysics, 0 = none.
    int physics_component_type = 0;
    int pc_shape_type = 0;       // PhysicsComponent.pcShapeType: 0 = HKX, 1-3 primitives
    bool is_static = false;      // PhysicsComponent.static field
    int32_t collision_group = 0; // PhysicsComponent.collisionGroup
    // Other components that decide what a placed object does to the navmesh.
    bool destroyable = false;     // DestroyableComponent (7): a smashable, cut at runtime
    bool moving_platform = false; // MovingPlatformComponent (25): moves along a path
    bool rebuild = false;         // RebuildComponent (48): a quickbuild
};

// A LOT's entry in the Objects table.
struct LotName {
    std::string name;            // Objects.name
    std::string type;            // Objects.type
};

// A FeatureGating row's version: major, current, minor.
struct FeatureVersion {
    int major = 0, current = 0, minor = 0;
    auto operator<=>(const FeatureVersion&) const = default;
};

class CdClientDb {
public:
    CdClientDb();
    ~CdClientDb();

    // Open the CDClient of a client install. client_root is the install's root
    // (parent of res/) or res/ itself. Uses res/cdclient.sqlite (or
    // CDClient.sqlite / CDServer.sqlite), unless res/cdclient.fdb is newer or
    // there is no SQLite copy: then the FDB, converted to SQLite in a cache
    // outside the client ($XDG_CACHE_HOME/LU-Rebuilt/cdclient) and reconverted
    // when the FDB changes.
    void open(const std::filesystem::path& client_root);
    // Open with an explicit CDClient SQLite file (e.g. a server's CDServer.sqlite),
    // for a client folder that has none.
    void open(const std::filesystem::path& client_root, const std::filesystem::path& sqlite_path);

    bool is_open() const;

    // Get all zones from ZoneTable.
    std::vector<ZoneInfo> get_zones() const;

    // Resolve a LOT to its physics_asset and render_asset paths.
    // Paths are as stored in the database (typically relative to res/).
    LotAsset resolve_lot(uint32_t lot) const;

    // Batch resolve — more efficient for many LOTs.
    // Returns a map from LOT → LotAsset (only LOTs with at least one asset).
    std::unordered_map<uint32_t, LotAsset> resolve_lots(const std::vector<uint32_t>& lots) const;

    // Objects.name and Objects.type of each LOT found.
    std::unordered_map<uint32_t, LotName> lot_names(const std::vector<uint32_t>& lots) const;

    // Every LOT with a SimplePhysics, PhantomPhysics or RigidBodyPhantom
    // component (the first of those, in that order), with its physics asset.
    std::vector<LotAsset> physics_lots() const;

    // FeatureGating: each feature and the version it came in.
    std::unordered_map<std::string, FeatureVersion> feature_versions() const;

    const std::filesystem::path& client_root() const { return client_root_; }
    // Which database is open, in words (e.g. "cdclient.fdb (converted; it is
    // newer than cdclient.sqlite)").
    const std::string& source() const { return source_; }

private:
    struct Deleter {
        void operator()(sqlite3* db);
    };

    std::unique_ptr<sqlite3, Deleter> db_;
    std::filesystem::path client_root_;
    std::string source_;
};

} // namespace navmesh
