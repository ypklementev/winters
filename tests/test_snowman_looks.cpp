// Snowman outfits: the general style from the settings, "random" picks and a
// single snowman's own choices.
#include <cmath>
#include <set>

#include "mini_test.h"
#include "render/shapes.h"
#include "sim/settings_model.h"
#include "test_helpers.h"

using namespace sim;

namespace {

// A world with one snowman standing on the screen bottom; returns its head id.
std::uint32_t worldWithSnowman(World& w, float x = 400.0f) {
    w.setMonitors({th::makeMonitor(0, 0, 1600, 900)});
    w.setWindows({});
    SnowConfig cfg;
    cfg.spawnRate = 0.0f;
    w.setConfig(cfg);
    const std::uint32_t head = w.spawnSnowman({x, 900.0f}, 40.0f);
    th::runSeconds(w, 1.0f);
    return head;
}

}  // namespace

TEST(snowman_style_default_is_the_classic_look) {
    const SnowmanLook l = resolveLook(SnowmanStyle{}, SnowmanOverride{}, 17);
    CHECK(l.hat == Hat::Bucket);
    CHECK(l.nose == Nose::Carrot);
    CHECK(l.face == Face::Smile);
    CHECK(l.outfit == Outfit::Buttons);
}

TEST(snowman_style_random_is_stable_per_snowman_and_varies_between_them) {
    SnowmanStyle s;
    for (int p = 0; p < kSnowmanParts; ++p) s.part[p] = variantCount(static_cast<SnowmanPart>(p));
    std::set<int> hats;
    for (std::uint32_t id = 1; id <= 60; ++id) {
        const SnowmanLook a = resolveLook(s, {}, id);
        const SnowmanLook b = resolveLook(s, {}, id);
        CHECK(a.hat == b.hat && a.nose == b.nose && a.face == b.face && a.outfit == b.outfit);
        CHECK(static_cast<int>(a.hat) < static_cast<int>(Hat::Count));
        CHECK(static_cast<int>(a.outfit) < static_cast<int>(Outfit::Count));
        hats.insert(static_cast<int>(a.hat));
    }
    CHECK(hats.size() == static_cast<std::size_t>(Hat::Count));  // every hat shows up
}

TEST(snowman_override_wins_over_the_style) {
    SnowmanStyle s;
    s[SnowmanPart::Hat] = static_cast<int>(Hat::TopHat);
    s[SnowmanPart::Face] = static_cast<int>(Face::Wink);
    SnowmanOverride own;
    own.part[static_cast<int>(SnowmanPart::Hat)] = static_cast<std::int8_t>(Hat::Santa);
    const SnowmanLook l = resolveLook(s, own, 5);
    CHECK(l.hat == Hat::Santa);   // its own
    CHECK(l.face == Face::Wink);  // as everyone's
    CHECK(!own.empty());
    CHECK(SnowmanOverride{}.empty());
}

TEST(snowman_style_sanitize_and_settings) {
    SnowmanStyle s;
    s.part = {99, -3, static_cast<int>(Face::Count), 2};
    const SnowmanStyle c = sanitize(s);
    CHECK(c[SnowmanPart::Hat] == 0);
    CHECK(c[SnowmanPart::Nose] == 0);
    CHECK(c[SnowmanPart::Face] == static_cast<int>(Face::Count));  // "random" is valid
    CHECK(c[SnowmanPart::Outfit] == 2);
    UserSettings us;
    us.snowman = s;
    CHECK(sanitize(us).snowman == c);
}

TEST(snowman_menu_names_exist_for_every_variant) {
    for (int p = 0; p < kSnowmanParts; ++p) {
        const SnowmanPart part = static_cast<SnowmanPart>(p);
        CHECK(partName(part)[0] != '\0');
        for (int v = 0; v <= variantCount(part); ++v) CHECK(variantName(part, v)[0] != '\0');
        CHECK(variantName(part, variantCount(part) + 1)[0] == '\0');
    }
}

TEST(snowman_spawned_stands_and_is_found_by_its_balls_and_hat) {
    World w(1);
    const std::uint32_t head = worldWithSnowman(w);
    REQUIRE(w.snowmen().size() == 1);
    const Snowman& m = w.snowmen()[0];
    const Snowball& h = w.snowballs()[m.head];
    CHECK(h.id == head);
    CHECK(w.snowmanAt(h.pos) == head);
    CHECK(w.snowmanAt(w.snowballs()[m.base].pos) == head);
    const Vec2 hat{h.pos.x, h.pos.y - h.radius * 1.5f};
    CHECK(w.snowmanAt(hat) == head);
    CHECK(w.hitTest(hat) == HitKind::Snowball);  // the overlay takes the click there
    CHECK(w.snowmanAt({1200.0f, 300.0f}) == 0);
}

TEST(snowman_own_look_is_kept_and_only_for_that_snowman) {
    World w(2);
    const std::uint32_t a = worldWithSnowman(w, 400.0f);
    const std::uint32_t b = w.spawnSnowman({1000.0f, 900.0f}, 40.0f);
    th::runSeconds(w, 1.0f);
    REQUIRE(w.snowmen().size() == 2);

    CHECK(w.setSnowmanPart(a, SnowmanPart::Hat, static_cast<int>(Hat::Beanie)));
    CHECK(w.setSnowmanPart(a, SnowmanPart::Nose, static_cast<int>(Nose::Red)));
    th::runSeconds(w, 2.0f);  // survives steps
    auto lookOfHead = [&](std::uint32_t id) {
        for (const Snowman& m : w.snowmen()) {
            if (w.snowballs()[m.head].id == id) return w.lookOf(m);
        }
        return SnowmanLook{};
    };
    CHECK(lookOfHead(a).hat == Hat::Beanie);
    CHECK(lookOfHead(a).nose == Nose::Red);
    CHECK(lookOfHead(b).hat == Hat::Bucket);

    // The general style changes the others and the parts it didn't choose.
    SnowmanStyle s;
    s[SnowmanPart::Hat] = static_cast<int>(Hat::TopHat);
    s[SnowmanPart::Face] = static_cast<int>(Face::Sleepy);
    w.setSnowmanStyle(s);
    CHECK(lookOfHead(a).hat == Hat::Beanie);
    CHECK(lookOfHead(a).face == Face::Sleepy);
    CHECK(lookOfHead(b).hat == Hat::TopHat);

    // Back to the general look.
    CHECK(w.setSnowmanOverride(a, {}));
    CHECK(lookOfHead(a).hat == Hat::TopHat);

    // A random outfit always changes something.
    for (int i = 0; i < 10; ++i) {
        const SnowmanLook before = lookOfHead(a);
        CHECK(w.randomizeSnowman(a));
        const SnowmanLook after = lookOfHead(a);
        CHECK(before.hat != after.hat || before.nose != after.nose || before.face != after.face ||
              before.outfit != after.outfit);
    }

    // Nothing to change on a ball that isn't a snowman's head.
    CHECK(!w.setSnowmanPart(w.snowballs()[w.snowmen()[0].base].id, SnowmanPart::Hat, 0));
    CHECK(!w.setSnowmanPart(12345, SnowmanPart::Hat, 0));
    // Out-of-range values fall back to "as everyone".
    CHECK(w.setSnowmanPart(b, SnowmanPart::Nose, 42));
    SnowmanOverride own;
    CHECK(w.snowmanOverride(b, &own));
    CHECK(own[SnowmanPart::Nose] == -1);
}

TEST(snowman_every_look_builds_finite_shapes) {
    World w(3);
    const std::uint32_t head = worldWithSnowman(w);
    std::set<std::size_t> counts;
    for (int v = 0; v < 5; ++v) {
        SnowmanOverride own;
        for (int p = 0; p < kSnowmanParts; ++p) {
            own.part[p] = static_cast<std::int8_t>(v % variantCount(static_cast<SnowmanPart>(p)));
        }
        REQUIRE(w.setSnowmanOverride(head, own));
        const std::vector<shapes::Shape> sh = shapes::Build(w);
        REQUIRE(!sh.empty());
        for (const shapes::Shape& s : sh) {
            CHECK(std::isfinite(s.cx) && std::isfinite(s.cy) && std::isfinite(s.angle));
            CHECK(s.halfLength >= s.halfWidth * 0.999f || s.type != shapes::kCapsule);
            CHECK(s.halfWidth > 0.0f);
        }
        counts.insert(sh.size());
    }
    CHECK(counts.size() > 1);  // the looks really differ
}

// --- the round snowman: a big ball on two small legs -------------------------

namespace {

Snowball ballAt(std::uint32_t id, Vec2 pos, float radius, std::uint32_t parent = 0) {
    Snowball b;
    b.id = id;
    b.pos = b.prevPos = pos;
    b.radius = radius;
    b.parent = parent;
    return b;
}

// Legs of radius 10 at y = 890 around x = 500, body of radius `bodyR` on top,
// stuck to the left leg.
std::vector<Snowball> roundSet(float bodyR, float rightLegR = 10.0f, float rightLegY = 890.0f) {
    const float d = bodyR + 10.0f;
    const float y = 890.0f - std::sqrt(d * d - 10.5f * 10.5f);
    return {ballAt(1, {489.5f, 890.0f}, 10.0f), ballAt(2, {510.5f, rightLegY}, rightLegR, 1),
            ballAt(3, {500.0f, y}, bodyR, 1)};
}

void drag(World& w, Vec2 from, Vec2 to, float seconds) {
    const int steps = std::max(1, static_cast<int>(seconds / kFixedDt));
    for (int i = 0; i <= steps; ++i) {
        PointerInput p;
        p.valid = true;
        p.pressed = true;
        p.pos = from + (to - from) * (static_cast<float>(i) / static_cast<float>(steps));
        w.setPointer(p);
        w.step(kFixedDt);
    }
}

void release(World& w, Vec2 at, float seconds) {
    PointerInput p;
    p.valid = true;
    p.pos = at;
    w.setPointer(p);
    th::runSeconds(w, seconds);
    p.pos = {1500.0f, 50.0f};  // out of the way
    w.setPointer(p);
}

World emptyFloor() {
    World w(4);
    w.setMonitors({th::makeMonitor(0, 0, 1600, 900)});
    w.setWindows({});
    SnowConfig cfg;
    cfg.spawnRate = 0.0f;
    w.setConfig(cfg);
    return w;
}

const Snowball& ball(const World& w, std::uint32_t id) {
    return w.snowballs()[static_cast<std::size_t>(findBall(w.snowballs(), id))];
}

}  // namespace

TEST(round_snowman_is_recognised_only_in_the_right_shape) {
    auto found = findRoundSnowmen(roundSet(30.0f));
    REQUIRE(found.size() == 1);
    CHECK(found[0].body == 2 && found[0].legLeft == 0 && found[0].legRight == 1);

    CHECK(findRoundSnowmen(roundSet(12.0f)).empty());              // body not big enough
    CHECK(findRoundSnowmen(roundSet(30.0f, 6.0f)).empty());        // legs too different
    CHECK(findRoundSnowmen(roundSet(30.0f, 10.0f, 880.0f)).empty());  // legs not level
    auto loose = roundSet(30.0f);
    loose[2].parent = 0;  // just lying there, not stuck yet
    CHECK(findRoundSnowmen(loose).empty());
    auto topped = roundSet(30.0f);
    topped.push_back(ballAt(4, {500.0f, topped[2].pos.y - 30.0f - 8.0f}, 8.0f, 3));
    CHECK(findRoundSnowmen(topped).empty());  // something on his head
    // A regular snowman is not a round one and vice versa.
    CHECK(findSnowmen(roundSet(30.0f)).empty());
}

TEST(round_snowman_stands_has_no_outfit_menu_and_is_carried_by_a_leg) {
    World w = emptyFloor();
    const std::uint32_t body = w.spawnRoundSnowman({500.0f, 900.0f}, 12.0f);
    th::runSeconds(w, 3.0f);
    REQUIRE(w.roundSnowmen().size() == 1);
    CHECK(w.snowmen().empty());
    const RoundSnowman m = w.roundSnowmen()[0];
    const Snowball& b = w.snowballs()[m.body];
    CHECK(b.id == body);
    CHECK(b.decoratedAt >= 0.0);
    const Snowball& l = w.snowballs()[m.legLeft];
    const Snowball& r = w.snowballs()[m.legRight];
    CHECK(std::abs(b.pos.x - 0.5f * (l.pos.x + r.pos.x)) < 1.0f);  // sits evenly
    CHECK(std::abs(l.pos.y + l.radius - 900.0f) < 2.0f);           // legs on the floor
    CHECK(std::abs(r.pos.y - l.pos.y) < 0.5f);
    // His pose: legs spread apart, their centres on the body's rim, the body
    // sunk between them but clear of the floor.
    CHECK(r.pos.x - l.pos.x > l.radius + r.radius + 5.0f);
    CHECK(std::abs(length(l.pos - b.pos) - b.radius) < 1.0f);
    CHECK(std::abs(length(r.pos - b.pos) - b.radius) < 1.0f);
    CHECK(b.pos.y + b.radius < 900.0f);
    // No outfit menu for him, but his bucket can be grabbed like a hat.
    CHECK(w.snowmanAt(b.pos) == 0);
    CHECK(w.hitTest({b.pos.x + b.radius * 0.4f, b.pos.y - b.radius * 1.2f}) == HitKind::Snowball);

    // Carry him off by the left leg: everyone comes along.
    const Vec2 from = l.pos;
    const std::uint32_t legId = l.id;
    drag(w, from, from, 0.05f);
    drag(w, from, {from.x + 300.0f, from.y - 2.0f}, 0.8f);
    release(w, {from.x + 300.0f, from.y - 2.0f}, 2.0f);
    REQUIRE(w.roundSnowmen().size() == 1);
    CHECK(ball(w, legId).pos.x > from.x + 250.0f);
    CHECK(ball(w, body).pos.x > from.x + 250.0f);
    CHECK(w.snowballs().size() == 3);
}

TEST(round_snowman_comes_apart_and_is_built_again_by_hand) {
    World w = emptyFloor();
    const std::uint32_t body = w.spawnRoundSnowman({500.0f, 900.0f}, 12.0f);
    th::runSeconds(w, 2.0f);
    REQUIRE(w.roundSnowmen().size() == 1);
    const std::uint32_t rightLeg = w.snowballs()[w.roundSnowmen()[0].legRight].id;

    // Lift the body off and put it down far away: no snowman any more.
    Vec2 p = ball(w, body).pos;
    drag(w, p, p, 0.05f);
    drag(w, p, {900.0f, 700.0f}, 0.6f);
    drag(w, {900.0f, 700.0f}, {900.0f, 862.0f}, 0.4f);
    release(w, {900.0f, 862.0f}, 2.0f);
    CHECK(w.roundSnowmen().empty());
    REQUIRE(w.snowballs().size() == 3);  // the legs it was sunk into are still there
    for (const Snowball& b : w.snowballs()) CHECK(b.pos.y + b.radius <= 901.0f);

    // Move the right leg a little further out: the legs no longer touch.
    p = ball(w, rightLeg).pos;
    drag(w, p, p, 0.05f);
    drag(w, p, {p.x + 6.0f, p.y - 1.0f}, 0.3f);
    release(w, {p.x + 6.0f, p.y - 1.0f}, 1.0f);
    CHECK(ball(w, rightLeg).parent == 0);

    // Put the body back on top: he's back, and both legs are one piece again.
    const Snowball& l = w.snowballs()[0];
    const float mid = 0.5f * (l.pos.x + ball(w, rightLeg).pos.x);
    p = ball(w, body).pos;
    drag(w, p, p, 0.05f);
    drag(w, p, {mid, 750.0f}, 0.6f);
    drag(w, {mid, 750.0f}, {mid, 832.0f}, 0.4f);  // just above the legs, let go
    release(w, {mid, 832.0f}, 2.0f);
    REQUIRE(w.roundSnowmen().size() == 1);
    CHECK(ball(w, rightLeg).parent != 0);
}

TEST(round_snowman_builds_finite_shapes) {
    World w = emptyFloor();
    w.spawnRoundSnowman({500.0f, 900.0f}, 12.0f);
    th::runSeconds(w, 1.0f);
    REQUIRE(w.roundSnowmen().size() == 1);
    const std::vector<shapes::Shape> sh = shapes::Build(w);
    CHECK(sh.size() > 25);
    for (const shapes::Shape& s : sh) {
        CHECK(std::isfinite(s.cx) && std::isfinite(s.cy) && std::isfinite(s.angle));
        CHECK(s.halfWidth > 0.0f);
    }
}
