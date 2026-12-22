#include "footprints.h"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace navmesh {

namespace {

using P2 = std::pair<float, float>; // x, z

std::vector<P2> hull(std::vector<P2> p) {
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());
    if (p.size() < 3) return p;
    auto cross = [](const P2& o, const P2& a, const P2& b) {
        return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
    };
    std::vector<P2> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k;
        h[k++] = p[i];
    }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0) --k;
        h[k++] = p[i - 1];
    }
    h.resize(k - 1);
    return h;
}

float polygon_area(const std::vector<P2>& h) {
    double a = 0;
    for (size_t i = 0; i < h.size(); ++i) {
        const auto& p = h[i];
        const auto& q = h[(i + 1) % h.size()];
        a += double(p.first) * q.second - double(q.first) * p.second;
    }
    return static_cast<float>(std::fabs(a) * 0.5);
}

// The smallest rectangle around a convex outline: one side lies along an
// outline edge. u is its x axis.
struct Rect {
    float cx = 0, cz = 0, ux = 1, uz = 0, hx = 0, hz = 0;
    float area() const { return 4 * hx * hz; }
};

Rect min_rect(const std::vector<P2>& h) {
    Rect best;
    float best_area = 1e30f;
    auto try_axis = [&](float ux, float uz) {
        // v = (-uz, ux), as Detour's box z axis for u = (cos y, -sin y).
        const float vx = -uz, vz = ux;
        float a0 = 1e30f, a1 = -1e30f, b0 = 1e30f, b1 = -1e30f;
        for (const auto& [x, z] : h) {
            const float a = x * ux + z * uz, b = x * vx + z * vz;
            a0 = std::min(a0, a); a1 = std::max(a1, a);
            b0 = std::min(b0, b); b1 = std::max(b1, b);
        }
        const float area = (a1 - a0) * (b1 - b0);
        if (area < best_area) {
            best_area = area;
            const float ca = (a0 + a1) * 0.5f, cb = (b0 + b1) * 0.5f;
            best.cx = ca * ux + cb * vx;
            best.cz = ca * uz + cb * vz;
            best.ux = ux;
            best.uz = uz;
            best.hx = (a1 - a0) * 0.5f;
            best.hz = (b1 - b0) * 0.5f;
        }
    };
    if (h.size() < 3) try_axis(1, 0);
    for (size_t i = 0; i < h.size(); ++i) {
        const auto& p = h[i];
        const auto& q = h[(i + 1) % h.size()];
        const float dx = q.first - p.first, dz = q.second - p.second;
        const float len = std::sqrt(dx * dx + dz * dz);
        if (len > 1e-6f) try_axis(dx / len, dz / len);
    }
    if (best_area >= 1e30f) try_axis(1, 0);
    return best;
}

// The pieces the fit splits along: each triangle, ordered along an axis and
// cut into up to kSegments runs of about equal count.
constexpr int kSegments = 24;

struct Group {
    std::vector<P2> outline;
    float ymin = 1e30f, ymax = -1e30f;
};

Group merge(const Group& a, const Group& b) {
    Group g;
    std::vector<P2> pts = a.outline;
    pts.insert(pts.end(), b.outline.begin(), b.outline.end());
    g.outline = hull(std::move(pts));
    g.ymin = std::min(a.ymin, b.ymin);
    g.ymax = std::max(a.ymax, b.ymax);
    return g;
}

ObstacleShape box_of(const Group& g) {
    const Rect r = min_rect(g.outline);
    ObstacleShape s;
    s.c[0] = r.cx;
    s.c[1] = (g.ymin + g.ymax) * 0.5f;
    s.c[2] = r.cz;
    s.half[0] = r.hx;
    s.half[1] = (g.ymax - g.ymin) * 0.5f;
    s.half[2] = r.hz;
    // Detour's box x axis is (cos yaw, -sin yaw) in x, z.
    s.yaw = std::atan2(-r.uz, r.ux);
    return s;
}

} // namespace

std::string normalize_asset_name(const std::string& name) {
    std::string s = name;
    for (auto& c : s) c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    s.erase(std::unique(s.begin(), s.end(), [](char a, char b) { return a == '/' && b == '/'; }), s.end());
    while (!s.empty() && s[0] == '/') s.erase(s.begin());
    return s;
}

ObstacleFootprint fit_footprint(const ObjectGeo& geo, int max_boxes) {
    ObstacleFootprint fp;
    if (geo.triangles.empty()) return fp;
    max_boxes = std::clamp(max_boxes, 1, 3);

    std::vector<P2> all;
    fp.ymin = 1e30f;
    fp.ymax = -1e30f;
    for (const auto& v : geo.vertices) {
        all.emplace_back(v.x, v.z);
        fp.ymin = std::min(fp.ymin, v.y);
        fp.ymax = std::max(fp.ymax, v.y);
    }
    const std::vector<P2> outline = hull(all);
    fp.outline_area = polygon_area(outline);
    const Rect whole = min_rect(outline);

    // Split along the whole outline's long and short axes; keep the better.
    std::vector<Group> best_groups;
    float best_area = 1e30f;
    for (int axis = 0; axis < 2; ++axis) {
        const float ax = axis == 0 ? whole.ux : -whole.uz, az = axis == 0 ? whole.uz : whole.ux;
        std::vector<std::pair<float, int>> order;
        order.reserve(geo.triangles.size());
        for (int i = 0; i < static_cast<int>(geo.triangles.size()); ++i) {
            const auto& t = geo.triangles[i];
            const auto &a = geo.vertices[t.a], &b = geo.vertices[t.b], &c = geo.vertices[t.c];
            order.emplace_back(((a.x + b.x + c.x) * ax + (a.z + b.z + c.z) * az) / 3.0f, i);
        }
        std::sort(order.begin(), order.end());
        const int nseg = std::min<int>(kSegments, static_cast<int>(order.size()));
        std::vector<Group> seg(nseg);
        for (int s = 0; s < nseg; ++s) {
            const size_t lo = order.size() * s / nseg, hi = order.size() * (s + 1) / nseg;
            std::vector<P2> pts;
            for (size_t k = lo; k < hi; ++k) {
                const auto& t = geo.triangles[order[k].second];
                for (int vi : {t.a, t.b, t.c}) {
                    const auto& v = geo.vertices[vi];
                    pts.emplace_back(v.x, v.z);
                    seg[s].ymin = std::min(seg[s].ymin, v.y);
                    seg[s].ymax = std::max(seg[s].ymax, v.y);
                }
            }
            seg[s].outline = hull(std::move(pts));
        }
        // Every run of segments [i, j) merged, and its rectangle's area.
        std::vector<std::vector<Group>> run(nseg + 1, std::vector<Group>(nseg + 1));
        std::vector<std::vector<float>> area(nseg + 1, std::vector<float>(nseg + 1, 0));
        for (int i = 0; i < nseg; ++i) {
            run[i][i + 1] = seg[i];
            area[i][i + 1] = min_rect(seg[i].outline).area();
            for (int j = i + 2; j <= nseg; ++j) {
                run[i][j] = merge(run[i][j - 1], seg[j - 1]);
                area[i][j] = min_rect(run[i][j].outline).area();
            }
        }
        // The best split into k runs for k = 1..max_boxes; take the fewest
        // boxes within 15% of the best.
        float a_k[4] = {1e30f, 1e30f, 1e30f, 1e30f};
        std::vector<Group> g_k[4];
        a_k[1] = area[0][nseg];
        g_k[1] = {run[0][nseg]};
        if (max_boxes >= 2)
            for (int c = 1; c < nseg; ++c)
                if (area[0][c] + area[c][nseg] < a_k[2]) {
                    a_k[2] = area[0][c] + area[c][nseg];
                    g_k[2] = {run[0][c], run[c][nseg]};
                }
        if (max_boxes >= 3)
            for (int c1 = 1; c1 < nseg; ++c1)
                for (int c2 = c1 + 1; c2 < nseg; ++c2)
                    if (area[0][c1] + area[c1][c2] + area[c2][nseg] < a_k[3]) {
                        a_k[3] = area[0][c1] + area[c1][c2] + area[c2][nseg];
                        g_k[3] = {run[0][c1], run[c1][c2], run[c2][nseg]};
                    }
        const float lowest = std::min({a_k[1], a_k[2], a_k[3]});
        int k = 1;
        while (k < 3 && a_k[k] > lowest * 1.15f) ++k;
        if (a_k[k] < best_area) {
            best_area = a_k[k];
            best_groups = g_k[k];
        }
    }

    // One round outline: an upright cylinder.
    if (best_groups.size() == 1 && outline.size() >= 6) {
        const Rect r = min_rect(outline);
        float radius = 0;
        for (const auto& [x, z] : outline)
            radius = std::max(radius, std::hypot(x - r.cx, z - r.cz));
        const float aspect = std::min(r.hx, r.hz) / std::max(1e-6f, std::max(r.hx, r.hz));
        const float circle = static_cast<float>(std::numbers::pi) * radius * radius;
        if (aspect > 0.85f && circle > 0 && fp.outline_area > 0.85f * circle) {
            ObstacleShape s;
            s.cylinder = true;
            s.c[0] = r.cx;
            s.c[1] = fp.ymin;
            s.c[2] = r.cz;
            s.radius = radius;
            s.height = fp.ymax - fp.ymin;
            fp.shapes.push_back(s);
            fp.shapes_area = circle;
            return fp;
        }
    }
    for (const auto& g : best_groups) {
        const ObstacleShape b = box_of(g);
        // dtMarkBoxArea's test: x' = cos(yaw) dx - sin(yaw) dz, z' = sin(yaw) dx + cos(yaw) dz.
        const float cy = std::cos(b.yaw), sy = std::sin(b.yaw);
        const float tol = 1e-3f * (1 + std::max(b.half[0], b.half[2]));
        for (const auto& [x, z] : g.outline) {
            const float dx = x - b.c[0], dz = z - b.c[2];
            if (std::fabs(cy * dx - sy * dz) > b.half[0] + tol || std::fabs(sy * dx + cy * dz) > b.half[2] + tol)
                fp.covered = false;
        }
        fp.shapes.push_back(b);
        fp.shapes_area += 4 * b.half[0] * b.half[2];
    }
    return fp;
}

FootprintStats write_footprints(const CdClientDb& db, const std::filesystem::path& out_sqlite) {
    FootprintStats st;
    std::error_code ec;
    std::filesystem::remove(out_sqlite, ec);
    sqlite3* out = nullptr;
    if (sqlite3_open(out_sqlite.string().c_str(), &out) != SQLITE_OK) {
        sqlite3_close(out);
        throw std::runtime_error("cannot create " + out_sqlite.string());
    }
    auto exec = [&](const char* sql) {
        char* err = nullptr;
        if (sqlite3_exec(out, sql, nullptr, nullptr, &err) != SQLITE_OK) {
            std::string m = err ? err : "?";
            sqlite3_free(err);
            throw std::runtime_error("sqlite: " + m);
        }
    };
    exec("BEGIN;"
         "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);"
         "CREATE TABLE assets (asset TEXT PRIMARY KEY, triangles INTEGER, ymin REAL, ymax REAL,"
         " outline_area REAL, shapes_area REAL);"
         "CREATE TABLE shapes (asset TEXT NOT NULL, idx INTEGER NOT NULL,"
         " kind TEXT NOT NULL CHECK (kind IN ('box', 'cylinder')),"
         " cx REAL, cy REAL, cz REAL, hx REAL, hy REAL, hz REAL, yaw REAL, radius REAL, height REAL,"
         " PRIMARY KEY (asset, idx));"
         "CREATE TABLE lots (lot INTEGER PRIMARY KEY, asset TEXT, component_type INTEGER,"
         " collision_group INTEGER, pc_shape_type INTEGER, static INTEGER);");
    exec("INSERT INTO meta VALUES ('format', 'navmesh-tools footprints 1'),"
         "('space', 'HKX file space, before the object''s scale, rotation and position'),"
         "('box', 'center cx,cy,cz; half extents hx,hy,hz; yaw radians as dtTileCache::addBoxObstacle'),"
         "('cylinder', 'bottom center cx,cy,cz; radius; height, as dtTileCache::addObstacle'),"
         "('asset', 'lowercase, / separators, as PhysicsComponent.physics_asset or hkx_name');");

    sqlite3_stmt *ins_asset = nullptr, *ins_shape = nullptr, *ins_lot = nullptr;
    sqlite3_prepare_v2(out, "INSERT INTO assets VALUES (?,?,?,?,?,?)", -1, &ins_asset, nullptr);
    sqlite3_prepare_v2(out, "INSERT INTO shapes VALUES (?,?,?,?,?,?,?,?,?,?,?,?)", -1, &ins_shape, nullptr);
    sqlite3_prepare_v2(out, "INSERT INTO lots VALUES (?,?,?,?,?,?)", -1, &ins_lot, nullptr);

    std::map<std::string, bool> done; // asset -> has shapes
    for (const auto& lot : db.physics_lots()) {
        if (lot.pc_shape_type != 0) continue; // a primitive, not an HKX
        const std::string asset = normalize_asset_name(lot.physics_asset);
        if (asset.empty() || asset == "no_physics") continue;
        if (!done.count(asset)) {
            const auto file = find_physics_file(db.client_root(), lot.physics_asset);
            if (file.empty()) {
                st.missing++;
                done[asset] = false;
            } else {
                const ObjectGeo geo = load_hkx_collision(file);
                const ObstacleFootprint fp = fit_footprint(geo);
                done[asset] = !fp.shapes.empty();
                if (!fp.covered) st.uncovered++;
                if (fp.shapes.empty()) {
                    st.empty++;
                } else {
                    st.assets++;
                    sqlite3_reset(ins_asset);
                    sqlite3_bind_text(ins_asset, 1, asset.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_int(ins_asset, 2, static_cast<int>(geo.triangles.size()));
                    sqlite3_bind_double(ins_asset, 3, fp.ymin);
                    sqlite3_bind_double(ins_asset, 4, fp.ymax);
                    sqlite3_bind_double(ins_asset, 5, fp.outline_area);
                    sqlite3_bind_double(ins_asset, 6, fp.shapes_area);
                    sqlite3_step(ins_asset);
                    for (size_t i = 0; i < fp.shapes.size(); ++i) {
                        const auto& s = fp.shapes[i];
                        (s.cylinder ? st.cylinders : st.boxes)++;
                        sqlite3_reset(ins_shape);
                        sqlite3_bind_text(ins_shape, 1, asset.c_str(), -1, SQLITE_TRANSIENT);
                        sqlite3_bind_int(ins_shape, 2, static_cast<int>(i));
                        sqlite3_bind_text(ins_shape, 3, s.cylinder ? "cylinder" : "box", -1, SQLITE_STATIC);
                        for (int k = 0; k < 3; ++k) sqlite3_bind_double(ins_shape, 4 + k, s.c[k]);
                        for (int k = 0; k < 3; ++k) {
                            if (s.cylinder) sqlite3_bind_null(ins_shape, 7 + k);
                            else sqlite3_bind_double(ins_shape, 7 + k, s.half[k]);
                        }
                        if (s.cylinder) {
                            sqlite3_bind_null(ins_shape, 10);
                            sqlite3_bind_double(ins_shape, 11, s.radius);
                            sqlite3_bind_double(ins_shape, 12, s.height);
                        } else {
                            sqlite3_bind_double(ins_shape, 10, s.yaw);
                            sqlite3_bind_null(ins_shape, 11);
                            sqlite3_bind_null(ins_shape, 12);
                        }
                        sqlite3_step(ins_shape);
                    }
                }
            }
        }
        if (!done[asset]) continue;
        st.lots++;
        sqlite3_reset(ins_lot);
        sqlite3_bind_int(ins_lot, 1, static_cast<int>(lot.lot));
        sqlite3_bind_text(ins_lot, 2, asset.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins_lot, 3, lot.physics_component_type);
        sqlite3_bind_int(ins_lot, 4, lot.collision_group);
        sqlite3_bind_int(ins_lot, 5, lot.pc_shape_type);
        sqlite3_bind_int(ins_lot, 6, lot.is_static ? 1 : 0);
        sqlite3_step(ins_lot);
    }
    sqlite3_finalize(ins_asset);
    sqlite3_finalize(ins_shape);
    sqlite3_finalize(ins_lot);
    exec("COMMIT;");
    sqlite3_close(out);
    return st;
}

} // namespace navmesh
