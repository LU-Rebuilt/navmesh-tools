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
// outline edge. u is its x axis, turned less than a quarter turn from +x.
struct Rect {
    float cx = 0, cz = 0, ux = 1, uz = 0, hx = 0, hz = 0;
    float area() const { return 4 * hx * hz; }
};

Rect min_rect(const std::vector<P2>& h) {
    // Several rectangles can be equally small (a triangle has one on each side).
    // Rounding must not pick among them, so those within kSame of the smallest are
    // equal, and of these the one with the shortest rim, then the least turn, counts.
    constexpr double kSame = 1 + 1e-4;
    struct Candidate { double area, rim, turn, ux, uz, a0, a1, b0, b1; };
    std::vector<Candidate> all;
    all.reserve(h.size() + 1);
    auto try_axis = [&](double ux, double uz) {
        // A quarter turn gives the same rectangle: take the one in [0, 90) degrees.
        while (!(ux > 1e-6 && uz > -1e-6)) {
            const double t = ux;
            ux = -uz;
            uz = t;
        }
        // v = (-uz, ux), as Detour's box z axis for u = (cos y, -sin y).
        Candidate c{0, 0, std::atan2(uz, ux), ux, uz, 1e30, -1e30, 1e30, -1e30};
        for (const auto& [x, z] : h) {
            const double a = x * ux + z * uz, b = z * ux - x * uz;
            c.a0 = std::min(c.a0, a); c.a1 = std::max(c.a1, a);
            c.b0 = std::min(c.b0, b); c.b1 = std::max(c.b1, b);
        }
        c.area = (c.a1 - c.a0) * (c.b1 - c.b0);
        c.rim = (c.a1 - c.a0) + (c.b1 - c.b0);
        all.push_back(c);
    };
    if (h.empty()) return {};
    for (size_t i = 0; i < h.size(); ++i) {
        const auto& p = h[i];
        const auto& q = h[(i + 1) % h.size()];
        const double dx = double(q.first) - p.first, dz = double(q.second) - p.second;
        const double len = std::sqrt(dx * dx + dz * dz);
        if (len > 1e-6) try_axis(dx / len, dz / len);
    }
    if (all.empty()) try_axis(1, 0);
    double area = 1e300, rim = 1e300;
    for (const auto& c : all) area = std::min(area, c.area);
    for (const auto& c : all) if (c.area <= area * kSame) rim = std::min(rim, c.rim);
    const Candidate* best = nullptr;
    for (const auto& c : all)
        if (c.area <= area * kSame && c.rim <= rim * kSame && (!best || c.turn < best->turn)) best = &c;
    const double a = (best->a0 + best->a1) / 2, b = (best->b0 + best->b1) / 2;
    Rect r;
    r.cx = static_cast<float>(a * best->ux - b * best->uz);
    r.cz = static_cast<float>(a * best->uz + b * best->ux);
    r.ux = static_cast<float>(best->ux);
    r.uz = static_cast<float>(best->uz);
    r.hx = static_cast<float>((best->a1 - best->a0) / 2);
    r.hz = static_cast<float>((best->b1 - best->b0) / 2);
    return r;
}

// Part of the collision: its outline seen from above and its height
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

// The collision, cut across an axis. The triangles are clipped at the cuts, so a
// part holds the surface between two places on the axis whatever triangles that
// surface is made of. Sorting whole triangles into parts would not: one long
// triangle then makes its part as long as itself.
class Slices {
public:
    Slices(const ObjectGeo& geo, float ax, float az) : geo_(geo), ax_(ax), az_(az) {
        for (const auto& t : geo.triangles) {
            std::pair<double, double> s{1e300, -1e300};
            for (int v : {t.a, t.b, t.c}) {
                s.first = std::min(s.first, at(geo.vertices[v]));
                s.second = std::max(s.second, at(geo.vertices[v]));
            }
            spans_.push_back(s);
            low = std::min(low, s.first);
            high = std::max(high, s.second);
        }
        // A part takes a little beyond its cuts, so a wall standing in a cut is in
        // both parts, and rounding does not decide where it goes.
        slack_ = (high - low) * 1e-4;
    }

    double low = 1e300, high = -1e300;

    Group between(double from, double to) const {
        from -= slack_;
        to += slack_;
        Group g;
        std::vector<P2> pts;
        auto add = [&](double x, double y, double z) {
            pts.emplace_back(static_cast<float>(x), static_cast<float>(z));
            g.ymin = std::min(g.ymin, static_cast<float>(y));
            g.ymax = std::max(g.ymax, static_cast<float>(y));
        };
        for (size_t i = 0; i < geo_.triangles.size(); ++i) {
            if (spans_[i].second < from || spans_[i].first > to) continue;
            const auto& t = geo_.triangles[i];
            const NavVertex* v[3] = {&geo_.vertices[t.a], &geo_.vertices[t.b], &geo_.vertices[t.c]};
            // The clipped triangle's corners: its own between the cuts, and where its sides cross them
            for (int k = 0; k < 3; ++k) {
                const auto &p = *v[k], &q = *v[(k + 1) % 3];
                const double sp = at(p), sq = at(q);
                if (sp >= from && sp <= to) add(p.x, p.y, p.z);
                for (double cut : {from, to})
                    if ((sp < cut) != (sq < cut)) {
                        const double f = (cut - sp) / (sq - sp);
                        add(p.x + f * (double(q.x) - p.x), p.y + f * (double(q.y) - p.y), p.z + f * (double(q.z) - p.z));
                    }
            }
        }
        g.outline = hull(std::move(pts));
        return g;
    }

private:
    double at(const NavVertex& v) const { return double(v.x) * ax_ + double(v.z) * az_; }

    const ObjectGeo& geo_;
    float ax_, az_;
    double slack_ = 0;
    std::vector<std::pair<double, double>> spans_;
};

// The first places tried for a cut are this many equal parts of the length
constexpr int kSegments = 24;

float area_of(const Group& g) { return g.outline.empty() ? 0.0f : min_rect(g.outline).area(); }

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
    for (const auto& t : geo.triangles)
        for (int i : {t.a, t.b, t.c}) {
            const auto& v = geo.vertices[i];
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
        const Slices slices(geo, axis == 0 ? whole.ux : -whole.uz, axis == 0 ? whole.uz : whole.ux);
        const double length = slices.high - slices.low;
        const int nseg = max_boxes > 1 && length > 0 ? kSegments : 1;
        auto place = [&](int cut) { return slices.low + length * cut / nseg; };
        // Every run of segments [i, j) merged, and its rectangle's area.
        std::vector<std::vector<Group>> run(nseg + 1, std::vector<Group>(nseg + 1));
        std::vector<std::vector<float>> area(nseg + 1, std::vector<float>(nseg + 1, 0));
        for (int i = 0; i < nseg; ++i) run[i][i + 1] = slices.between(place(i), place(i + 1));
        for (int i = 0; i < nseg; ++i)
            for (int j = i + 1; j <= nseg; ++j) {
                if (j > i + 1) run[i][j] = merge(run[i][j - 1], run[j - 1][j]);
                area[i][j] = area_of(run[i][j]);
            }
        // The best split into k runs for k = 1..max_boxes. A later one must be
        // clearly better, so that rounding does not choose between equal ones.
        constexpr float kBetter = 1 - 1e-4f;
        float a_k[4] = {1e30f, 1e30f, 1e30f, 1e30f};
        std::vector<int> cuts_k[4];
        a_k[1] = area[0][nseg];
        if (max_boxes >= 2)
            for (int c = 1; c < nseg; ++c)
                if (area[0][c] + area[c][nseg] < a_k[2] * kBetter) {
                    a_k[2] = area[0][c] + area[c][nseg];
                    cuts_k[2] = {c};
                }
        if (max_boxes >= 3)
            for (int c1 = 1; c1 < nseg; ++c1)
                for (int c2 = c1 + 1; c2 < nseg; ++c2)
                    if (area[0][c1] + area[c1][c2] + area[c2][nseg] < a_k[3] * kBetter) {
                        a_k[3] = area[0][c1] + area[c1][c2] + area[c2][nseg];
                        cuts_k[3] = {c1, c2};
                    }
        // Move each cut in smaller and smaller steps to where the boxes are smallest:
        // the best place, such as the end of a wall, is rarely at a whole segment.
        std::vector<Group> g_k[4];
        g_k[1] = {run[0][nseg]};
        for (int k = 2; k <= max_boxes; ++k) {
            if (cuts_k[k].empty()) continue;
            std::vector<double> cuts = {slices.low};
            for (int c : cuts_k[k]) cuts.push_back(place(c));
            cuts.push_back(slices.high);
            std::vector<Group> groups;
            std::vector<float> areas;
            for (int i = 0; i < k; ++i) {
                groups.push_back(slices.between(cuts[i], cuts[i + 1]));
                areas.push_back(area_of(groups[i]));
            }
            for (double step = length / nseg / 2; step > length / 2000; step /= 2)
                for (int c = 1; c < k; ++c)
                    for (double way : {-step, step}) {
                        const double to = cuts[c] + way;
                        if (to <= cuts[c - 1] || to >= cuts[c + 1]) continue;
                        Group before = slices.between(cuts[c - 1], to), after = slices.between(to, cuts[c + 1]);
                        const float b = area_of(before), a = area_of(after);
                        if (b + a >= (areas[c - 1] + areas[c]) * kBetter) continue;
                        cuts[c] = to;
                        groups[c - 1] = std::move(before);
                        groups[c] = std::move(after);
                        areas[c - 1] = b;
                        areas[c] = a;
                        break;
                    }
            a_k[k] = 0;
            for (float a : areas) a_k[k] += a;
            g_k[k] = std::move(groups);
        }
        // Take the fewest boxes within 15% of the best. For a wall without thickness
        // all areas are next to nothing, and more boxes would gain nothing.
        const float longest = 2 * std::max(whole.hx, whole.hz);
        const float nothing = longest * longest * 1e-4f;
        const float lowest = std::min({a_k[1], a_k[2], a_k[3]});
        int k = 1;
        while (k < 3 && a_k[k] > lowest * 1.15f + nothing) ++k;
        if (a_k[k] < best_area * kBetter) {
            best_area = a_k[k];
            best_groups.clear();
            for (auto& g : g_k[k]) if (!g.outline.empty()) best_groups.push_back(std::move(g));
        }
    }

    // A round outline: one upright cylinder, unless boxes are clearly smaller.
    {
        const Rect r = min_rect(outline);
        float radius = 0;
        for (const auto& [x, z] : outline)
            radius = std::max(radius, std::hypot(x - r.cx, z - r.cz));
        const float aspect = std::min(r.hx, r.hz) / std::max(1e-6f, std::max(r.hx, r.hz));
        const float circle = static_cast<float>(std::numbers::pi) * radius * radius;
        if (aspect > 0.85f && circle > 0 && fp.outline_area > 0.85f * circle &&
            (best_groups.size() == 1 || circle <= best_area * 1.15f)) {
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
