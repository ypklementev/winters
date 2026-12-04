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
