#include "giant/sim/stress.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>

namespace giant::sim {

namespace {

struct V {
    double x = 0.0, y = 0.0, z = 0.0;
};
V operator+(const V& a, const V& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(const V& a, const V& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V cross(const V& a, const V& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V times(const V& a, const V& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
V wide(const Vec3& a) { return {static_cast<double>(a.x), static_cast<double>(a.y), static_cast<double>(a.z)}; }
double along(const V& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Pa of pull the mortar of a stone or brick wall stands, whatever it is laid between.
constexpr float k_mortar = 0.1e6f;
constexpr double k_least_size = 0.01; // metres: of a contact, of a lever
constexpr double k_shear_share = 0.4; // shear's stiffness by stretch's

// A bond ready to solve: its springs along and about each axis (the contact lies square to them).
struct Spring {
    u32 bond = 0;
    u32 a = 0, b = 0;
    V ra, rb;       // from each block's middle to the contact
    V pull;         // N a metre moved
    V turn;         // N m a radian turned
};

using Row = std::array<double, 6>;
using Block = std::array<Row, 6>;

// Cholesky, in place (the lower half); false: not one that can be (a block nothing holds).
bool factor(Block& m) {
    for (usize i = 0; i < 6; ++i) {
        for (usize j = 0; j <= i; ++j) {
            double s = m[i][j];
            for (usize k = 0; k < j; ++k) s -= m[i][k] * m[j][k];
            if (i == j) {
                if (!(s > 0.0)) return false;
                m[i][i] = std::sqrt(s);
            } else {
                m[i][j] = s / m[j][j];
            }
        }
    }
    return true;
}
void back(const Block& m, const double* r, double* z) {
    Row y{};
    for (usize i = 0; i < 6; ++i) {
        double s = r[i];
        for (usize k = 0; k < i; ++k) s -= m[i][k] * y[k];
        y[i] = s / m[i][i];
    }
    for (usize i = 6; i-- > 0;) {
        double s = y[i];
        for (usize k = i + 1; k < 6; ++k) s -= m[k][i] * z[k];
        z[i] = s / m[i][i];
    }
}

// The thing in a few dozen lumps, each moving as one: solved outright, it hands the solver the long
// sways of a tall thing that block by block would take it hundreds of steps to find.
class Lumps {
public:
    static constexpr usize k_most = 64;

    Lumps(std::span<const StressBlock> blocks, std::span<const Spring> springs, std::span<const u8> is_free,
          std::span<const u32> first, std::span<const u32> to) {
        const usize n = blocks.size();
        const usize free = static_cast<usize>(std::count(is_free.begin(), is_free.end(), u8{1}));
        if (free < 24) return; // (small: the blocks alone do)
        const usize each = std::max<usize>(8, (free + k_most - 1) / k_most);
        // Lumps of neighbours, grown one after another.
        m_of.assign(n, k_none);
        std::vector<u32> line;
        std::vector<usize> many;
        for (u32 seed = 0; seed < n; ++seed) {
            if (is_free[seed] == 0 || m_of[seed] != k_none) continue;
            const u32 lump = static_cast<u32>(many.size());
            line.assign(1, seed);
            m_of[seed] = lump;
            for (usize at = 0; at < line.size() && line.size() < each; ++at) {
                for (u32 k = first[line[at]]; k < first[line[at] + 1] && line.size() < each; ++k) {
                    if (is_free[to[k]] == 0 || m_of[to[k]] != k_none) continue;
                    m_of[to[k]] = lump;
                    line.push_back(to[k]);
                }
            }
            // (Left over between others: with a neighbour's.)
            if (line.size() < each / 4) {
                u32 other = k_none;
                for (const u32 i : line) {
                    for (u32 k = first[i]; k < first[i + 1]; ++k) {
                        if (is_free[to[k]] != 0 && m_of[to[k]] != lump) other = m_of[to[k]];
                    }
                }
                if (other != k_none) {
                    for (const u32 i : line) m_of[i] = other;
                    many[other] += line.size();
                    continue;
                }
            }
            many.push_back(line.size());
        }
        if (many.size() < 2 || many.size() > 4 * k_most) return;
        std::vector<V> middle(many.size());
        for (u32 i = 0; i < n; ++i) {
            if (m_of[i] == k_none) continue;
            const V c = wide(blocks[i].center);
            const double share = 1.0 / static_cast<double>(many[m_of[i]]);
            middle[m_of[i]] = middle[m_of[i]] + V{c.x * share, c.y * share, c.z * share};
        }
        m_arm.resize(n);
        for (u32 i = 0; i < n; ++i) {
            if (m_of[i] != k_none) m_arm[i] = wide(blocks[i].center) - middle[m_of[i]];
        }
        m_side = many.size() * 6;
        m_whole.assign(m_side * m_side, 0.0);
        for (const Spring& s : springs) {
            const u32 a = m_of[s.a], b = m_of[s.b];
            if (a == b) continue; // (within one, or both the ground's: nothing moves)
            // How the contact's two sides part as each of the twelve moves: by row, x y z then the turn.
            std::array<std::array<double, 12>, 6> part{};
            const auto side = [&](usize from, const V& arm, double sign) {
                const std::array<V, 3> by{cross({1, 0, 0}, arm), cross({0, 1, 0}, arm), cross({0, 0, 1}, arm)};
                for (usize c = 0; c < 3; ++c) {
                    part[c][from + c] = sign;
                    part[c + 3][from + 3 + c] = sign;
                    for (usize d = 0; d < 3; ++d) part[d][from + 3 + c] = sign * along(by[c], static_cast<u32>(d));
                }
            };
            if (a != k_none) side(0, m_arm[s.a] + s.ra, -1.0);
            if (b != k_none) side(6, m_arm[s.b] + s.rb, 1.0);
            const std::array<double, 6> stiff{s.pull.x, s.pull.y, s.pull.z, s.turn.x, s.turn.y, s.turn.z};
            const auto place = [&](usize c) { return c < 6 ? usize{a} * 6 + c : usize{b} * 6 + c - 6; };
            for (usize i = a == k_none ? 6 : 0; i < (b == k_none ? 6u : 12u); ++i) {
                for (usize j = a == k_none ? 6 : 0; j < (b == k_none ? 6u : 12u); ++j) {
                    double x = 0.0;
                    for (usize c = 0; c < 6; ++c) x += part[c][i] * stiff[c] * part[c][j];
                    m_whole[place(i) * m_side + place(j)] += x;
                }
            }
        }
        // Cholesky.
        for (usize i = 0; i < m_side; ++i) {
            double* row = &m_whole[i * m_side];
            for (usize j = 0; j <= i; ++j) {
                const double* other = &m_whole[j * m_side];
                double x = row[j];
                for (usize k = 0; k < j; ++k) x -= row[k] * other[k];
                if (i == j) {
                    if (!(x > 1e-12 * m_whole[i * m_side + i]) || !(x > 0.0)) {
                        m_side = 0;
                        return;
                    }
                    row[i] = std::sqrt(x);
                } else {
                    row[j] = x / other[j];
                }
            }
        }
        m_y.resize(m_side);
    }

    // Adds to z what the lumps make of r.
    void add(const std::vector<double>& r, std::vector<double>& z) {
        if (m_side == 0) return;
        std::fill(m_y.begin(), m_y.end(), 0.0);
        for (usize i = 0; i < m_of.size(); ++i) {
            if (m_of[i] == k_none) continue;
            const double* q = &r[i * 6];
            const V t = cross(m_arm[i], {q[0], q[1], q[2]});
            double* y = &m_y[usize{m_of[i]} * 6];
            y[0] += q[0], y[1] += q[1], y[2] += q[2], y[3] += q[3] + t.x, y[4] += q[4] + t.y, y[5] += q[5] + t.z;
        }
        for (usize i = 0; i < m_side; ++i) {
            const double* row = &m_whole[i * m_side];
            double x = m_y[i];
            for (usize k = 0; k < i; ++k) x -= row[k] * m_y[k];
            m_y[i] = x / row[i];
        }
        for (usize i = m_side; i-- > 0;) { // (by rows: each known one taken off the rest)
            const double* row = &m_whole[i * m_side];
            m_y[i] /= row[i];
            for (usize k = 0; k < i; ++k) m_y[k] -= row[k] * m_y[i];
        }
        for (usize i = 0; i < m_of.size(); ++i) {
            if (m_of[i] == k_none) continue;
            const double* y = &m_y[usize{m_of[i]} * 6];
            const V moved = V{y[0], y[1], y[2]} + cross({y[3], y[4], y[5]}, m_arm[i]);
            double* q = &z[i * 6];
            q[0] += moved.x, q[1] += moved.y, q[2] += moved.z, q[3] += y[3], q[4] += y[4], q[5] += y[5];
        }
    }

private:
    static constexpr u32 k_none = ~0u;
    std::vector<u32> m_of;
    std::vector<V> m_arm; // a block's middle from its lump's
    std::vector<double> m_whole, m_y;
    usize m_side = 0;
};

} // namespace

MaterialStrength strength_of(world::Surface surface) {
    // (Pressed, pulled, sheared, stiffness, safety, the least it bears, metres it hangs out. Concrete's pull is with its steel in it; a
    // house's timbers and a frame's steel are built with more to spare, masonry with less.)
    switch (surface) {
    case world::Surface::stone: return {60.0e6f, 4.0e6f, 8.0e6f, 40.0e9f, 3.0f, k_mortar / 4.0e6f, 3.0f};
    case world::Surface::brick: return {12.0e6f, 0.6e6f, 1.2e6f, 12.0e9f, 2.5f, k_mortar / 0.6e6f, 3.0f};
    case world::Surface::plaster: return {5.0e6f, 0.6e6f, 0.8e6f, 4.0e9f, 2.5f, 0.05f, 2.0f};
    case world::Surface::drywall: return {4.0e6f, 0.8e6f, 0.8e6f, 2.5e9f, 2.5f, 0.05f, 2.5f};
    case world::Surface::glass: return {200.0e6f, 20.0e6f, 20.0e6f, 70.0e9f, 2.5f, 0.02f, 2.0f};
    case world::Surface::wood: return {35.0e6f, 30.0e6f, 6.0e6f, 11.0e9f, 4.0f, 0.005f, 5.0f};
    case world::Surface::metal: return {250.0e6f, 250.0e6f, 150.0e6f, 200.0e9f, 5.0f, 0.005f, 8.0f};
    default: return {30.0e6f, 5.0e6f, 5.0e6f, 25.0e9f, 3.0f, 0.02f, 4.0f};
    }
}

Bending bending_of(world::Surface surface) {
    // (The seam is the whole side of a piece, and little of it is what holds: a beam's flanges, a
    // slab's half per cent of steel, the outer fibres of a trunk, the paper on a plasterboard.)
    switch (surface) {
    case world::Surface::metal: return {0.94f, 2.0e7f, 2.6f, 6.0f};
    case world::Surface::standard: // (not said: weighed as concrete too)
    case world::Surface::concrete: return {0.87f, 2.0e6f, 1.9f, 3.5f};
    case world::Surface::wood: return {0.80f, 3.0e6f, 1.35f, 2.0f};
    case world::Surface::drywall: return {0.66f, 5.0e4f, 1.7f, 2.5f};
    default: return {};
    }
}

world::Surface weaker(world::Surface a, world::Surface b) { return strength_of(a).pulled <= strength_of(b).pulled ? a : b; }

StressSolver::StressSolver(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, const StressSettings& settings)
    : m_blocks(blocks.begin(), blocks.end()), m_bonds(bonds.begin(), bonds.end()), m_settings(settings),
      m_moves(blocks.size() * 6, 0.0) {
    for (StressBlock& b : m_blocks) {
        if (!std::isfinite(b.mass) || b.mass < 0.0f) b.mass = 0.0f;
        if (!finite(b.load)) b.load = {};
    }
}

void StressSolver::set_load(u32 block, const Vec3& load) {
    if (block < m_blocks.size() && finite(load)) m_blocks[block].load = load;
}

StressSolver::Result StressSolver::solve(std::span<const u8> alive, std::span<const u8> cut) {
    Result out;
    out.bonds.resize(m_bonds.size());
    const usize n = m_blocks.size();
    const auto lives = [&](u32 i) { return alive.empty() || (i < alive.size() && alive[i] != 0); };
    const auto usable = [&](usize k) {
        const StressBond& b = m_bonds[k];
        return b.a < n && b.b < n && b.a != b.b && b.axis < 3 && finite(b.at) && (cut.empty() || k >= cut.size() || cut[k] == 0) &&
               lives(b.a) && lives(b.b) && finite(m_blocks[b.a].center) && finite(m_blocks[b.b].center);
    };
    // What has a way to the ground: the rest falls, and has nothing to balance it.
    std::vector<u32> first(n + 1, 0);
    std::vector<u8> uses(m_bonds.size(), 0);
    for (usize k = 0; k < m_bonds.size(); ++k) {
        if (!usable(k)) continue;
        uses[k] = 1;
        ++first[m_bonds[k].a + 1];
        ++first[m_bonds[k].b + 1];
    }
    for (usize i = 0; i < n; ++i) first[i + 1] += first[i];
    std::vector<u32> next(first.begin(), first.end() - 1), to(first[n]);
    for (usize k = 0; k < m_bonds.size(); ++k) {
        if (uses[k] == 0) continue;
        to[next[m_bonds[k].a]++] = m_bonds[k].b;
        to[next[m_bonds[k].b]++] = m_bonds[k].a;
    }
    std::vector<u8> held(n, 0);
    std::vector<u32> walk;
    for (u32 i = 0; i < n; ++i) {
        if (m_blocks[i].fixed && lives(i)) {
            held[i] = 1;
            walk.push_back(i);
        }
    }
    while (!walk.empty()) {
        const u32 i = walk.back();
        walk.pop_back();
        for (u32 k = first[i]; k < first[i + 1]; ++k) {
            if (held[to[k]] != 0) continue;
            held[to[k]] = 1;
            walk.push_back(to[k]);
        }
    }
    // The unknowns: what is held and not itself fixed.
    std::vector<Spring> springs;
    springs.reserve(m_bonds.size());
    std::vector<Block> hold(n, Block{});
    for (usize k = 0; k < m_bonds.size(); ++k) {
        if (uses[k] == 0 || held[m_bonds[k].a] == 0) continue;
        const StressBond& bond = m_bonds[k];
        const double stiff = static_cast<double>(strength_of(bond.surface).stiffness);
        const u32 n0 = bond.axis, t1 = (n0 + 1) % 3, t2 = (n0 + 2) % 3;
        std::array<double, 3> size{};
        for (usize c = 0; c < 3; ++c) size[c] = std::max(static_cast<double>(std::fabs(bond.size[c])), k_least_size);
        const V ca = wide(m_blocks[bond.a].center), cb = wide(m_blocks[bond.b].center), at = wide(bond.at);
        const double lever = std::max(std::fabs(along(cb - ca, n0)), 0.1);
        const double area = size[t1] * size[t2];
        std::array<double, 3> pull{}, turn{};
        pull[n0] = stiff * area / lever;
        pull[t1] = pull[t2] = k_shear_share * pull[n0];
        turn[t1] = stiff * size[t1] * size[t2] * size[t2] * size[t2] / (12.0 * lever);
        turn[t2] = stiff * size[t2] * size[t1] * size[t1] * size[t1] / (12.0 * lever);
        turn[n0] = k_shear_share * (turn[t1] + turn[t2]);
        Spring s;
        s.bond = static_cast<u32>(k);
        s.a = bond.a;
        s.b = bond.b;
        s.ra = at - ca;
        s.rb = at - cb;
        s.pull = {pull[0], pull[1], pull[2]};
        s.turn = {turn[0], turn[1], turn[2]};
        springs.push_back(s);
        // Each block's own six by six (what the solver is preconditioned by).
        const auto add = [&](Block& m, const V& r) {
            // The move of the contact a unit turn about each axis makes: e x r.
            const std::array<V, 3> by{cross({1, 0, 0}, r), cross({0, 1, 0}, r), cross({0, 0, 1}, r)};
            for (usize c = 0; c < 3; ++c) {
                m[c][c] += pull[c];
                m[c + 3][c + 3] += turn[c];
                for (usize d = 0; d < 3; ++d) {
                    const double x = pull[d] * along(by[c], static_cast<u32>(d));
                    m[c + 3][d] += x;
                    m[d][c + 3] += x;
                    for (usize e = 0; e < 3; ++e) m[c + 3][e + 3] += x * along(by[e], static_cast<u32>(d));
                }
            }
        };
        add(hold[s.a], s.ra);
        add(hold[s.b], s.rb);
    }
    std::vector<u32> free;
    std::vector<u8> is_free(n, 0);
    for (u32 i = 0; i < n; ++i) {
        if (held[i] == 0 || m_blocks[i].fixed) continue;
        if (!factor(hold[i])) continue;
        free.push_back(i);
        is_free[i] = 1;
    }
    const auto apply = [&](const std::vector<double>& x, std::vector<double>& y) {
        std::fill(y.begin(), y.end(), 0.0);
        for (const Spring& s : springs) {
            const double* a = &x[usize{s.a} * 6];
            const double* b = &x[usize{s.b} * 6];
            const V ta{a[3], a[4], a[5]}, tb{b[3], b[4], b[5]};
            const V moved = V{b[0] - a[0], b[1] - a[1], b[2] - a[2]} + cross(tb, s.rb) - cross(ta, s.ra);
            const V f = times(s.pull, moved), m = times(s.turn, tb - ta);
            const V qa = cross(s.ra, f) + m, qb = cross(s.rb, f) + m;
            double* ya = &y[usize{s.a} * 6];
            double* yb = &y[usize{s.b} * 6];
            ya[0] -= f.x, ya[1] -= f.y, ya[2] -= f.z, ya[3] -= qa.x, ya[4] -= qa.y, ya[5] -= qa.z;
            yb[0] += f.x, yb[1] += f.y, yb[2] += f.z, yb[3] += qb.x, yb[4] += qb.y, yb[5] += qb.z;
        }
        for (u32 i = 0; i < n; ++i) {
            if (is_free[i] == 0) std::fill_n(&y[usize{i} * 6], 6, 0.0);
        }
    };
    const auto product = [&](const std::vector<double>& a, const std::vector<double>& b) {
        double s = 0.0;
        for (const u32 i : free) {
            for (usize c = 0; c < 6; ++c) s += a[usize{i} * 6 + c] * b[usize{i} * 6 + c];
        }
        return s;
    };
    std::vector<double> &x = m_moves, r(n * 6, 0.0), z(n * 6, 0.0), p(n * 6, 0.0), ap(n * 6, 0.0);
    for (u32 i = 0; i < n; ++i) {
        if (is_free[i] == 0) std::fill_n(&x[usize{i} * 6], 6, 0.0);
    }
    Lumps lumps(m_blocks, springs, is_free, first, to);
    const auto weigh = [&] { // z: r through the blocks' own, and the lumps
        for (const u32 i : free) back(hold[i], &r[usize{i} * 6], &z[usize{i} * 6]);
        lumps.add(r, z);
    };
    for (const u32 i : free) {
        const V load = wide(m_settings.gravity * m_blocks[i].mass + m_blocks[i].load);
        r[usize{i} * 6] = load.x;
        r[usize{i} * 6 + 1] = load.y;
        r[usize{i} * 6 + 2] = load.z;
    }
    weigh();
    const double whole = product(r, z); // the load, measured as the solver measures
    apply(x, ap);
    for (usize i = 0; i < r.size(); ++i) r[i] -= ap[i];
    weigh();
    double rz = product(r, z);
    if (!(rz <= whole)) { // (the last answer is no start: from rest)
        std::fill(x.begin(), x.end(), 0.0);
        for (usize i = 0; i < r.size(); ++i) r[i] += ap[i];
        weigh();
        rz = product(r, z);
    }
    const double enough = static_cast<double>(m_settings.tolerance) * static_cast<double>(m_settings.tolerance) * whole;
    p = z;
    while (whole > 0.0 && rz > enough && out.iterations < m_settings.iterations) {
        apply(p, ap);
        const double pap = product(p, ap);
        if (!(pap > 0.0)) break;
        const double step = rz / pap;
        for (const u32 i : free) {
            for (usize c = usize{i} * 6; c < usize{i} * 6 + 6; ++c) {
                x[c] += step * p[c];
                r[c] -= step * ap[c];
            }
        }
        weigh();
        const double now = product(r, z);
        const double keep = now / rz;
        rz = now;
        for (const u32 i : free) {
            for (usize c = usize{i} * 6; c < usize{i} * 6 + 6; ++c) p[c] = z[c] + keep * p[c];
        }
        ++out.iterations;
    }
    out.unbalanced = whole > 0.0 ? static_cast<float>(std::sqrt(std::max(rz, 0.0) / whole)) : 0.0f;
    // What each bond carries.
    for (const Spring& s : springs) {
        const StressBond& bond = m_bonds[s.bond];
        const double* a = &x[usize{s.a} * 6];
        const double* b = &x[usize{s.b} * 6];
        const V ta{a[3], a[4], a[5]}, tb{b[3], b[4], b[5]};
        const V moved = V{b[0] - a[0], b[1] - a[1], b[2] - a[2]} + cross(tb, s.rb) - cross(ta, s.ra);
        const V f = times(s.pull, moved), m = times(s.turn, tb - ta);
        const u32 n0 = bond.axis, t1 = (n0 + 1) % 3, t2 = (n0 + 2) % 3;
        const double w = std::max(static_cast<double>(std::fabs(bond.size[t1])), k_least_size);
        const double h = std::max(static_cast<double>(std::fabs(bond.size[t2])), k_least_size);
        const double way = along(wide(m_blocks[s.b].center) - wide(m_blocks[s.a].center), n0) >= 0.0 ? 1.0 : -1.0;
        const double stretch = way * along(f, n0) / (w * h);
        const double bend = 6.0 * std::fabs(along(m, t1)) / (w * h * h) + 6.0 * std::fabs(along(m, t2)) / (h * w * w);
        const double shear = std::hypot(along(f, t1), along(f, t2)) / (w * h) +
                             6.0 * std::fabs(along(m, n0)) * std::max(w, h) / (w * h * (w * w + h * h));
        const MaterialStrength stands = strength_of(bond.surface);
        BondStress& o = out.bonds[s.bond];
        o.pressed = static_cast<float>(std::max(0.0, bend - stretch) / static_cast<double>(stands.pressed));
        o.pulled = static_cast<float>(std::max(0.0, bend + stretch) / static_cast<double>(stands.pulled));
        o.sheared = static_cast<float>(shear / static_cast<double>(stands.sheared));
    }
    return out;
}

std::vector<float> bond_capacity(std::span<const StressBond> bonds, std::span<const BondStress> intact, float safety) {
    std::vector<float> carried;
    carried.reserve(bonds.size());
    for (usize i = 0; i < bonds.size() && i < intact.size(); ++i) {
        if (intact[i].most() > 0.0f) carried.push_back(intact[i].most());
    }
    float usual = 0.0f;
    if (!carried.empty()) {
        const auto high = carried.begin() + static_cast<std::ptrdiff_t>(carried.size() * 9 / 10);
        std::nth_element(carried.begin(), high, carried.end());
        usual = *high;
    }
    std::vector<float> out(bonds.size(), 0.0f);
    for (usize i = 0; i < bonds.size(); ++i) {
        const float own = i < intact.size() ? intact[i].most() : 0.0f;
        const float built = strength_of(bonds[i].surface).safety * std::max(own, usual);
        out[i] = std::max(safety, 0.0f) * std::max(built, strength_of(bonds[i].surface).bears);
    }
    return out;
}

namespace {
constexpr float k_stands_on = 0.03f; // metres of a contact, the narrow way, to stand on it
}

std::vector<float> overhang(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, std::span<const u8> alive,
                             std::span<const u8> cut, const Vec3& down) {
    const usize n = blocks.size();
    std::vector<float> out(n, k_hangs_free);
    const float heavy = length(down);
    if (n == 0 || !(heavy > 0.0f)) return out;
    const Vec3 up = down * (-1.0f / heavy);
    const auto lives = [&](u32 i) { return i < n && (alive.empty() || (i < alive.size() && alive[i] != 0)); };
    std::vector<u32> first(n + 1, 0);
    const auto usable = [&](usize k) {
        return (k >= cut.size() || cut[k] <= k_cracked) && bonds[k].a != bonds[k].b && lives(bonds[k].a) && lives(bonds[k].b);
    };
    for (usize k = 0; k < bonds.size(); ++k) {
        if (!usable(k)) continue;
        ++first[bonds[k].a + 1];
        ++first[bonds[k].b + 1];
    }
    for (usize i = 0; i < n; ++i) first[i + 1] += first[i];
    struct Way {
        u32 to = 0;
        float level = 0.0f; // metres across `down`
        bool on = false;    // `to` stands on this one
    };
    std::vector<u32> next(first.begin(), first.end() - 1);
    std::vector<Way> ways(first[n]);
    for (usize k = 0; k < bonds.size(); ++k) {
        if (!usable(k)) continue;
        const StressBond& b = bonds[k];
        const Vec3 to = blocks[b.b].center - blocks[b.a].center;
        const float rise = dot(to, up);
        const Vec3 flat = to - up * rise;
        const float level = length(flat);
        // (A contact lying level, one block over the other.)
        // (Not edge to edge: two pieces that only touch along a line bear nothing on each other.)
        const float least = std::min(std::fabs(b.size[(b.axis + 1u) % 3u]), std::fabs(b.size[(b.axis + 2u) % 3u]));
        const bool lies = b.axis < 3 && std::fabs(b.axis == 0 ? up.x : b.axis == 1 ? up.y : up.z) > 0.7f && least >= k_stands_on;
        float way = level;
        bool well = true;
        if (k < cut.size() && cut[k] == k_cracked) {
            way = k_hangs_free;
            const Vec3 off = blocks[rise > 0.0f ? b.b : b.a].center - b.at;
            const Vec3 face{b.axis == 0 ? 0.0f : b.size[0], b.axis == 1 ? 0.0f : b.size[1], b.axis == 2 ? 0.0f : b.size[2]};
            well = length(off - up * dot(off, up)) <= 0.5f * length(face) + k_on_crack;
        }
        ways[next[b.a]++] = {b.b, way, lies && well && rise > 1.0e-3f};
        ways[next[b.b]++] = {b.a, way, lies && well && rise < -1.0e-3f};
    }
    std::vector<u32> walk;
    for (u32 i = 0; i < n; ++i) {
        if (blocks[i].fixed && lives(i)) {
            out[i] = 0.0f;
            walk.push_back(i);
        }
    }
    while (!walk.empty()) {
        const u32 i = walk.back();
        walk.pop_back();
        for (u32 k = first[i]; k < first[i + 1]; ++k) {
            if (!ways[k].on || out[ways[k].to] == 0.0f) continue;
            out[ways[k].to] = 0.0f;
            walk.push_back(ways[k].to);
        }
    }
    // The rest: the shortest way to one that stands (Dijkstra; ties by index, the same every run).
    using At = std::pair<float, u32>;
    std::priority_queue<At, std::vector<At>, std::greater<At>> open;
    for (u32 i = 0; i < n; ++i) {
        if (out[i] == 0.0f) open.push({0.0f, i});
    }
    while (!open.empty()) {
        const At at = open.top();
        open.pop();
        if (at.first > out[at.second]) continue;
        for (u32 k = first[at.second]; k < first[at.second + 1]; ++k) {
            const float far = at.first + ways[k].level;
            if (far < out[ways[k].to]) {
                out[ways[k].to] = far;
                open.push({far, ways[k].to});
            }
        }
    }
    return out;
}

std::vector<float> may_hang(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, std::span<const float> whole,
                            float safety, std::span<const float> holds) {
    std::vector<float> out(blocks.size(), 0.0f);
    for (usize k = 0; k < bonds.size(); ++k) {
        const float hangs = strength_of(bonds[k].surface).hangs * safety * (k < holds.size() ? holds[k] : 1.0f);
        for (const u32 i : {bonds[k].a, bonds[k].b}) {
            if (i < out.size()) out[i] = std::max(out[i], hangs);
        }
    }
    for (usize i = 0; i < out.size() && i < whole.size(); ++i) {
        out[i] = whole[i] >= k_hangs_free ? k_hangs_free : std::max(out[i], k_hangs_more * whole[i]);
    }
    return out;
}

std::vector<u8> hangs_too_far(std::span<const StressBond> bonds, std::span<const float> hangs, std::span<const float> may,
                              std::span<const u8> cut) {
    const usize n = std::min(hangs.size(), may.size());
    const auto past = [&](u32 i, float by) { return i < n && hangs[i] < k_hangs_free && hangs[i] > may[i] + by; };
    std::vector<u8> out(hangs.size(), 0);
    std::vector<u32> walk;
    for (u32 i = 0; i < n; ++i) {
        if (!past(i, k_hang_well)) continue;
        out[i] = 1;
        walk.push_back(i);
    }
    if (walk.empty()) return out;
    std::vector<std::vector<u32>> next(n); // (few hang so: only theirs)
    for (usize k = 0; k < bonds.size(); ++k) {
        const StressBond& b = bonds[k];
        if (b.a == b.b || (k < cut.size() && cut[k] != 0) || !past(b.a, k_hang_slack) || !past(b.b, k_hang_slack)) continue;
        next[b.a].push_back(b.b);
        next[b.b].push_back(b.a);
    }
    while (!walk.empty()) {
        const u32 i = walk.back();
        walk.pop_back();
        for (const u32 j : next[i]) {
            if (out[j] != 0) continue;
            out[j] = 1;
            walk.push_back(j);
        }
    }
    return out;
}

} // namespace giant::sim
