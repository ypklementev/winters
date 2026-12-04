#include "render/shapes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>

#include "sim/world.h"

namespace shapes {

namespace {
// Positional constructor matching the GPU instance layout (last field unused).
Shape mk(float cx, float cy, float hl, float hw, float angle, float r, float g, float b, float alpha, float shine,
         float type, float /*pad*/) {
    return {cx, cy, hl, hw, angle, r, g, b, alpha, shine, static_cast<int>(type)};
}

struct Rgb {
    float r, g, b;
};

// Capsule from a to b (rounded ends included).
void Capsule(std::vector<Shape>& out, sim::Vec2 a, sim::Vec2 b, float halfWidth, Rgb c, float shine, float alpha) {
    const sim::Vec2 d = b - a;
    const float half = sim::length(d) * 0.5f + halfWidth;
    out.push_back(mk((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, half, halfWidth, std::atan2(d.y, d.x), c.r, c.g, c.b,
                     alpha, shine, kCapsule, 0.0f));
}

float Hash01(std::uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<float>(x >> 40) / static_cast<float>(1ull << 24);
}

Rgb BulbColor(sim::GarlandColors colors, std::uint32_t index) {
    static constexpr Rgb kMulti[] = {
        {1.0f, 0.16f, 0.12f}, {0.16f, 0.86f, 0.30f}, {1.0f, 0.78f, 0.12f}, {0.22f, 0.45f, 1.0f}, {0.95f, 0.30f, 0.85f}};
    switch (colors) {
        case sim::GarlandColors::Warm:
            return {1.0f, 0.76f, 0.42f};
        case sim::GarlandColors::Blue:
            return {0.42f, 0.70f, 1.0f};
        default:
            return kMulti[index % 5];
    }
}

// 0..1: how lit a bulb is at time t.
float BulbBrightness(sim::GarlandBlink blink, std::uint64_t windowId, std::uint32_t index, double t) {
    constexpr float kTau = 6.2831853f;
    switch (blink) {
        case sim::GarlandBlink::Steady:
            return 1.0f;
        case sim::GarlandBlink::Twinkle: {
            // Every bulb breathes at its own pace.
            const std::uint64_t key = windowId * 0x100000001B3ull ^ index;
            const float freq = 0.25f + 0.55f * Hash01(key);
            const float phase = kTau * Hash01(key ^ 0xABCDEFull);
            const float w = static_cast<float>(std::fmod(t * freq, 1.0)) * kTau + phase;
            const float v = 0.5f + 0.5f * std::sin(w);
            return 0.12f + 0.88f * v * std::sqrt(v);
        }
        case sim::GarlandBlink::Chase: {
            // Running lights: a wave travels along the window from left to right.
            const float pos = static_cast<float>(index) / 5.0f - static_cast<float>(std::fmod(t * 1.1, 1000.0));
            const float v = 0.5f + 0.5f * std::cos(kTau * pos);
            return 0.12f + 0.88f * v * v * v;
        }
    }
    return 1.0f;
}

void BuildGarlands(const sim::World& world, std::vector<Shape>& out) {
    const sim::GarlandConfig cfg = world.garlandConfig();
    if (!cfg.enabled()) return;
    constexpr Rgb kWire{0.06f, 0.15f, 0.08f};
    constexpr Rgb kSocket{0.10f, 0.22f, 0.12f};
    constexpr int kWireSegments = 8;
    const double t = world.time();
    std::vector<Shape> glows;
    for (const sim::Festoon& f : world.festoons()) {
        const float s = f.scale;
        for (int k = 0; k < kWireSegments; ++k) {
            const float u0 = static_cast<float>(k) / kWireSegments, u1 = static_cast<float>(k + 1) / kWireSegments;
            Capsule(out, f.at(u0), f.at(u1), 0.75f * s, kWire, 0.15f, 1.0f);
        }
        for (int k = 0; k < f.bulbs; ++k) {
            const std::uint32_t index = f.firstBulb + static_cast<std::uint32_t>(k);
            const sim::Vec2 p = f.at((static_cast<float>(k) + 0.5f) / static_cast<float>(f.bulbs));
            // Bulbs hang a little crooked and swing a bit further than the wire.
            const float tilt = (Hash01(f.windowId ^ (index * 7919ull)) - 0.5f) * 0.5f + f.swing * 1.15f;
            const sim::Vec2 d{std::sin(tilt), std::cos(tilt)};
            const float angle = std::atan2(d.y, d.x);
            const Rgb c = BulbColor(cfg.colors, index);
            const float br = BulbBrightness(cfg.blink, f.windowId, index, t);
            const sim::Vec2 socket = p + d * (2.2f * s);
            const sim::Vec2 bulb = p + d * (8.0f * s);
            out.push_back(mk(socket.x, socket.y, 2.2f * s, 1.7f * s, angle, kSocket.r, kSocket.g, kSocket.b, 1.0f,
                             0.3f, kCapsule, 0.0f));
            const float lit = 0.3f + 0.75f * br;
            out.push_back(mk(bulb.x, bulb.y, 4.6f * s, 2.8f * s, angle, c.r * lit, c.g * lit, c.b * lit, 1.0f,
                             0.25f + 0.45f * br, kCapsule, 0.0f));
            if (br > 0.05f) {
                const float r = (9.0f + 6.0f * br) * s;
                glows.push_back(mk(bulb.x, bulb.y, r, r, 0.0f, c.r, c.g, c.b, 0.6f * br, 0.0f, kGlow, 0.0f));
            }
        }
    }
    // Halos last, so a bulb also lights its neighbours' glass and the snow.
    out.insert(out.end(), glows.begin(), glows.end());
}


constexpr Rgb kCoal{0.08f, 0.08f, 0.09f};
constexpr float kPiF = 3.14159265f;

sim::Vec2 Dir(float angle) { return {std::cos(angle), std::sin(angle)}; }

// Decorations pop in when the third ball settles; the look decides the hat,
// nose, face and costume (twig arms are always there).
void BuildSnowman(const sim::World& world, const sim::Snowman& m, std::vector<Shape>& out) {
    const sim::Snowball& head = world.snowballs()[m.head];
    const sim::Snowball& mid = world.snowballs()[m.middle];
    const float age = static_cast<float>(world.time() - head.decoratedAt);
    float k = std::clamp(age / 0.5f, 0.0f, 1.0f);
    k = k * k * (3.0f - 2.0f * k);
    if (k <= 0.0f) return;
    const sim::SnowmanLook look = world.lookOf(m);
    const float rh = head.radius, rm = mid.radius;
    const sim::Vec2 H = head.pos, M = mid.pos;
    auto disc = [&](sim::Vec2 c, Rgb col, float rad, float shine = 0.25f, float alpha = 1.0f) {
        out.push_back(mk(c.x, c.y, rad, rad, 0.0f, col.r, col.g, col.b, alpha, shine, kCapsule, 0.0f));
    };
    // Capsule centred at c along `angle`; halfLength includes the round ends.
    auto bar = [&](sim::Vec2 c, float halfLength, float halfWidth, float angle, Rgb col, float shine) {
        out.push_back(mk(c.x, c.y, std::max(halfLength, halfWidth), halfWidth, angle, col.r, col.g, col.b, 1.0f,
                         shine, kCapsule, 0.0f));
    };
    // A line of coal or ink through the points.
    auto stroke = [&](std::initializer_list<sim::Vec2> pts, float halfWidth, Rgb col) {
        const sim::Vec2* prev = nullptr;
        for (const sim::Vec2& p : pts) {
            if (prev) Capsule(out, *prev, p, halfWidth, col, 0.1f, 1.0f);
            prev = &p;
        }
    };
    auto onHead = [&](float x, float y) { return sim::Vec2{H.x + rh * x, H.y + rh * y}; };

    // --- arms and costume (on the middle ball) ---------------------------------
    sim::Vec2 hands[2];
    for (int i = 0; i < 2; ++i) {
        const float side = i == 0 ? -1.0f : 1.0f;
        const sim::Vec2 from{M.x + side * rm * 0.75f, M.y - rm * 0.15f};
        const float len = rm * 0.9f * k;
        const float ang = side > 0.0f ? -0.45f : kPiF + 0.45f;
        hands[i] = from + Dir(ang) * len;
        out.push_back(mk(from.x + std::cos(ang) * len * 0.5f, from.y + std::sin(ang) * len * 0.5f, len * 0.5f,
                         std::max(1.2f, rm * 0.045f), ang, 0.36f, 0.23f, 0.12f, 1.0f, 0.1f, kCapsule, 0.0f));
    }
    auto buttons = [&](std::initializer_list<float> at) {
        for (float f : at) disc({M.x, M.y + rm * f}, kCoal, rm * 0.09f * k);
    };
    switch (look.outfit) {
        case sim::Outfit::Buttons:
            buttons({-0.45f, 0.0f, 0.45f});
            break;
        case sim::Outfit::Scarf: {
            buttons({0.05f, 0.45f});
            constexpr Rgb kWool{0.82f, 0.13f, 0.16f};
            constexpr Rgb kStripe{0.97f, 0.95f, 0.9f};
            const float w = rh * 0.16f * k;
            // The loose end hangs down the left side (the nose points right).
            const sim::Vec2 t0 = onHead(-0.38f, 0.95f);
            const sim::Vec2 t1{t0.x - rh * 0.16f, t0.y + rm * 0.75f * k};
            Capsule(out, t0, t1, w, kWool, 0.12f, 1.0f);
            const sim::Vec2 td = t1 - t0;
            const float ta = std::atan2(td.y, td.x) + kPiF * 0.5f;
            for (float f : {0.45f, 0.7f}) bar(t0 + td * f, w * 0.95f, std::max(0.8f, rh * 0.035f), ta, kStripe, 0.0f);
            bar(onHead(0.0f, 0.9f), rh * 0.78f * k, w, 0.06f, kWool, 0.15f);
            break;
        }
        case sim::Outfit::BowTie: {
            buttons({-0.3f, 0.12f, 0.52f});
            constexpr Rgb kSilk{0.72f, 0.07f, 0.12f};
            const sim::Vec2 c{H.x, H.y + rh + rm * 0.12f};
            const float hl = rm * 0.17f * k, hw = rm * 0.15f * k;
            // Two triangles pointing at the knot.
            out.push_back(mk(c.x - hl, c.y, hl, hw, 0.0f, kSilk.r, kSilk.g, kSilk.b, 1.0f, 0.0f, kTriangle, 0.0f));
            out.push_back(mk(c.x + hl, c.y, hl, hw, kPiF, kSilk.r, kSilk.g, kSilk.b, 1.0f, 0.0f, kTriangle, 0.0f));
            disc(c, {0.6f, 0.05f, 0.09f}, rm * 0.065f * k, 0.3f);
            break;
        }
        case sim::Outfit::Mittens: {
            buttons({-0.45f, 0.0f, 0.45f});
            constexpr Rgb kKnit{0.2f, 0.42f, 0.85f};
            for (int i = 0; i < 2; ++i) {
                const float side = i == 0 ? -1.0f : 1.0f;
                const float r = std::max(2.0f, rm * 0.13f * k);
                disc(hands[i], kKnit, r, 0.2f);
                disc(hands[i] + sim::Vec2{-side * r * 0.75f, -r * 0.7f}, kKnit, r * 0.48f, 0.2f);  // thumb
                bar(hands[i] - Dir(i == 0 ? kPiF + 0.45f : -0.45f) * r, r * 0.75f, r * 0.32f,
                    (i == 0 ? kPiF + 0.45f : -0.45f) + kPiF * 0.5f, {0.95f, 0.95f, 0.97f}, 0.1f);  // cuff
            }
            break;
        }
        case sim::Outfit::Count:
            break;
    }

    // --- face ----------------------------------------------------------------
    const float eyeY = -0.18f;
    auto eyes = [&](float rad) {
        for (float side : {-1.0f, 1.0f}) disc(onHead(side * 0.32f, eyeY), {0.06f, 0.06f, 0.07f}, rh * rad * k);
    };
    auto smile = [&](float width) {
        for (int d = 0; d < 5; ++d) {
            const float u = (static_cast<float>(d) - 2.0f) / 2.0f;
            disc(onHead(width * 0.17f * static_cast<float>(d - 2), 0.32f + 0.1f * (1.0f - u * u)), {0.1f, 0.1f, 0.11f},
                 rh * 0.055f * k);
        }
    };
    // Closed eye: an arc, ^ (bulge up) or u (bulge down).
    auto closedEye = [&](float side, float bulge) {
        const float x = side * 0.32f;
        const float lw = std::max(0.8f, rh * 0.035f * k);
        stroke({onHead(x - 0.13f * k, eyeY), onHead(x, eyeY + bulge * k), onHead(x + 0.13f * k, eyeY)}, lw, kCoal);
    };
    switch (look.face) {
        case sim::Face::Smile:
            eyes(0.1f);
            smile(1.0f);
            break;
        case sim::Face::Wink:
            disc(onHead(-0.32f, eyeY), {0.06f, 0.06f, 0.07f}, rh * 0.1f * k);
            closedEye(1.0f, -0.07f);
            smile(1.0f);
            break;
        case sim::Face::Surprised: {
            eyes(0.13f);
            const float lw = std::max(0.8f, rh * 0.03f * k);
            for (float side : {-1.0f, 1.0f}) {
                stroke({onHead(side * 0.2f, -0.37f), onHead(side * 0.33f, -0.42f), onHead(side * 0.46f, -0.37f)}, lw,
                       kCoal);
            }
            for (int d = 0; d < 8; ++d) {
                const float a = static_cast<float>(d) * kPiF / 4.0f;
                disc(onHead(-0.04f + 0.13f * std::cos(a) * k, 0.46f + 0.15f * std::sin(a) * k), {0.1f, 0.1f, 0.11f},
                     rh * 0.045f * k);
            }
            break;
        }
        case sim::Face::Sleepy: {
            closedEye(-1.0f, 0.07f);
            closedEye(1.0f, 0.07f);
            for (int d = -1; d <= 1; ++d) {
                disc(onHead(0.12f * static_cast<float>(d), 0.42f), {0.1f, 0.1f, 0.11f}, rh * 0.05f * k);
            }
            // A little "z" floating by.
            const float z = rh * 0.13f * k;
            const sim::Vec2 zc = onHead(1.0f, -1.05f);
            stroke({{zc.x - z, zc.y - z}, {zc.x + z, zc.y - z}, {zc.x - z, zc.y + z}, {zc.x + z, zc.y + z}},
                   std::max(0.8f, rh * 0.035f * k), {0.55f, 0.72f, 0.98f});
            break;
        }
        case sim::Face::Rosy:
            for (float side : {-1.0f, 1.0f}) {
                disc(onHead(side * 0.52f, 0.16f), {1.0f, 0.45f, 0.52f}, rh * 0.15f * k, 0.0f, 0.55f);
            }
            eyes(0.1f);
            smile(1.15f);
            break;
        case sim::Face::Count:
            break;
    }

    // --- nose ----------------------------------------------------------------
    const sim::Vec2 nb = onHead(0.02f, 0.06f);
    auto carrot = [&](float halfLength, float halfWidth, float angle) {
        const float nl = rh * halfLength * k;
        out.push_back(mk(nb.x + std::cos(angle) * nl, nb.y + std::sin(angle) * nl, nl, rh * halfWidth * k, angle,
                         0.98f, 0.52f, 0.12f, 1.0f, 0.0f, kTriangle, 0.0f));
    };
    switch (look.nose) {
        case sim::Nose::Carrot:
            carrot(0.38f, 0.11f, 0.12f);
            break;
        case sim::Nose::LongCarrot:
            carrot(0.72f, 0.1f, 0.05f);
            break;
        case sim::Nose::Coal:
            disc(onHead(0.04f, 0.06f), kCoal, rh * 0.11f * k, 0.4f);
            break;
        case sim::Nose::Red: {
            const sim::Vec2 c = onHead(0.04f, 0.06f);
            const float g = rh * 0.5f * k;
            out.push_back(mk(c.x, c.y, g, g, 0.0f, 1.0f, 0.15f, 0.1f, 0.8f, 0.0f, kGlow, 0.0f));
            disc(c, {0.9f, 0.08f, 0.08f}, rh * 0.15f * k, 0.7f);
            break;
        }
        case sim::Nose::Count:
            break;
    }

    // --- hat (last: it covers the top of the head) ------------------------------
    switch (look.hat) {
        case sim::Hat::Bucket: {
            // Slightly tilted, with a dark rim.
            const float hb = rh * 0.42f * k, bw = rh * 0.62f * k;
            const float tilt = -0.18f;
            const sim::Vec2 bottom = onHead(0.1f, -0.62f);
            const sim::Vec2 up{std::sin(tilt), -std::cos(tilt)};
            const sim::Vec2 bc = bottom + up * hb;
            out.push_back(mk(bc.x, bc.y, bw, hb, tilt, 0.42f, 0.47f, 0.55f, 1.0f, 0.35f, kTrapezoid, 0.0f));
            bar(bottom, bw * 1.06f, std::max(1.0f, rh * 0.06f), tilt, {0.25f, 0.28f, 0.33f}, 0.3f);
            break;
        }
        case sim::Hat::TopHat: {
            const float tilt = -0.12f;
            const sim::Vec2 up{std::sin(tilt), -std::cos(tilt)};
            const sim::Vec2 bottom = onHead(0.06f, -0.68f);
            const float ch = rh * 0.5f * k, cw = rh * 0.46f * k;
            const sim::Vec2 cc = bottom + up * ch;
            out.push_back(mk(cc.x, cc.y, cw, ch, tilt, 0.13f, 0.13f, 0.15f, 1.0f, 0.4f, kTrapezoid, 0.0f));
            bar(bottom + up * (rh * 0.14f * k), cw * 0.97f, std::max(1.0f, rh * 0.075f * k), tilt,
                {0.68f, 0.09f, 0.12f}, 0.2f);
            bar(bottom, rh * 0.78f * k, std::max(1.0f, rh * 0.07f * k), tilt, {0.09f, 0.09f, 0.1f}, 0.3f);
            break;
        }
        case sim::Hat::Beanie: {
            constexpr Rgb kKnit{0.2f, 0.42f, 0.82f};
            constexpr Rgb kWhite{0.96f, 0.96f, 0.98f};
            const float tilt = -0.1f;
            const sim::Vec2 up{std::sin(tilt), -std::cos(tilt)};
            const sim::Vec2 rim = onHead(0.03f, -0.58f);
            const float bh = rh * 0.25f * k;
            const sim::Vec2 body = rim + up * bh;
            out.push_back(mk(body.x, body.y, rh * 0.85f * k, bh, tilt, kKnit.r, kKnit.g, kKnit.b, 1.0f, 0.08f,
                             kTrapezoid, 0.0f));
            // Dome sits on the body's top edge (same width), so they read as one.
            disc(rim + up * (2.0f * bh), kKnit, rh * 0.66f * k, 0.12f);
            bar(rim + up * (rh * 0.68f * k), rh * 0.62f * k, std::max(0.8f, rh * 0.06f * k), tilt, kWhite, 0.1f);
            bar(rim, rh * 0.9f * k, rh * 0.16f * k, tilt, {0.13f, 0.29f, 0.62f}, 0.12f);
            disc(rim + up * (rh * 1.22f * k), kWhite, rh * 0.22f * k, 0.3f);
            break;
        }
        case sim::Hat::Santa: {
            constexpr Rgb kWhite{0.97f, 0.97f, 0.98f};
            const float tilt = 0.22f;  // leans right
            const sim::Vec2 up{std::sin(tilt), -std::cos(tilt)};
            const float axis = std::atan2(up.y, up.x);
            const sim::Vec2 rim = onHead(-0.02f, -0.55f);
            const float hl = rh * 0.62f * k;
            const sim::Vec2 cone = rim + up * hl;
            out.push_back(mk(cone.x, cone.y, hl, rh * 0.8f * k, axis, 0.85f, 0.1f, 0.12f, 1.0f, 0.0f, kTriangle, 0.0f));
            bar(rim, rh * 0.9f * k, rh * 0.17f * k, tilt, kWhite, 0.25f);
            disc(rim + up * (2.0f * hl), kWhite, rh * 0.19f * k, 0.3f);
            break;
        }
        case sim::Hat::None:
        case sim::Hat::Count:
            break;
    }
}


// The round snowman (a big ball on two small legs), after the artwork
// Snowman.svg: body circle centre (136, 137), radius 90 in its units. He looks
// left, wears a red bucket and two odd buttons for eyes. His look is fixed.
void BuildRoundSnowman(const sim::World& world, const sim::RoundSnowman& m, std::vector<Shape>& out) {
    const sim::Snowball& body = world.snowballs()[m.body];
    const float age = static_cast<float>(world.time() - body.decoratedAt);
    float k = std::clamp(age / 0.5f, 0.0f, 1.0f);
    k = k * k * (3.0f - 2.0f * k);
    if (k <= 0.0f) return;
    const float R = body.radius;
    // Artwork units -> screen.
    auto at = [&](float x, float y) {
        return sim::Vec2{body.pos.x + (x - 136.07f) / 90.0f * R, body.pos.y + (y - 137.0f) / 90.0f * R};
    };
    auto u = [&](float v) { return v / 90.0f * R * k; };  // a size, popping in
    auto rgb = [](unsigned hex) {
        return Rgb{static_cast<float>((hex >> 16) & 0xFF) / 255.0f, static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
                   static_cast<float>(hex & 0xFF) / 255.0f};
    };
    auto disc = [&](sim::Vec2 c, Rgb col, float rad, float shine = 0.2f) {
        out.push_back(mk(c.x, c.y, rad, rad, 0.0f, col.r, col.g, col.b, 1.0f, shine, kCapsule, 0.0f));
    };
    auto polyline = [&](std::initializer_list<sim::Vec2> pts, float halfWidth, Rgb col) {
        const sim::Vec2* prev = nullptr;
        for (const sim::Vec2& p : pts) {
            if (prev) Capsule(out, *prev, p, halfWidth, col, 0.1f, 1.0f);
            prev = &p;
        }
    };

    // Twig arms (Hand_L, Hand_R): a stick and three fingers each.
    const Rgb twig = rgb(0x7A4104);
    const float tw = std::max(1.0f, u(3.0f));
    for (const auto& arm : {std::array<sim::Vec2, 5>{at(49.5f, 127.3f), at(22.5f, 121.3f), at(6.0f, 127.3f),
                                                     at(3.0f, 118.8f), at(16.0f, 105.3f)},
                            std::array<sim::Vec2, 5>{at(204.1f, 136.5f), at(250.1f, 124.5f), at(256.1f, 108.0f),
                                                     at(270.1f, 118.0f), at(267.1f, 130.5f)}}) {
        // The stick grows out of the body as he pops in.
        const sim::Vec2 hand = arm[0] + (arm[1] - arm[0]) * k;
        polyline({arm[0], hand}, tw, twig);
        for (int f = 2; f < 5; ++f) polyline({hand, hand + (arm[f] - arm[1]) * k}, tw, twig);
    }

    // Smile: a curve of coal dots (centre x, y, radius).
    static constexpr float kSmile[][3] = {
        {146.6f, 129.0f, 2.5f}, {142.1f, 135.0f, 2.0f}, {135.6f, 140.5f, 2.5f}, {127.6f, 143.5f, 2.5f},
        {120.7f, 146.5f, 3.0f}, {112.6f, 146.5f, 2.5f}, {104.1f, 147.0f, 2.0f}, {95.1f, 146.0f, 2.0f},
        {87.6f, 143.5f, 2.5f},  {80.6f, 140.5f, 2.5f},  {76.1f, 137.0f, 2.0f},  {72.1f, 133.0f, 2.0f},
        {67.6f, 127.5f, 2.5f},  {65.1f, 122.0f, 2.0f},  {64.1f, 117.0f, 2.0f}};
    for (const auto& d : kSmile) disc(at(d[0], d[1]), rgb(0x141414), std::max(0.7f, u(d[2])), 0.15f);

    // Button eyes (Eye_R_2 green, Eye_R blue) with four holes each.
    const Rgb hole{0.9f, 0.94f, 1.0f};
    struct Eye {
        float x, y, r, angle;
        unsigned color;
    };
    for (const Eye& e : {Eye{93.5f, 80.5f, 8.2f, 0.55f, 0x63C637}, Eye{129.4f, 93.3f, 10.6f, -0.9f, 0x2166C1}}) {
        const sim::Vec2 c = at(e.x, e.y);
        disc(c, rgb(e.color), u(e.r), 0.35f);
        const float hr = std::max(0.5f, u(e.r * 0.15f)), hd = u(e.r * 0.3f);
        for (int h = 0; h < 4; ++h) {
            const float a = e.angle + static_cast<float>(h) * 1.5708f;
            disc(c + sim::Vec2{std::cos(a), std::sin(a)} * hd, hole, hr, 0.0f);
        }
    }

    // Carrot nose (Carrot_Nose): pointing left and a little up, outlined.
    {
        const sim::Vec2 base = at(108.0f, 110.0f), tip = at(44.0f, 88.0f);
        const sim::Vec2 d = tip - base;
        const float half = sim::length(d) * 0.5f * k;
        const float ang = std::atan2(d.y, d.x);
        const sim::Vec2 c = base + d * (0.5f * k);
        const float o = std::max(1.0f, u(3.0f));
        const Rgb line = rgb(0x7C270F), fill = rgb(0xFF9B59);
        const sim::Vec2 dir{std::cos(ang), std::sin(ang)};
        out.push_back(mk(c.x + dir.x * o * 0.5f, c.y + dir.y * o * 0.5f, half + o * 1.6f, u(13.0f) + o * 1.3f, ang,
                         line.r, line.g, line.b, 1.0f, 0.0f, kTriangle, 0.0f));
        out.push_back(mk(c.x, c.y, half, u(13.0f), ang, fill.r, fill.g, fill.b, 1.0f, 0.0f, kTriangle, 0.0f));
    }

    // Red bucket (Bucket): upside down on the right of the top, leaning
    // right, outlined, with a dent line across.
    {
        const float tilt = 0.36f;
        const sim::Vec2 up{std::sin(tilt), -std::cos(tilt)};
        const sim::Vec2 bottom = at(154.5f, 62.0f);
        const float hw = u(25.0f), hl = u(36.5f), o = std::max(1.0f, u(3.0f));
        const sim::Vec2 c = bottom + up * hw;
        const Rgb line = rgb(0x810F0D), fill = rgb(0xFF4848);
        out.push_back(mk(c.x, c.y, hl + o * 1.2f, hw + o, tilt, line.r, line.g, line.b, 1.0f, 0.0f, kTrapezoid, 0.0f));
        out.push_back(mk(c.x, c.y, hl, hw, tilt, fill.r, fill.g, fill.b, 1.0f, 0.15f, kTrapezoid, 0.0f));
        const sim::Vec2 a = c + (at(128.8f, 39.7f) - c) * k, b = c + (at(147.7f, 37.6f) - c) * k,
                        e = c + (at(166.7f, 44.6f) - c) * k;
        polyline({a, b, e}, std::max(0.7f, u(3.0f)), line);
    }
}

}  // namespace

std::vector<Shape> Build(const sim::World& world) {
    std::vector<Shape> out;
    BuildGarlands(world, out);
    for (const sim::Snowman& m : world.snowmen()) BuildSnowman(world, m, out);
    for (const sim::RoundSnowman& m : world.roundSnowmen()) BuildRoundSnowman(world, m, out);

    // The wiper: arm, blade holder, rubber blade and the pivot cap. While it
    // moves, the outer half of the blade flexes back against the motion and
    // fading copies trail behind it (motion blur), like a real wiper's smear.
    const sim::Wiper& wp = world.wiper();
    if (wp.enabled()) {
        const float sc = wp.scale();
        const sim::Vec2 pv = wp.pivot();
        const float L = wp.length();
        const float w = wp.angularVelocity();
        const float lag = std::clamp(-w * 0.011f, -0.07f, 0.07f);
        auto capsule = [&](sim::Vec2 a, sim::Vec2 b, float halfWidth, float r, float g, float bl, float shine,
                           float alpha) {
            const sim::Vec2 d = b - a;
            const float half = sim::length(d) * 0.5f + halfWidth;
            out.push_back(mk((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, half, halfWidth, std::atan2(d.y, d.x), r, g,
                             bl, alpha, shine, 0.0f, 0.0f));
        };
        auto drawWiper = [&](float angle, float bend, float alpha) {
            const sim::Vec2 d0 = sim::Wiper::direction(angle);
            const sim::Vec2 d1 = sim::Wiper::direction(angle + bend);
            const sim::Vec2 p1 = pv + d0 * (L * sim::Wiper::kBladeStart);  // blade start
            const sim::Vec2 pm = pv + d0 * (L * 0.62f);                      // flex point
            const sim::Vec2 p2 = pm + d1 * (L * 0.38f);                      // tip
            // Holder sits slightly offset from the arm, like on a car.
            const sim::Vec2 n0 = sim::Vec2{d0.y, -d0.x} * (3.0f * sc);
            const sim::Vec2 n1 = sim::Vec2{d1.y, -d1.x} * (3.0f * sc);
            capsule(p1 + n0, pm + n0, 2.0f * sc, 0.16f, 0.17f, 0.19f, 0.35f, alpha);
            capsule(pm + n1, p2 + n1, 2.0f * sc, 0.16f, 0.17f, 0.19f, 0.35f, alpha);
            capsule(p1, pm, wp.bladeHalfWidth(), 0.05f, 0.05f, 0.06f, 0.18f, alpha);
            capsule(pm, p2, wp.bladeHalfWidth(), 0.05f, 0.05f, 0.06f, 0.18f, alpha);
            capsule(pv, pm, 2.6f * sc, 0.13f, 0.14f, 0.16f, 0.45f, alpha);
            capsule(pm, p2, 2.6f * sc, 0.13f, 0.14f, 0.16f, 0.45f, alpha);
        };
        // Trail: copies at earlier angles over the last ~35 ms, fading out.
        constexpr int kTrail = 7;
        constexpr float kTrailTime = 0.035f;
        if (std::abs(w) > 0.4f) {
            for (int k = kTrail; k >= 1; --k) {
                const float t = static_cast<float>(k) / static_cast<float>(kTrail);
                const float alpha = 0.26f * (1.0f - t) + 0.04f;
                drawWiper(wp.angle() - w * kTrailTime * t, lag * (1.0f - 0.5f * t), alpha);
            }
        }
        drawWiper(wp.angle(), lag, 1.0f);
        const float pr = wp.pivotRadius();
        out.push_back(mk(pv.x, pv.y, pr * 0.75f, pr * 0.75f, 0.0f, 0.2f, 0.21f, 0.24f, 1.0f, 0.5f, 0.0f, 0.0f));
        out.push_back(mk(pv.x, pv.y, pr * 0.32f, pr * 0.32f, 0.0f, 0.08f, 0.08f, 0.09f, 1.0f, 0.2f, 0.0f, 0.0f));
    }
    return out;
}

}  // namespace shapes
