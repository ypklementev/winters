#include "sim/snowman_look.h"

#include <algorithm>

namespace sim {

namespace {

constexpr const char* kHats[] = {"Ведро", "Цилиндр", "Шапка с помпоном", "Колпак Деда Мороза", "Без шапки"};
constexpr const char* kNoses[] = {"Морковка", "Длинная морковка", "Уголёк", "Красный нос"};
constexpr const char* kFaces[] = {"Улыбка", "Подмигивает", "Удивлён", "Спит", "Румяный"};
constexpr const char* kOutfits[] = {"Пуговицы", "Шарф", "Галстук-бабочка", "Варежки"};
static_assert(std::size(kHats) == static_cast<std::size_t>(Hat::Count));
static_assert(std::size(kNoses) == static_cast<std::size_t>(Nose::Count));
static_assert(std::size(kFaces) == static_cast<std::size_t>(Face::Count));
static_assert(std::size(kOutfits) == static_cast<std::size_t>(Outfit::Count));

std::uint32_t Mix(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

}  // namespace

const char* partName(SnowmanPart p) {
    switch (p) {
        case SnowmanPart::Hat:
            return "Головной убор";
        case SnowmanPart::Nose:
            return "Нос";
        case SnowmanPart::Face:
            return "Лицо";
        case SnowmanPart::Outfit:
            return "Костюм";
    }
    return "";
}

const char* variantName(SnowmanPart p, int v) {
    if (v == variantCount(p)) return "Случайно";
    if (v < 0 || v > variantCount(p)) return "";
    switch (p) {
        case SnowmanPart::Hat:
            return kHats[v];
        case SnowmanPart::Nose:
            return kNoses[v];
        case SnowmanPart::Face:
            return kFaces[v];
        case SnowmanPart::Outfit:
            return kOutfits[v];
    }
    return "";
}

SnowmanStyle sanitize(SnowmanStyle s) {
    for (int i = 0; i < kSnowmanParts; ++i) {
        const int n = variantCount(static_cast<SnowmanPart>(i));
        if (s.part[i] < 0 || s.part[i] > n) s.part[i] = 0;
    }
    return s;
}

SnowmanLook resolveLook(const SnowmanStyle& style, const SnowmanOverride& own, std::uint32_t seed) {
    int v[kSnowmanParts];
    for (int i = 0; i < kSnowmanParts; ++i) {
        const int n = variantCount(static_cast<SnowmanPart>(i));
        int pick = own.part[i] >= 0 && own.part[i] < n ? own.part[i] : style.part[i];
        if (pick < 0 || pick >= n) pick = static_cast<int>(Mix(seed * 4u + static_cast<std::uint32_t>(i) + 1u) % n);
        v[i] = pick;
    }
    return {static_cast<Hat>(v[0]), static_cast<Nose>(v[1]), static_cast<Face>(v[2]), static_cast<Outfit>(v[3])};
}

}  // namespace sim
