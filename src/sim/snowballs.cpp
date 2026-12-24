#include "sim/snowballs.h"

#include <algorithm>
#include <cmath>

namespace sim {

namespace {
constexpr float kRestitution = 0.05f;
constexpr float kSteepContact = 0.6f;  // |normal.y| above this => sticky stacking contact
constexpr float kSlideFriction = 0.3f;
constexpr float kSmallerBy = 0.92f;    // each snowman ball must be < 92% of the one below
constexpr float kRoundBodyRatio = 1.4f;  // round snowman: body at least this many leg radii
constexpr float kRoundLegsAlike = 0.25f; // legs differ by at most this (of the bigger one)
constexpr float kRoundLegsLevel = 0.35f; // leg centres differ in height by at most this (of a leg radius)
}  // namespace

int findBall(const std::vector<Snowball>& balls, std::uint32_t id) {
    if (id == 0) return -1;
    for (std::size_t i = 0; i < balls.size(); ++i) {
        if (balls[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

void resolveBallContacts(std::vector<Snowball>& balls, int iterations) {
    const std::size_t n = balls.size();
    for (int it = 0; it < iterations; ++it) {
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i + 1; j < n; ++j) {
                Snowball& a = balls[i];
                Snowball& b = balls[j];
                // Glued together (ids start at 1; 0 means "none").
                if ((a.parent != 0 && a.parent == b.id) || (b.parent != 0 && b.parent == a.id)) continue;
                if (a.pose != 0 && a.pose == b.pose) continue;
                const Vec2 d = b.pos - a.pos;
                const float minD = a.radius + b.radius;
                const float dist2 = dot(d, d);
                if (dist2 >= minD * minD || dist2 < 1e-8f) continue;
                const float dist = std::sqrt(dist2);
                const Vec2 nrm = d * (1.0f / dist);

                const float wa = a.kinematic() ? 0.0f : 1.0f / (a.radius * a.radius);
                const float wb = b.kinematic() ? 0.0f : 1.0f / (b.radius * b.radius);
                const float wsum = wa + wb;
                if (wsum <= 0.0f) continue;
                a.contact = b.contact = true;

                const bool steep = std::abs(nrm.y) > kSteepContact;
                Vec2 corr;
                if (steep) {
                    // Separate vertically only: keeps a ball balanced on top of another.
                    const float need = std::sqrt(std::max(minD * minD - d.x * d.x, 0.0f));
                    corr = {0.0f, (need - std::abs(d.y)) * (d.y >= 0.0f ? 1.0f : -1.0f)};
                } else {
                    corr = nrm * (minD - dist);
                }
                a.pos = a.pos - corr * (wa / wsum);
                b.pos = b.pos + corr * (wb / wsum);

                const Vec2 rv = b.vel - a.vel;
                const float vn = dot(rv, nrm);
                if (vn < 0.0f) {
                    // A ball carried in the hand bumps others but never breaks them.
                    if (!a.held && !b.held) {
                        a.impactSpeed = std::max(a.impactSpeed, -vn);
                        b.impactSpeed = std::max(b.impactSpeed, -vn);
                    }
                    const float jn = -(1.0f + kRestitution) * vn / wsum;
                    a.vel = a.vel - nrm * (jn * wa);
                    b.vel = b.vel + nrm * (jn * wb);
                }
                const Vec2 tng{-nrm.y, nrm.x};
                const float vt = dot(b.vel - a.vel, tng);
                const float jt = -vt / wsum * (steep ? 1.0f : kSlideFriction);
                a.vel = a.vel - tng * (jt * wa);
                b.vel = b.vel + tng * (jt * wb);
            }
        }
    }
}

std::vector<Snowman> findSnowmen(const std::vector<Snowball>& balls) {
    std::vector<Snowman> out;
    // "On top": stuck to it and sitting roughly above its centre. Balls glued
    // to the side don't spoil a snowman (it can stand in a bigger sculpture).
    auto onTop = [&](std::size_t upper, std::size_t lower) {
        const Snowball& u = balls[upper];
        const Snowball& l = balls[lower];
        return u.parent != 0 && u.parent == l.id && u.pos.y < l.pos.y && std::abs(u.pos.x - l.pos.x) <= l.radius * 0.6f;
    };
    auto childOnTop = [&](std::size_t p) {
        int found = -1;
        int count = 0;
        for (std::size_t i = 0; i < balls.size(); ++i) {
            if (i != p && onTop(i, p)) {
                found = static_cast<int>(i);
                ++count;
            }
        }
        return count == 1 ? found : -1;  // a single neat stack only
    };
    auto hasChildOnTop = [&](std::size_t p) {
        for (std::size_t i = 0; i < balls.size(); ++i) {
            if (i != p && onTop(i, p)) return true;
        }
        return false;
    };
    for (std::size_t base = 0; base < balls.size(); ++base) {
        // The base must stand on its own (not be the top of a taller tower).
        if (balls[base].parent != 0) {
            const int under = findBall(balls, balls[base].parent);
            if (under >= 0 && onTop(base, static_cast<std::size_t>(under))) continue;
        }
        const int mid = childOnTop(base);
        if (mid < 0) continue;
        const int head = childOnTop(static_cast<std::size_t>(mid));
        if (head < 0) continue;
        if (hasChildOnTop(static_cast<std::size_t>(head))) continue;  // a fourth ball on top
        const Snowball& b = balls[base];
        const Snowball& m = balls[static_cast<std::size_t>(mid)];
        const Snowball& h = balls[static_cast<std::size_t>(head)];
        if (m.radius > b.radius * kSmallerBy || h.radius > m.radius * kSmallerBy) continue;
        out.push_back({base, static_cast<std::size_t>(mid), static_cast<std::size_t>(head)});
    }
    return out;
}

std::vector<RoundSnowman> findRoundSnowmen(const std::vector<Snowball>& balls) {
    std::vector<RoundSnowman> out;
    for (std::size_t body = 0; body < balls.size(); ++body) {
        const Snowball& b = balls[body];
        if (b.held || b.parent == 0) continue;
        // One touching leg on each side, both lower than the body's centre.
        int left = -1, right = -1;
        bool extra = false;
        for (std::size_t i = 0; i < balls.size(); ++i) {
            const Snowball& l = balls[i];
            if (i == body || l.held) continue;
            if (l.radius * kRoundBodyRatio > b.radius) continue;
            if (length(l.pos - b.pos) > b.radius + l.radius + 2.0f * b.scale) continue;
            if (l.pos.y < b.pos.y + 0.3f * b.radius) continue;
            int& side = l.pos.x < b.pos.x ? left : right;
            if (side >= 0) extra = true;
            side = static_cast<int>(i);
        }
        if (extra || left < 0 || right < 0) continue;
        const Snowball& l = balls[static_cast<std::size_t>(left)];
        const Snowball& r = balls[static_cast<std::size_t>(right)];
        if (b.parent != l.id && b.parent != r.id) continue;
        const float legMax = std::max(l.radius, r.radius);
        if (std::abs(l.radius - r.radius) > kRoundLegsAlike * legMax) continue;
        if (std::abs(l.pos.y - r.pos.y) > kRoundLegsLevel * legMax) continue;
        // Nothing stuck on top of the body (that would be a sculpture, not him).
        bool topped = false;
        for (const Snowball& o : balls) topped = topped || (o.parent == b.id && o.pos.y < b.pos.y);
        if (topped) continue;
        out.push_back({body, static_cast<std::size_t>(left), static_cast<std::size_t>(right)});
    }
    return out;
}

}  // namespace sim
