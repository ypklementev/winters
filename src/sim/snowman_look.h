// Snowman outfits: hat, nose, face and costume. The general style comes from
// the settings (each part can also be "random", picked per snowman); any
// snowman can override parts of it for itself (kept on its head ball, never
// saved).
#pragma once

#include <array>
#include <cstdint>

namespace sim {

enum class SnowmanPart { Hat = 0, Nose = 1, Face = 2, Outfit = 3 };
constexpr int kSnowmanParts = 4;

enum class Hat { Bucket = 0, TopHat, Beanie, Santa, None, Count };
enum class Nose { Carrot = 0, LongCarrot, Coal, Red, Count };
enum class Face { Smile = 0, Wink, Surprised, Sleepy, Rosy, Count };
enum class Outfit { Buttons = 0, Scarf, BowTie, Mittens, Count };

// Number of variants of a part (not counting "random").
constexpr int variantCount(SnowmanPart p) {
    switch (p) {
        case SnowmanPart::Hat:
            return static_cast<int>(Hat::Count);
        case SnowmanPart::Nose:
            return static_cast<int>(Nose::Count);
        case SnowmanPart::Face:
            return static_cast<int>(Face::Count);
        case SnowmanPart::Outfit:
            return static_cast<int>(Outfit::Count);
    }
    return 1;
}

// Menu labels (UTF-8). variantName(p, variantCount(p)) is "random".
const char* partName(SnowmanPart p);
const char* variantName(SnowmanPart p, int v);

// The general style from the settings: per part a variant, or
// variantCount(part) for "random" (a different pick for every snowman).
struct SnowmanStyle {
    std::array<int, kSnowmanParts> part{};  // all classic: bucket, carrot, smile, buttons

    int& operator[](SnowmanPart p) { return part[static_cast<int>(p)]; }
    int operator[](SnowmanPart p) const { return part[static_cast<int>(p)]; }
    bool operator==(const SnowmanStyle& o) const { return part == o.part; }
};

// One snowman's own choices: -1 = as in the general style.
struct SnowmanOverride {
    std::array<std::int8_t, kSnowmanParts> part{-1, -1, -1, -1};

    int operator[](SnowmanPart p) const { return part[static_cast<int>(p)]; }
    bool empty() const { return part == SnowmanOverride{}.part; }
};

// What a snowman actually wears.
struct SnowmanLook {
    Hat hat = Hat::Bucket;
    Nose nose = Nose::Carrot;
    Face face = Face::Smile;
    Outfit outfit = Outfit::Buttons;
};

SnowmanStyle sanitize(SnowmanStyle s);

// `seed` (the head ball's id) keeps "random" picks stable for a snowman.
SnowmanLook resolveLook(const SnowmanStyle& style, const SnowmanOverride& own, std::uint32_t seed);

}  // namespace sim
