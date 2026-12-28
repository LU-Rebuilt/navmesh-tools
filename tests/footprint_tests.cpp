// The boxes and cylinders of the obstacle table: the same surface gives the same shapes however
// it is divided into triangles, and every point of the surface is in one of them.

#include "footprints.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <numbers>
#include <string>
#include <vector>

using namespace navmesh;

static int failures = 0;
#define CHECK(x, what) do { if (!(x)) { std::printf("%s:%d: %s: failed: %s\n", __FILE__, __LINE__, std::string(what).c_str(), #x); ++failures; } } while (0)

using Tri = std::array<NavVertex, 3>;
using Surface = std::vector<Tri>;

static NavVertex mix(const NavVertex& a, const NavVertex& b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

// A four-cornered face, divided along one of its diagonals
static void quad(Surface& s, const NavVertex& a, const NavVertex& b, const NavVertex& c, const NavVertex& d, bool other) {
    if (other) { s.push_back({a, b, d}); s.push_back({b, c, d}); }
    else { s.push_back({a, b, c}); s.push_back({a, c, d}); }
}

static void box(Surface& s, float x0, float x1, float y0, float y1, float z0, float z1, bool other) {
    const NavVertex p[8] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}};
    for (const auto& f : {std::array{0, 1, 2, 3}, std::array{4, 7, 6, 5}, std::array{0, 4, 5, 1}, std::array{1, 5, 6, 2}, std::array{2, 6, 7, 3}, std::array{3, 7, 4, 0}})
        quad(s, p[f[0]], p[f[1]], p[f[2]], p[f[3]], other);
}

static void turn(Surface& s, float by) {
    for (auto& t : s) for (auto& v : t) v = {v.x * std::cos(by) + v.z * std::sin(by), v.y, -v.x * std::sin(by) + v.z * std::cos(by)};
}

// Every triangle in four, at places of its sides that are not the middle
static Surface finer(const Surface& s, float at) {
    Surface out;
    for (const auto& [a, b, c] : s) {
        const auto ab = mix(a, b, at), bc = mix(b, c, at), ca = mix(c, a, at);
        out.push_back({a, ab, ca}); out.push_back({ab, b, bc}); out.push_back({ca, bc, c}); out.push_back({ab, bc, ca});
    }
    return out;
}

// Many triangles in one end of the surface, few in the other
static Surface uneven(const Surface& s) {
    Surface out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i % 3) { out.push_back(s[i]); continue; }
        const auto part = finer(finer(finer({s[i]}, 0.3f), 0.6f), 0.5f);
        out.insert(out.end(), part.begin(), part.end());
    }
    std::reverse(out.begin(), out.end());
    return out;
}

static ObjectGeo geoOf(const Surface& s) {
    ObjectGeo g;
    for (const auto& t : s) {
        const int base = static_cast<int>(g.vertices.size());
        g.vertices.insert(g.vertices.end(), t.begin(), t.end());
        g.triangles.push_back({base, base + 1, base + 2});
    }
    return g;
}

// In a shape by Detour's own tests, dtMarkBoxArea and dtMarkCylinderArea
static bool inside(const ObstacleShape& s, const NavVertex& p, float by) {
    const float dx = p.x - s.c[0], dz = p.z - s.c[2];
    if (s.cylinder) return std::hypot(dx, dz) <= s.radius + by && p.y >= s.c[1] - by && p.y <= s.c[1] + s.height + by;
    const float c = std::cos(s.yaw), n = std::sin(s.yaw);
    return std::fabs(c * dx - n * dz) <= s.half[0] + by && std::fabs(n * dx + c * dz) <= s.half[2] + by && std::fabs(p.y - s.c[1]) <= s.half[1] + by;
}

static void covers(const ObstacleFootprint& f, const Surface& s, const std::string& what) {
    int out = 0;
    for (const auto& [a, b, c] : s)
        for (int i = 0; i <= 60; ++i) for (int k = 0; k <= 60 - i; ++k) {
            const float u = static_cast<float>(i) / 60, v = static_cast<float>(k) / 60;
            const NavVertex p = {a.x + (b.x - a.x) * u + (c.x - a.x) * v, a.y + (b.y - a.y) * u + (c.y - a.y) * v, a.z + (b.z - a.z) * u + (c.z - a.z) * v};
            out += std::none_of(f.shapes.begin(), f.shapes.end(), [&](const auto& shape) { return inside(shape, p, 1e-3f); });
        }
    CHECK(out == 0 && f.covered, what);
}

static void same(const ObstacleFootprint& a, const ObstacleFootprint& b, float by, const std::string& what) {
    CHECK(a.shapes.size() == b.shapes.size(), what);
    if (a.shapes.size() != b.shapes.size()) return;
    for (size_t i = 0; i < a.shapes.size(); ++i) {
        const auto &p = a.shapes[i], &q = b.shapes[i];
        CHECK(p.cylinder == q.cylinder, what);
        for (int k = 0; k < 3; ++k) CHECK(std::fabs(p.c[k] - q.c[k]) <= by && std::fabs(p.half[k] - q.half[k]) <= by, what);
        CHECK(std::fabs(p.yaw - q.yaw) <= by && std::fabs(p.radius - q.radius) <= by && std::fabs(p.height - q.height) <= by, what);
    }
}

int main() {
    // Each surface, with its faces divided along the one or the other diagonal
    const std::vector<std::pair<const char*, std::function<Surface(bool)>>> surfaces = {
        {"L", [](bool o) { Surface s; box(s, 0, 20, 0, 3, 0, 1, o); box(s, 0, 1, 0, 5, 1, 12, o); return s; }},
        // A long narrow hallway with a wide room in it: triangles as long as the hallway
        {"hallway", [](bool o) { Surface s; box(s, -50, 30, 0, 4, -1, 1, o); box(s, 30, 41, 0, 9, -14, 14, o); box(s, 41, 60, 0, 4, -1, 1, o); return s; }},
        {"U", [](bool o) { Surface s; box(s, 0, 1, 0, 3, 0, 10, o); box(s, 1, 14, 0, 3, 0, 1, o); box(s, 14, 15, 0, 3, 0, 10, o); return s; }},
        {"box", [](bool o) { Surface s; box(s, 2, 7, 1, 3, 4, 9, o); return s; }},
        {"wall without thickness", [](bool o) { Surface s; quad(s, {0, 0, 0}, {8, 0, 0}, {8, 5, 0}, {0, 5, 0}, o); return s; }},
        {"wedge", [](bool) {  // three equally small rectangles fit around it
            Surface s;
            const NavVertex a{0, 0, 0}, b{6, 0, 0}, c{3, 0, 5.2f}, up{3, 4, 1.7f};
            s = {{a, b, c}, {a, up, b}, {b, up, c}, {c, up, a}};
            return s;
        }},
        {"round", [](bool o) {
            Surface s;
            for (int i = 0; i < 24; ++i) {
                const float p = i * std::numbers::pi_v<float> / 12, q = (i + 1) * std::numbers::pi_v<float> / 12;
                const NavVertex a{5 + 2 * std::cos(p), 0, 2 * std::sin(p)}, b{5 + 2 * std::cos(q), 0, 2 * std::sin(q)};
                quad(s, a, b, {b.x, 6, b.z}, {a.x, 6, a.z}, o);
                s.push_back({a, b, {5, 0, 0}});
            }
            return s;
        }},
    };
    for (const auto& [name, make] : surfaces)
        for (float by : {0.0f, 0.4f, 2.0f}) {
            Surface one = make(false), other = make(true);
            turn(one, by);
            turn(other, by);
            const std::string what = std::string(name) + " turned " + std::to_string(by);
            const auto fit = fit_footprint(geoOf(one));
            CHECK(!fit.shapes.empty(), what);
            covers(fit, one, what);
            int way = 0;
            for (const auto& s : {other, finer(one, 0.5f), finer(finer(other, 0.3f), 0.7f), uneven(one), uneven(other)}) {
                const auto f = fit_footprint(geoOf(s));
                same(fit, f, 0.02f, what + ", division " + std::to_string(++way));
                covers(f, one, what);
            }
        }

    // The parts of these surfaces are boxes, so three boxes fit them closely
    CHECK(fit_footprint(geoOf(surfaces[0].second(false))).shapes_area < 1.03f * (20 + 11), "L");
    CHECK(fit_footprint(geoOf(surfaces[1].second(false))).shapes_area < 1.03f * (160 + 308 + 38), "hallway");
    CHECK(fit_footprint(geoOf(surfaces[2].second(false))).shapes_area < 1.03f * (10 + 13 + 10), "U");
    CHECK(fit_footprint(geoOf(surfaces[3].second(false))).shapes.size() == 1, "box");
    CHECK(fit_footprint(geoOf(surfaces[4].second(false))).shapes.size() == 1, "wall");
    const auto round = fit_footprint(geoOf(surfaces[6].second(false)));
    CHECK(round.shapes.size() == 1 && round.shapes[0].cylinder && std::fabs(round.shapes[0].radius - 2) < 0.03f, "round");
    return failures != 0;
}
