#include "sim/world.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "sim/flake_shapes.h"

namespace sim {

namespace {

// --- falling flakes (logical px; multiplied by the monitor scale) ----------
constexpr float kFloorBucket = 32.0f;          // column width of the floor table
constexpr float kMixedFloor = -1.0e30f;        // floor table marker: compute exactly
constexpr float kAverageFall = 42.0f;          // for prewarm density
constexpr float kCullSlack = 64.0f;
constexpr float kCullAbove = 300.0f;           // updrafts may lift flakes this far above the top
constexpr std::size_t kDebrisReserve = 15000;  // pool room for collapse/sweep/erosion debris
constexpr float kBigFlakeChance = 0.045f;      // share of large near crystals/plates/clumps

// --- lying snow ------------------------------------------------------------
constexpr float kCellWidth = 2.0f;     // px per height-map cell
constexpr float kMaxPile = 60.0f;      // max pile height
constexpr float kMaxSlope = 0.7f;      // tan(angle of repose) ~ 35 degrees
constexpr int kRelaxIterations = 2;
constexpr float kMinHeadroom = 6.0f;   // edges this close to the screen top hold no snow
constexpr float kSpillMass = 0.8f;     // snow per particle sliding off an edge
constexpr float kClumpMass = 1.2f;     // minimum snow per particle when a pile collapses
constexpr int kMaxCollapseParticles = 2500;
constexpr float kMaxInheritSpeed = 2500.0f;  // cap for "window yanked away" debris speed
constexpr std::uint64_t kGroundIdBase = 0xF1A4E00000000000ull;

// --- wind erosion ("drifting snow") -----------------------------------------
constexpr float kErosionThreshold = 35.0f;  // wind px/s below which nothing is blown off
constexpr float kErosionRate = 0.00025f;    // px^2 per px of edge per s, per px/s of excess wind
constexpr float kErosionMass = 0.6f;

// --- mitten (cursor) ----------------------------------------------------------
constexpr float kMittenRadius = 20.0f;
constexpr float kMittenMinSpeed = 60.0f;  // px/s; slower movement doesn't sweep
constexpr float kMittenMass = 0.8f;
constexpr float kMittenMaxJump = 400.0f;  // longer moves are teleports, not sweeps
constexpr float kWakeReach = 3.5f;        // air wake radius, in mitten radii
constexpr float kWakeStrength = 0.35f;
constexpr float kFlingSpeed = 1400.0f;    // faster swipes fling snow; slower ones push it into a ball
constexpr float kPlowStartMass = 65.0f;   // pushed snow needed before a ball appears
constexpr float kPlowForget = 0.6f;       // s without pushing before gathered snow is dropped
constexpr float kPushMemory = 0.3f;       // s a ball counts as "being pushed"

// --- wiper -------------------------------------------------------------------------
constexpr float kWiperMaxFling = 1600.0f;
constexpr float kWiperMass = 0.8f;

// --- snowballs ------------------------------------------------------------------
constexpr float kGravity = 1800.0f;
constexpr float kBallStartRadius = 4.0f;
constexpr float kBallMaxRadius = 90.0f;
constexpr float kBallGrow = 1.5f;  // area gained per area of snow rolled up
constexpr float kBallBite = 0.3f;  // snow depth picked up per px rolled
constexpr std::size_t kMaxBalls = 60;
constexpr std::size_t kMaxBallsUnlimited = 250;
constexpr float kBallMaxThrow = 2500.0f;
constexpr float kShatterSpeed = 900.0f;   // impact speed that breaks a ball (~220 px drop)
constexpr float kStickDelay = 0.15f;      // s a ball must rest on another before sticking
constexpr float kMergeDepth = 0.2f;   // stuck balls sink this much (of the smaller radius) into each other
constexpr float kMergeTime = 0.25f;   // s, time constant of that settling
constexpr float kStickSpeed = 40.0f;      // max relative speed to count as resting

// Visual size of a clump carrying `mass` px^2 of snow.
float debrisRadius(float mass, float scale) {
    const float r = 0.75f * std::sqrt(mass / (scale * scale)) * scale;
    return std::clamp(r, 0.6f * scale, 2.4f * scale);
}

}  // namespace

World::World(std::uint64_t seed) : flakes_(cfg_.maxFlakes + kDebrisReserve), rng_(seed) {}

// ============================================================================
// Configuration & layout
// ============================================================================

void World::setConfig(const SnowConfig& cfg) {
    const bool ezTurnedOn = cfg.onlyWindows && !cfg_.onlyWindows;
    cfg_ = cfg;
    if (ezTurnedOn) {
        // What already lies at the bottom of the screens falls away.
        for (Surface& s : surfaces_) {
            if (!holdsSnow(s)) collapseAll(s, {});
        }
    }
    const std::size_t cap = cfg_.maxFlakes + kDebrisReserve;
    if (flakes_.capacity() != cap) flakes_.setCapacity(cap);
}


void World::setMonitors(std::vector<Monitor> monitors) {
    monitors_ = std::move(monitors);
    bounds_ = {};
    for (const auto& m : monitors_) bounds_ = unite(bounds_, m.bounds);
    air_.configure(bounds_);
    rebuildFloors();
    air_.update(time_, windNow_, cfg_.turbulence);

    // Screen bottoms: drop the old ones, add one per monitor.
    surfaces_.erase(std::remove_if(surfaces_.begin(), surfaces_.end(),
                                   [](const Surface& s) { return s.ground; }),
                    surfaces_.end());
    for (std::size_t i = 0; i < monitors_.size(); ++i) {
        const RectF& b = monitors_[i].bounds;
        surfaces_.push_back(
            makeSurface(kGroundIdBase + i, {b.left, b.bottom, b.right, b.bottom + 1.0f}, true, false));
    }
    recomputeVisibility();
    rebuildIndex();
    cull();
}

Surface World::makeSurface(std::uint64_t id, const RectF& rect, bool ground, bool taskbar) {
    Surface s;
    s.id = id;
    s.rect = rect;
    s.ground = ground;
    s.taskbar = taskbar;
    s.scale = scaleAt({(rect.left + rect.right) * 0.5f, rect.top - 1.0f});
    const float cw = kCellWidth * s.scale;
    const auto cells = static_cast<std::size_t>(std::max(1.0f, std::ceil(rect.width() / cw)));
    s.pile = Heightmap(cells, cw);
    s.lastSeen = time_;
    return s;
}

void World::setWindows(const std::vector<WindowInfo>& windows) {
    std::unordered_map<std::uint64_t, std::size_t> old;
    old.reserve(surfaces_.size());
    for (std::size_t i = 0; i < surfaces_.size(); ++i) {
        if (!surfaces_[i].ground) old.emplace(surfaces_[i].id, i);
    }
    std::vector<bool> used(surfaces_.size(), false);

    std::vector<Surface> next;
    next.reserve(windows.size() + monitors_.size());
    for (const WindowInfo& w : windows) {
        if (w.rect.empty()) continue;
        auto it = old.find(w.id);
        if (it == old.end() || used[it->second]) {
            next.push_back(makeSurface(w.id, w.rect, false, w.taskbar));
            next.back().cornerRadius = w.cornerRadius;
            continue;
        }
        used[it->second] = true;
        Surface s = std::move(surfaces_[it->second]);
        const bool topChanged = std::abs(s.rect.top - w.rect.top) > 0.5f;
        const bool leftChanged = std::abs(s.rect.left - w.rect.left) > 0.5f;
        const bool widthChanged = std::abs(s.rect.width() - w.rect.width()) > 0.5f;
        if (topChanged || (leftChanged && !widthChanged)) {
            // Moved: the snow falls off where it was, flung along if yanked.
            const float since = std::max(static_cast<float>(time_ - s.lastSeen), kFixedDt);
            Vec2 vel{(w.rect.left - s.rect.left) / since, (w.rect.top - s.rect.top) / since};
            const float sp = length(vel);
            const float maxSp = kMaxInheritSpeed * s.scale;
            if (sp > maxSp) vel = vel * (maxSp / sp);
            collapseAll(s, vel * 0.8f);
            Surface fresh = makeSurface(w.id, w.rect, false, w.taskbar);
            fresh.spillCarry = 0.0f;
            s = std::move(fresh);
        } else if (widthChanged) {
            const float cw = s.pile.cellWidth();
            s.pile.resample(static_cast<std::size_t>(std::max(1.0f, std::ceil(w.rect.width() / cw))));
            s.rect = w.rect;
            s.settled = false;
        } else {
            s.rect = w.rect;  // sub-pixel / bottom-only change
        }
        s.taskbar = w.taskbar;
        s.cornerRadius = w.cornerRadius;
        s.lastSeen = time_;
        next.push_back(std::move(s));
    }

    // Closed / minimized / hidden windows: everything falls.
    for (std::size_t i = 0; i < surfaces_.size(); ++i) {
        if (surfaces_[i].ground || used[i]) continue;
        collapseAll(surfaces_[i], {});
    }
    for (Surface& s : surfaces_) {
        if (s.ground) next.push_back(std::move(s));
    }
    surfaces_ = std::move(next);
    recomputeVisibility();
    rebuildIndex();
}

void World::recomputeVisibility() {
    std::vector<RectF> windowOccluders;  // windows above the current one
    std::vector<RectF> groundOccluders;  // taskbars + monitors continuing below
    for (const Surface& s : surfaces_) {
        if (s.taskbar) groundOccluders.push_back(s.rect);
    }

    for (std::size_t k = 0; k < surfaces_.size(); ++k) {
        Surface& s = surfaces_[k];
        std::vector<Span> spans;
        if (s.ground) {
            std::vector<RectF> occ = groundOccluders;
            // A screen bottom that continues into a monitor below isn't a floor.
            for (const Monitor& m : monitors_) {
                if (m.bounds.top >= s.edgeY() - 0.5f) occ.push_back(m.bounds);
            }
            spans = visibleEdgeSpans(s.rect.left, s.rect.right, s.edgeY(), occ, monitors_, 0.0f);
        } else {
            // Rounded corners hold no snow: only the straight part of the edge does.
            const float inset = std::clamp(s.cornerRadius, 0.0f, s.rect.width() * 0.5f);
            spans = visibleEdgeSpans(s.rect.left + inset, s.rect.right - inset, s.edgeY(), windowOccluders, monitors_,
                                     kMinHeadroom * s.scale);
            windowOccluders.push_back(s.rect);
        }

        // Mark cells; snow on cells that just became hidden falls down.
        std::size_t span = 0;
        std::size_t runStart = 0;
        bool inRun = false;
        for (std::size_t i = 0; i < s.pile.size(); ++i) {
            const float cx = s.cellCenterX(i);
            while (span < spans.size() && spans[span].right <= cx) ++span;
            const bool vis = span < spans.size() && spans[span].left <= cx;
            const bool hide = !vis && s.pile.height(i) > 0.0f;
            if (hide && !inRun) {
                runStart = i;
                inRun = true;
            } else if (!hide && inRun) {
                collapseCells(s, runStart, i, {});
                inRun = false;
            }
            s.pile.setVisible(i, vis);
        }
        if (inRun) collapseCells(s, runStart, s.pile.size(), {});
        s.settled = false;
    }
}

void World::rebuildIndex() { index_.build(surfaces_, bounds_); }

// ============================================================================
// Helpers
// ============================================================================

float World::averageScale() const {
    if (monitors_.empty()) return 1.0f;
    float s = 0.0f;
    for (const auto& m : monitors_) s += m.scale;
    return s / static_cast<float>(monitors_.size());
}

float World::scaleAt(Vec2 p) const {
    for (const auto& m : monitors_) {
        if (m.bounds.contains(p)) return m.scale;
    }
    // Off-screen: use the horizontally nearest monitor.
    float best = 1e30f;
    float scale = averageScale();
    for (const auto& m : monitors_) {
        const float d = p.x < m.bounds.left ? m.bounds.left - p.x
                        : p.x >= m.bounds.right ? p.x - m.bounds.right
                                                : 0.0f;
        if (d < best) {
            best = d;
            scale = m.scale;
        }
    }
    return scale;
}

float World::computeWind() const {
    if (cfg_.wind == 0.0f) return 0.0f;
    const float g = cfg_.gustiness;
    const double t = time_;
    const float gust = static_cast<float>(0.55 * std::sin(0.31 * t) + 0.3 * std::sin(0.97 * t + 1.3) +
                                          0.15 * std::sin(2.3 * t + 0.4));
    return cfg_.wind * std::max(0.1f, 1.0f + g * gust);
}


float World::lyingArea() const {
    float a = 0.0f;
    for (const Surface& s : surfaces_) a += s.pile.totalArea();
    return a;
}

float World::pileCap(const Surface& s) const {
    const float normal = kMaxPile * s.scale;
    if (!cfg_.unlimited) return normal;
    // Up to the top of the screens, leaving a little headroom.
    return std::max(normal, s.edgeY() - bounds_.top - kMinHeadroom * s.scale);
}

bool World::holdingSnowball() const {
    return std::any_of(balls_.begin(), balls_.end(), [](const Snowball& b) { return b.held; });
}

FlakeSpawn World::makeFlake(float x, float y, float scale) {
    FlakeSpawn f;
    // Depth: far flakes are smaller, slower and fainter (parallax).
    const float z = rng_.uniform();
    const bool big = z > 0.55f && rng_.uniform() < kBigFlakeChance / 0.45f;
    float r;  // logical radius
    FlakeShape shape;
    if (big) {
        r = rng_.uniform(3.0f, 6.0f);
        const float pick = rng_.uniform();
        shape = pick < 0.45f ? FlakeShape::Crystal : pick < 0.7f ? FlakeShape::Plate : FlakeShape::Clump;
    } else {
        r = (0.6f + 1.2f * z) * rng_.uniform(0.8f, 1.25f);
        shape = r > 1.3f && rng_.uniform() < 0.35f ? FlakeShape::Clump : FlakeShape::Speck;
    }
    const float depthSpeed = 0.65f + 0.45f * z;
    f.radius = r * scale;
    f.fallSpeed = (24.0f + 14.0f * std::sqrt(r) + rng_.uniform(0.0f, 10.0f)) * depthSpeed * scale;
    // Small grains follow the air closely; big crystals are sluggish.
    f.response = std::clamp(5.5f - 1.1f * r, 1.4f, 5.0f);
    const bool flat = shape == FlakeShape::Crystal || shape == FlakeShape::Plate;
    f.flutterAmp = (flat ? rng_.uniform(10.0f, 24.0f) : rng_.uniform(2.0f, 9.0f)) * scale;
    f.flutterFreq = flat ? rng_.uniform(1.2f, 2.6f) : rng_.uniform(0.6f, 1.8f);
    f.phase = rng_.uniform(0.0f, 2.0f * kPi);
    f.angle = rng_.uniform(0.0f, 2.0f * kPi);
    f.spin = rng_.uniform(-1.6f, 1.6f);
    f.tumbles = flat;
    f.alpha = big ? 0.95f : 0.6f + 0.4f * z;
    f.scale = scale;
    f.mass = cfg_.flakeMass * std::min(r * r, 4.0f) * scale * scale;
    f.sprite = static_cast<std::uint16_t>(spriteIndex(shape, rng_.next()));
    f.pos = {x, y};
    f.vel = {windNow_ * scale, f.fallSpeed};
    return f;
}

void World::addDebris(float x, float y, Vec2 vel, float mass, float scale) {
    FlakeSpawn f;
    f.pos = {x, y};
    f.vel = vel;
    f.radius = debrisRadius(mass, scale);
    f.fallSpeed = rng_.uniform(55.0f, 95.0f) * scale;
    f.response = rng_.uniform(1.2f, 2.2f);
    f.flutterAmp = rng_.uniform(2.0f, 6.0f) * scale;
    f.flutterFreq = rng_.uniform(0.8f, 2.0f);
    f.phase = rng_.uniform(0.0f, 2.0f * kPi);
    f.angle = rng_.uniform(0.0f, 2.0f * kPi);
    f.spin = rng_.uniform(-3.0f, 3.0f);
    f.alpha = 0.95f;
    f.scale = scale;
    f.mass = mass;
    f.sprite = static_cast<std::uint16_t>(
        spriteIndex(rng_.uniform() < 0.6f ? FlakeShape::Speck : FlakeShape::Clump, rng_.next()));
    flakes_.add(f);
}

// ============================================================================
// Falling snow
// ============================================================================

void World::spawn(float dt) {
    // floor(expected + U) gives the right mean without per-monitor state.
    auto count = [&](float logicalWidth) {
        const float expected = cfg_.spawnRate * logicalWidth / 1000.0f * dt;
        return static_cast<int>(expected + rng_.uniform());
    };

    for (std::size_t mi = 0; mi < monitors_.size(); ++mi) {
        const Monitor& m = monitors_[mi];
        const int n = count(m.bounds.width() / m.scale);
        for (int i = 0; i < n && spawnRoom(); ++i) {
            const float x = rng_.uniform(m.bounds.left, m.bounds.right);
            // A monitor directly above already feeds this column.
            bool covered = false;
            for (std::size_t mj = 0; mj < monitors_.size(); ++mj) {
                if (mj != mi && monitors_[mj].bounds.contains({x, m.bounds.top - 1.0f})) {
                    covered = true;
                    break;
                }
            }
            if (covered) continue;
            FlakeSpawn f = makeFlake(x, 0.0f, m.scale);
            f.pos.y = m.bounds.top - f.radius;
            flakes_.add(f);
        }
    }

    // With wind, snow also blows in from the upwind side. Influx through a
    // vertical edge = density * wind speed * height, where density is
    // spawnRate / fall speed. Injected right at the edge, so no invisible band.
    if (cfg_.wind != 0.0f) {
        for (const Monitor& m : monitors_) {
            const float edgeX = cfg_.wind > 0.0f ? m.bounds.left : m.bounds.right;
            // Only screen edges with nothing beside them (neighbours feed the rest).
            const float probeX = cfg_.wind > 0.0f ? edgeX - 1.0f : edgeX + 1.0f;
            const float logicalH = m.bounds.height() / m.scale;
            const float influx = cfg_.spawnRate / 1000.0f * std::abs(windNow_) / kAverageFall * logicalH * dt;
            const int n = static_cast<int>(influx + rng_.uniform());
            for (int k = 0; k < n && spawnRoom(); ++k) {
                const float y = rng_.uniform(m.bounds.top, m.bounds.bottom);
                bool covered = false;
                for (const Monitor& o : monitors_) {
                    if (&o != &m && o.bounds.contains({probeX, y})) covered = true;
                }
                if (covered) continue;
                FlakeSpawn f = makeFlake(edgeX, y, m.scale);
                f.pos.x = cfg_.wind > 0.0f ? edgeX - f.radius * 2.0f : edgeX + f.radius * 2.0f;
                f.vel.x = windNow_ * m.scale;
                flakes_.add(f);
            }
        }
    }
}

void World::prewarm() {
    for (const auto& m : monitors_) {
        const float logicalWidth = m.bounds.width() / m.scale;
        const float avgFall = kAverageFall * m.scale;
        const float crossTime = m.bounds.height() / avgFall;
        const int n = static_cast<int>(cfg_.spawnRate * logicalWidth / 1000.0f * crossTime);
        for (int i = 0; i < n && spawnRoom(); ++i) {
            flakes_.add(makeFlake(rng_.uniform(m.bounds.left, m.bounds.right),
                                  rng_.uniform(m.bounds.top, m.bounds.bottom), m.scale));
        }
    }
}

void World::rebuildFloors() {
    floors_.clear();
    if (bounds_.empty()) return;
    const auto n = static_cast<std::size_t>(std::ceil(bounds_.width() / kFloorBucket)) + 1;
    floors_.assign(n, bounds_.bottom);
    for (std::size_t b = 0; b < n; ++b) {
        const float x0 = bounds_.left + static_cast<float>(b) * kFloorBucket;
        const float x1 = x0 + kFloorBucket;
        float lo = 1e30f, hi = -1e30f;
        bool partial = false;
        for (const auto& m : monitors_) {
            if (m.bounds.left >= x1 || m.bounds.right <= x0) continue;
            lo = std::min(lo, m.bounds.bottom);
            hi = std::max(hi, m.bounds.bottom);
            if (m.bounds.left > x0 || m.bounds.right < x1) partial = true;
        }
        if (hi < -1e29f) continue;  // gap between monitors: virtual bottom
        // Buckets straddling monitors of different heights need the exact test.
        floors_[b] = (partial && lo != hi) ? kMixedFloor : hi;
    }
}

float World::exactFloor(float x) const {
    float floor = -1e30f;
    for (const auto& m : monitors_) {
        if (m.bounds.containsX(x)) floor = std::max(floor, m.bounds.bottom);
    }
    return floor > -1e30f ? floor : bounds_.bottom;
}

bool World::outOfWorld(float x, float y, float r) const {
    if (x < bounds_.left - kCullSlack || x > bounds_.right + kCullSlack) return true;
    if (y < bounds_.top - kCullAbove) return true;
    const auto b = static_cast<std::size_t>(std::max(0.0f, (x - bounds_.left) / kFloorBucket));
    float floor = b < floors_.size() ? floors_[b] : bounds_.bottom;
    if (floor == kMixedFloor) floor = exactFloor(x);
    return y - r > floor;
}

void World::cull() {
    for (std::size_t i = 0; i < flakes_.size();) {
        if (outOfWorld(flakes_.x[i], flakes_.y[i], flakes_.radius[i])) {
            flakes_.remove(i);
        } else {
            ++i;
        }
    }
}


void World::landFlakes() {
    for (std::size_t i = 0; i < flakes_.size();) {
        const float x = flakes_.x[i];
        const float r = flakes_.radius[i];
        const float y0 = flakes_.py[i] + r * 0.5f;
        const float y1 = flakes_.y[i] + r * 0.5f;
        int best = -1;
        float bestLine = kNoSurface;
        if (y1 > y0) {
            for (std::uint32_t si : index_.at(x)) {
                // Cheap reject: the snow line lies within [edge - maxPile, edge].
                const Surface& cand = surfaces_[si];
                if (!holdsSnow(cand)) continue;
                const float edge = cand.rect.top;
                if (y0 > edge || y1 < edge - pileCap(cand)) continue;
                const float line = cand.lineAt(x);
                if (line != kNoSurface && y0 <= line && y1 >= line && line < bestLine) {
                    bestLine = line;
                    best = static_cast<int>(si);
                }
            }
        }
        if (best < 0) {
            // Not landed: drop it if it left the screens (fused cull pass).
            if (outOfWorld(x, flakes_.y[i], r)) {
                flakes_.remove(i);
            } else {
                ++i;
            }
            continue;
        }
        Surface& s = surfaces_[static_cast<std::size_t>(best)];
        s.pile.deposit(x - s.rect.left, std::max(r, s.pile.cellWidth()), flakes_.mass[i], pileCap(s));
        s.settled = false;
        flakes_.remove(i);
    }
}

// ============================================================================
// Lying snow
// ============================================================================

void World::collapseCells(Surface& s, std::size_t i0, std::size_t i1, Vec2 vel) {
    const float cw = s.pile.cellWidth();
    float total = 0.0f;
    for (std::size_t i = i0; i < i1; ++i) total += s.pile.height(i) * cw;
    if (total <= 0.0f) return;

    const float s2 = s.scale * s.scale;
    const std::size_t room = flakes_.capacity() - flakes_.size();
    const float budget = static_cast<float>(std::min<std::size_t>(room, kMaxCollapseParticles));
    const float per = budget >= 1.0f ? std::max(kClumpMass * s2, total / budget) : total + 1.0f;

    float carry = 0.0f;
    for (std::size_t i = i0; i < i1; ++i) {
        const float h = s.pile.height(i);
        if (h <= 0.0f) continue;
        carry += h * cw;
        while (carry >= per) {
            const float x = s.cellCenterX(i) + rng_.uniform(-0.5f, 0.5f) * cw;
            const float y = s.edgeY() - rng_.uniform() * h;
            const Vec2 v = vel + Vec2{rng_.uniform(-25.0f, 25.0f), rng_.uniform(-30.0f, 10.0f)} * s.scale;
            addDebris(x, y, v, per, s.scale);
            carry -= per;
        }
        s.pile.setHeight(i, 0.0f);
    }
    s.settled = false;
}

void World::relaxPiles() {
    for (Surface& s : surfaces_) {
        if (s.settled) continue;
        spillScratch_.clear();
        s.settled = !s.pile.relax(kMaxSlope, kRelaxIterations, spillScratch_);
        const float unit = kSpillMass * s.scale * s.scale;
        const float width = s.pile.cellWidth() * static_cast<float>(s.pile.size());
        for (const auto& sp : spillScratch_) {
            s.spillCarry += sp.area;
            while (s.spillCarry >= unit) {
                const float dir = sp.localX < width * 0.5f ? -1.0f : 1.0f;
                const Vec2 v{dir * rng_.uniform(5.0f, 25.0f) * s.scale, rng_.uniform(0.0f, 20.0f) * s.scale};
                addDebris(s.rect.left + sp.localX, s.edgeY() - 1.0f, v, unit, s.scale);
                s.spillCarry -= unit;
            }
        }
    }
}

void World::erodePiles(float dt) {
    const float w = std::abs(windNow_);
    if (w <= kErosionThreshold) return;
    const int dir = windNow_ > 0.0f ? 1 : -1;
    constexpr int kTries = 3;
    for (Surface& s : surfaces_) {
        const std::size_t n = s.pile.size();
        if (n < 3) continue;
        const float cw = s.pile.cellWidth();
        const float budget = kErosionRate * (w - kErosionThreshold) * static_cast<float>(n) * cw * dt * s.scale;
        const float unit = kErosionMass * s.scale * s.scale;
        for (int t = 0; t < kTries; ++t) {
            const auto i = static_cast<std::size_t>(rng_.uniform() * static_cast<float>(n - 2)) + 1;
            const float h = s.pile.height(i);
            if (!s.pile.visible(i) || h < s.scale) continue;
            // Only crests and windward faces lose snow; lee sides are sheltered.
            const std::size_t up = static_cast<std::size_t>(static_cast<int>(i) - dir);
            if (s.pile.visible(up) && s.pile.height(up) > h + 0.3f * s.scale) continue;
            const float taken = s.pile.lowerTo(i, h - std::min(budget / kTries / cw, h * 0.3f));
            if (taken <= 0.0f) continue;
            s.settled = false;
            s.erosionCarry += taken;
            while (s.erosionCarry >= unit) {
                const Vec2 v{windNow_ * s.scale * rng_.uniform(0.6f, 1.0f), -rng_.uniform(10.0f, 45.0f) * s.scale};
                addDebris(s.cellCenterX(i), s.edgeY() - h - 1.0f, v, unit, s.scale);
                s.erosionCarry -= unit;
            }
        }
    }
}

// ============================================================================
// Mitten (cursor sweeping)
// ============================================================================

void World::applyMitten() {
    if (!pointer_.valid || holdingSomething()) return;
    if (time_ - lastPlowTime_ > kPlowForget) plowCarry_ = 0.0f;
    // Two hands: normally the cursor brushes snow off and passes through
    // snowballs (they move only when grabbed); with Ctrl+Alt it's a plow
    // that pushes snow into balls and shoves balls around.
    const bool plowMode = pointer_.sculpt;
    const Vec2 b = pointer_.pos;
    Vec2 a = havePrevPointer_ ? prevPointer_ : b;
    const float scale = scaleAt(b);
    const float R = kMittenRadius * scale;
    const float speed = length(pointer_.vel);
    if (length(b - a) > kMittenMaxJump * scale) a = b;
    const Vec2 seg = b - a;
    const float segLen2 = dot(seg, seg);
    auto distToSeg = [&](Vec2 p) {
        const float t = segLen2 > 0.0f ? std::clamp(dot(p - a, seg) / segLen2, 0.0f, 1.0f) : 0.0f;
        return length(p - (a + seg * t));
    };

    // Without Ctrl+Alt the cursor passes through balls: they and snowmen
    // move only when grabbed.
    for (Snowball& ball : balls_) {
        if (ball.held || !plowMode) continue;
        // Solid pusher (only while moving, so a ball just let go of isn't
        // shoved away by the resting cursor). Touching any ball of a glued
        // cluster pushes the whole cluster through its root.
        if (speed < kMittenMinSpeed * scale) continue;
        const Vec2 off = ball.pos - b;
        const float dist = length(off);
        const float minD = R + ball.radius;
        if (dist >= minD || dist < 1e-3f) continue;
        const Vec2 n = off * (1.0f / dist);
        Snowball& root = balls_[static_cast<std::size_t>(rootOf(static_cast<std::size_t>(&ball - balls_.data())))];
        if (root.held) continue;
        root.pos = root.pos + (b + n * minD - ball.pos);
        if (&root != &ball) ball.pos = b + n * minD;
        const float vn = dot(pointer_.vel - root.vel, n);
        if (vn > 0.0f) root.vel = root.vel + n * vn;
        root.pushedAt = time_;
        root.stillTime = 0.0f;
        ball.pushedAt = time_;
        ball.stillTime = 0.0f;
    }

    if (speed < kMittenMinSpeed * scale) return;

    // The moving hand drags the air: flakes nearby are pulled into its wake,
    // ones it actually hits are flung.
    const float wakeR = R * kWakeReach;
    const float bx0 = std::min(a.x, b.x) - wakeR, bx1 = std::max(a.x, b.x) + wakeR;
    const float by0 = std::min(a.y, b.y) - wakeR, by1 = std::max(a.y, b.y) + wakeR;
    for (std::size_t i = 0; i < flakes_.size(); ++i) {
        const float fx = flakes_.x[i], fy = flakes_.y[i];
        if (fx < bx0 || fx > bx1 || fy < by0 || fy > by1) continue;
        const float d = distToSeg({fx, fy});
        if (d > wakeR) continue;
        const float fall = 1.0f - d / wakeR;
        float k = kWakeStrength * fall * fall;
        float lift = 0.0f;
        if (d < R + flakes_.radius[i]) {
            k = 0.7f;
            lift = rng_.uniform(0.0f, 60.0f) * scale;
        }
        flakes_.vx[i] += (pointer_.vel.x - flakes_.vx[i]) * k + rng_.uniform(-20.0f, 20.0f) * scale * k;
        flakes_.vy[i] += (pointer_.vel.y - flakes_.vy[i]) * k - lift;
    }

    // Lying snow inside the swept capsule is knocked off. A quick flick (or a
    // mostly vertical swipe) throws it; an unhurried push gathers it into a ball.
    const bool fling = !plowMode || speed > kFlingSpeed * scale ||
                       std::abs(pointer_.vel.y) > std::abs(pointer_.vel.x) * 1.5f;
    float gathered = 0.0f;
    const float x0 = std::min(a.x, b.x) - R;
    const float x1 = std::max(a.x, b.x) + R;
    const int samples = std::clamp(static_cast<int>(std::sqrt(segLen2) / (R * 0.5f)) + 1, 1, 24);
    index_.forRange(x0, x1, [&](std::uint32_t si) {
        Surface& s = surfaces_[si];
        const float cw = s.pile.cellWidth();
        bool touched = false;
        for (int k = 0; k < samples; ++k) {
            const float t = samples == 1 ? 1.0f : static_cast<float>(k) / static_cast<float>(samples - 1);
            const Vec2 c = a + seg * t;
            if (c.y - R > s.edgeY() || c.y + R < s.edgeY() - pileCap(s)) continue;
            const int i0 = std::max(0, static_cast<int>((c.x - R - s.rect.left) / cw));
            const int i1 = std::min(static_cast<int>(s.pile.size()) - 1,
                                    static_cast<int>((c.x + R - s.rect.left) / cw));
            for (int i = i0; i <= i1; ++i) {
                const auto ui = static_cast<std::size_t>(i);
                const float h = s.pile.height(ui);
                if (h <= 0.0f || !s.pile.visible(ui)) continue;
                const float dx = s.cellCenterX(ui) - c.x;
                if (std::abs(dx) >= R) continue;
                const float half = std::sqrt(R * R - dx * dx);
                const float top = s.edgeY() - h;
                if (top >= c.y + half || s.edgeY() <= c.y - half) continue;
                const float removed = s.pile.lowerTo(ui, s.edgeY() - (c.y + half));
                if (removed <= 0.0f) continue;
                touched = true;
                if (!fling) {
                    gathered += removed;
                    continue;
                }
                mittenCarry_ += removed;
                const float unit = kMittenMass * s.scale * s.scale;
                while (mittenCarry_ >= unit) {
                    const Vec2 v = pointer_.vel * 0.55f +
                                   Vec2{rng_.uniform(-40.0f, 40.0f), -rng_.uniform(60.0f, 180.0f)} * s.scale;
                    addDebris(s.cellCenterX(ui), top + rng_.uniform() * h - 1.0f, v, unit, s.scale);
                    mittenCarry_ -= unit;
                }
            }
        }
        if (touched) s.settled = false;
    });
    if (gathered > 0.0f) plowIntoBall(gathered, b, scale);
}

void World::plowIntoBall(float mass, Vec2 cursor, float scale) {
    lastPlowTime_ = time_;
    const float R = kMittenRadius * scale;
    // Feed the ball the hand is currently pushing, if any.
    Snowball* pushed = nullptr;
    float best = 1e30f;
    for (Snowball& ball : balls_) {
        if (ball.held || time_ - ball.pushedAt > kPushMemory) continue;
        // A ball at its size limit can't take more: the snow starts a new one
        // (it used to vanish into the full ball, so plowing seemed to stop).
        if (ball.radius >= kBallMaxRadius * ball.scale * 0.98f) continue;
        const float d = length(ball.pos - cursor) - ball.radius;
        if (d < R * 2.0f && d < best) {
            best = d;
            pushed = &ball;
        }
    }
    if (pushed) {
        const float area = kPi * pushed->radius * pushed->radius + (mass + plowCarry_) * kBallGrow;
        pushed->radius = std::min(std::sqrt(area / kPi), kBallMaxRadius * pushed->scale);
        plowCarry_ = 0.0f;
        return;
    }
    plowCarry_ += mass;
    if (plowCarry_ < kPlowStartMass * scale * scale) return;

    // Enough snow gathered: it rolls up into a ball in front of the hand.
    Snowball ball;
    ball.scale = scale;
    ball.radius = std::max(std::sqrt(plowCarry_ * kBallGrow / kPi), kBallStartRadius * scale);
    const float dir = pointer_.vel.x >= 0.0f ? 1.0f : -1.0f;
    const float x = cursor.x + dir * (R + ball.radius + 1.0f);
    // Sit it on the snow line closest to the hand's height.
    float y = cursor.y;
    float bestDy = 1e30f;
    for (std::uint32_t si : index_.at(x)) {
        const float line = surfaces_[si].lineAt(x);
        if (line == kNoSurface) continue;
        const float dy = std::abs(line - cursor.y);
        if (dy < R * 2.0f + ball.radius && dy < bestDy) {
            bestDy = dy;
            y = line - ball.radius;
        }
    }
    ball.pos = ball.prevPos = {x, y};
    ball.vel = {pointer_.vel.x, 0.0f};
    ball.pushedAt = time_;
    addBall(ball);
    plowCarry_ = 0.0f;
}

// ============================================================================
// Grabbing: snowballs and the wiper can be dragged with the mouse
// ============================================================================

HitKind World::hitTest(Vec2 p) const {
    for (const Snowball& b : balls_) {
        if (length(b.pos - p) < b.radius + 4.0f * b.scale) return HitKind::Snowball;
    }
    // A snowman's hat counts too (grabbing it takes the head / body).
    if (snowmanAt(p) != 0 || roundSnowmanHatAt(p)) return HitKind::Snowball;
    if (wiper_.enabled() && length(wiper_.pivot() - p) < wiper_.pivotRadius() + 4.0f * wiper_.scale()) {
        return HitKind::WiperPivot;
    }
    return HitKind::None;
}

// ============================================================================
// Snowmen
// ============================================================================

std::uint32_t World::snowmanAt(Vec2 p) const {
    for (const Snowman& m : snowmen_) {
        const Snowball& h = balls_[m.head];
        for (std::size_t i : {m.head, m.middle, m.base}) {
            const Snowball& b = balls_[i];
            if (length(b.pos - p) < b.radius + 4.0f * b.scale) return h.id;
        }
        // The hat (the tallest one reaches ~1.9 head radii above the centre).
        if (std::abs(p.x - h.pos.x) < h.radius && p.y < h.pos.y && p.y > h.pos.y - h.radius * 1.9f) return h.id;
    }
    return 0;
}

bool World::roundSnowmanHatAt(Vec2 p) const {
    // The bucket sits on the right of the top, leaning right.
    for (const RoundSnowman& m : roundSnowmen_) {
        const Snowball& b = balls_[m.body];
        const float r = b.radius;
        if (p.x > b.pos.x - 0.3f * r && p.x < b.pos.x + 0.9f * r && p.y < b.pos.y && p.y > b.pos.y - 1.5f * r) {
            return true;
        }
    }
    return false;
}

Snowball* World::snowmanHead(std::uint32_t headId) {
    for (const Snowman& m : snowmen_) {
        if (balls_[m.head].id == headId) return &balls_[m.head];
    }
    return nullptr;
}

bool World::snowmanOverride(std::uint32_t headId, SnowmanOverride* out) const {
    for (const Snowman& m : snowmen_) {
        if (balls_[m.head].id != headId) continue;
        if (out) *out = balls_[m.head].look;
        return true;
    }
    return false;
}

bool World::setSnowmanOverride(std::uint32_t headId, const SnowmanOverride& own) {
    Snowball* h = snowmanHead(headId);
    if (!h) return false;
    h->look = own;
    for (int i = 0; i < kSnowmanParts; ++i) {
        const int n = variantCount(static_cast<SnowmanPart>(i));
        if (h->look.part[i] < -1 || h->look.part[i] >= n) h->look.part[i] = -1;
    }
    return true;
}

bool World::setSnowmanPart(std::uint32_t headId, SnowmanPart part, int v) {
    SnowmanOverride own;
    if (!snowmanOverride(headId, &own)) return false;
    own.part[static_cast<int>(part)] = static_cast<std::int8_t>(v);
    return setSnowmanOverride(headId, own);
}

bool World::randomizeSnowman(std::uint32_t headId) {
    SnowmanOverride own;
    if (!snowmanOverride(headId, &own)) return false;
    const SnowmanLook before = lookOf(*std::find_if(snowmen_.begin(), snowmen_.end(), [&](const Snowman& m) {
        return balls_[m.head].id == headId;
    }));
    const int was[kSnowmanParts] = {static_cast<int>(before.hat), static_cast<int>(before.nose),
                                    static_cast<int>(before.face), static_cast<int>(before.outfit)};
    // A fresh look: at least one part always changes.
    for (int tries = 0; tries < 8; ++tries) {
        bool changed = false;
        for (int i = 0; i < kSnowmanParts; ++i) {
            const int n = variantCount(static_cast<SnowmanPart>(i));
            own.part[i] = static_cast<std::int8_t>(std::min(static_cast<int>(rng_.uniform() * n), n - 1));
            changed = changed || own.part[i] != was[i];
        }
        if (changed) break;
    }
    return setSnowmanOverride(headId, own);
}

SnowmanLook World::lookOf(const Snowman& m) const {
    const Snowball& h = balls_[m.head];
    return resolveLook(snowmanStyle_, h.look, h.id);
}

std::uint32_t World::spawnSnowman(Vec2 base, float baseRadius) {
    const float scale = scaleAt(base);
    const float radii[] = {baseRadius, baseRadius * 0.74f, baseRadius * 0.54f};
    std::uint32_t below = 0;
    Vec2 at{base.x, base.y};
    float belowRadius = 0.0f;
    for (float r : radii) {
        Snowball b;
        b.scale = scale;
        b.radius = r;
        at.y -= belowRadius == 0.0f ? r : belowRadius + r;
        b.pos = b.prevPos = at;
        if (below != 0) {
            b.parent = below;
            b.offset = {0.0f, -(belowRadius + r)};
        }
        below = addBall(b).id;
        belowRadius = r;
    }
    return below;
}

std::uint32_t World::spawnRoundSnowman(Vec2 base, float legRadius) {
    const float scale = scaleAt(base);
    Snowball l;
    l.scale = scale;
    l.radius = legRadius;
    l.pos = l.prevPos = {base.x - legRadius * 1.05f, base.y - legRadius};
    const std::uint32_t lid = addBall(l).id;
    Snowball r = l;
    r.pos = r.prevPos = {base.x + legRadius * 1.05f, base.y - legRadius};
    r.parent = lid;
    r.offset = r.pos - l.pos;
    addBall(r);
    Snowball b;
    b.scale = scale;
    b.radius = legRadius * 3.0f;
    const float d = b.radius + legRadius;
    const float dx = legRadius * 1.05f;
    b.pos = b.prevPos = {base.x, base.y - legRadius - std::sqrt(d * d - dx * dx)};
    b.parent = lid;
    b.offset = b.pos - l.pos;
    return addBall(b).id;
}

void World::updateGrab() {
    const bool pressed = pointer_.valid && pointer_.pressed;
    const bool pressEdge = pressed && !wasPressed_;
    auto heldIt = std::find_if(balls_.begin(), balls_.end(), [](const Snowball& b) { return b.held; });

    if (pressEdge && heldIt == balls_.end() && !wiperHeld_) {
        const Vec2 p = pointer_.pos;
        const float scale = scaleAt(p);
        switch (hitTest(p)) {
            case HitKind::Snowball: {
                // The nearest ball under the cursor.
                float best = 1e30f;
                for (auto it = balls_.begin(); it != balls_.end(); ++it) {
                    const float d = length(it->pos - p) - it->radius;
                    if (d < best) {
                        best = d;
                        heldIt = it;
                    }
                }
                heldIt->held = true;
                heldIt->parent = 0;  // taking a ball off a stack unsticks it
                heldIt->settleOn = 0;
                break;
            }
            case HitKind::WiperPivot:
                wiperHeld_ = true;
                break;
            case HitKind::None: {
                // Sculpt mode: start a new ball from the snow under the cursor.
                if (!pointer_.sculpt) break;
                bool onSnow = false;
                for (std::uint32_t si : index_.at(p.x)) {
                    const Surface& s = surfaces_[si];
                    const float line = s.lineAt(p.x);
                    if (line == kNoSurface) continue;
                    const float h = s.edgeY() - line;
                    if (h >= 1.0f * scale && p.y >= line - 14.0f * scale && p.y <= s.edgeY() + 6.0f * scale) {
                        onSnow = true;
                        break;
                    }
                }
                if (onSnow) {
                    Snowball b;
                    b.radius = kBallStartRadius * scale;
                    b.scale = scale;
                    b.pos = b.prevPos = p;
                    b.held = true;
                    const std::uint32_t id = addBall(b).id;
                    heldIt = balls_.begin() + ballIndex(id);
                }
                break;
            }
        }
    }

    if (wiperHeld_) {
        if (!pressed) {
            wiperHeld_ = false;
            placeWiper(wiper_.pivot());  // re-fit the arm to the monitor it was dropped on
            wiperMoved_ = true;
        } else {
            const Vec2 p{std::clamp(pointer_.pos.x, bounds_.left, bounds_.right),
                         std::clamp(pointer_.pos.y, bounds_.top, bounds_.bottom)};
            wiper_.setPivot(p);
        }
    }

    if (heldIt != balls_.end()) {
        Snowball& b = *heldIt;
        if (!pressed) {
            b.held = false;
            b.vel = pointer_.vel;
            const float sp = length(b.vel);
            const float maxSp = kBallMaxThrow * b.scale;
            if (sp > maxSp) b.vel = b.vel * (maxSp / sp);
            b.stillTime = 0.0f;
        } else {
            b.prevPos = b.pos;
            b.pos = pointer_.pos;
            b.vel = pointer_.vel;
            collideBallWithSurfaces(b, kFixedDt, pointer_.pos.y);
            growHeld(b, std::abs(b.pos.x - b.prevPos.x));
        }
    }
    wasPressed_ = pressed;
}

void World::placeWiper(Vec2 p) {
    if (monitors_.empty()) return;
    p = {std::clamp(p.x, bounds_.left, bounds_.right - 1.0f), std::clamp(p.y, bounds_.top, bounds_.bottom - 1.0f)};
    const Monitor* mon = &monitors_.front();
    for (const Monitor& m : monitors_) {
        if (m.bounds.contains(p)) mon = &m;
    }
    const float s = mon->scale;
    const float len = std::clamp(0.42f * mon->bounds.height(), 160.0f * s, 640.0f * s);
    wiper_.place(p, len, s);
}

// ============================================================================
// Wiper
// ============================================================================

void World::stepWiper(float dt) {
    if (!wiper_.enabled()) return;
    wiper_.step(dt);
    if (wiper_.angularVelocity() == 0.0f) return;  // parked between wipes

    const Vec2 pv = wiper_.pivot();
    const float L = wiper_.length();
    const float s = wiper_.scale();
    const float w = wiper_.bladeHalfWidth();
    const float dirSign = wiper_.angularVelocity() > 0.0f ? 1.0f : -1.0f;
    auto flingAt = [&](Vec2 p) {
        Vec2 v = wiper_.velocityAt(p);
        const float sp = length(v);
        const float maxSp = kWiperMaxFling * s;
        if (sp > maxSp) v = v * (maxSp / sp);
        return v;
    };
    // Moves p (swept by the blade) to just ahead of it, so it isn't hit twice
    // or tunnelled through.
    auto pushAhead = [&](Vec2 p, float pad) {
        const Vec2 r = p - pv;
        const float dist = std::max(length(r), 1.0f);
        const float a = wiper_.angle() + dirSign * (w + pad + 1.0f) / dist;
        return pv + Wiper::direction(a) * dist;
    };

    // Flakes in the air.
    for (std::size_t i = 0; i < flakes_.size(); ++i) {
        const float fx = flakes_.x[i], fy = flakes_.y[i];
        if (fx < pv.x - L - w || fx > pv.x + L + w || fy < pv.y - L - w || fy > pv.y + w) continue;
        const Vec2 p{fx, fy};
        if (!wiper_.swept(p, flakes_.radius[i])) continue;
        const Vec2 v = flingAt(p) * rng_.uniform(0.9f, 1.2f) +
                       Vec2{rng_.uniform(-20.0f, 20.0f), -rng_.uniform(0.0f, 40.0f)} * s;
        const Vec2 q = pushAhead(p, flakes_.radius[i]);
        flakes_.x[i] = q.x;
        flakes_.y[i] = flakes_.py[i] = q.y;
        flakes_.vx[i] = v.x;
        flakes_.vy[i] = v.y;
    }

    // Lying snow: in each column, everything above the lowest point the blade
    // swept over is wiped off. The angle of points along a vertical column is
    // monotonic in y, so a quick angular-range test rejects most columns; the
    // rest are scanned bottom-up.
    const float lo = std::min(wiper_.prevAngle(), wiper_.angle());
    const float hi = std::max(wiper_.prevAngle(), wiper_.angle());
    auto angleOf = [&](float x, float y) { return std::atan2(pv.y - y, x - pv.x); };
    index_.forRange(pv.x - L - w, pv.x + L + w, [&](std::uint32_t si) {
        Surface& sf = surfaces_[si];
        if (sf.edgeY() < pv.y - L - w || sf.edgeY() - pileCap(sf) > pv.y + w) return;
        const float cw = sf.pile.cellWidth();
        const int i0 = std::max(0, static_cast<int>((pv.x - L - w - sf.rect.left) / cw));
        const int i1 = std::min(static_cast<int>(sf.pile.size()) - 1, static_cast<int>((pv.x + L + w - sf.rect.left) / cw));
        bool touched = false;
        for (int i = i0; i <= i1; ++i) {
            const auto ui = static_cast<std::size_t>(i);
            const float h = sf.pile.height(ui);
            if (h <= 0.0f || !sf.pile.visible(ui)) continue;
            const float cx = sf.cellCenterX(ui);
            const float top = sf.edgeY() - h;
            const float aTop = angleOf(cx, top), aBottom = angleOf(cx, sf.edgeY());
            const float margin = (w + cw) / std::max(1.0f, length(Vec2{cx, top} - pv) * 0.5f);
            if (std::max(aTop, aBottom) < lo - margin || std::min(aTop, aBottom) > hi + margin) continue;
            float low = -1.0f;
            for (float y = sf.edgeY() - 0.5f; y > top; y -= 1.5f) {
                if (wiper_.swept({cx, y}, 0.0f)) {
                    low = y;
                    break;
                }
            }
            if (low < 0.0f) continue;
            const float removed = sf.pile.lowerTo(ui, sf.edgeY() - low - 0.5f);
            if (removed <= 0.0f) continue;
            touched = true;
            mittenCarry_ += removed;
            const float unit = kWiperMass * sf.scale * sf.scale;
            while (mittenCarry_ >= unit) {
                const Vec2 p{cx, top + rng_.uniform() * (low - top)};
                const Vec2 v = flingAt(p) * rng_.uniform(0.6f, 1.05f) +
                               Vec2{rng_.uniform(-30.0f, 30.0f), -rng_.uniform(20.0f, 90.0f)} * sf.scale;
                addDebris(p.x, p.y - 1.0f, v, unit, sf.scale);
                mittenCarry_ -= unit;
            }
        }
        if (touched) sf.settled = false;
    });

    // Snowballs get batted away.
    for (Snowball& b : balls_) {
        if (b.held || !wiper_.swept(b.pos, b.radius)) continue;
        b.parent = 0;
        b.pos = b.prevPos = pushAhead(b.pos, b.radius);
        b.vel = flingAt(b.pos) * 0.9f;
        b.stillTime = 0.0f;
    }
}

void World::growHeld(Snowball& b, float movedX) {
    if (movedX <= 0.0f) return;
    float removed = 0.0f;
    const float r = b.radius;
    const float bite = kBallBite * movedX;
    index_.forRange(b.pos.x - r, b.pos.x + r, [&](std::uint32_t si) {
        Surface& s = surfaces_[si];
        const float edge = s.edgeY();
        if (edge < b.pos.y - r || edge - pileCap(s) > b.pos.y + r + 4.0f * s.scale) return;
        const float cw = s.pile.cellWidth();
        const int i0 = std::max(0, static_cast<int>((b.pos.x - r - s.rect.left) / cw));
        const int i1 = std::min(static_cast<int>(s.pile.size()) - 1, static_cast<int>((b.pos.x + r - s.rect.left) / cw));
        for (int i = i0; i <= i1; ++i) {
            const auto ui = static_cast<std::size_t>(i);
            const float h = s.pile.height(ui);
            if (h <= 0.0f || !s.pile.visible(ui)) continue;
            const float dx = s.cellCenterX(ui) - b.pos.x;
            if (std::abs(dx) >= r * 0.6f) continue;
            const float bottom = b.pos.y + std::sqrt(r * r - dx * dx);
            if (bottom < edge - h - 2.0f * s.scale) continue;  // not touching the snow
            removed += s.pile.lowerTo(ui, h - bite);
            s.settled = false;
        }
    });
    if (removed > 0.0f) {
        const float area = kPi * b.radius * b.radius + removed * kBallGrow;
        b.radius = std::min(std::sqrt(area / kPi), kBallMaxRadius * b.scale);
    }
}

void World::collideBallWithSurfaces(Snowball& b, float dt, float heldPointerY) {
    const float r = b.radius;
    float bestReq = kNoSurface;
    float bestDx = 0.0f;
    for (float f : {-0.7f, -0.35f, 0.0f, 0.35f, 0.7f}) {
        const float dx = f * r;
        const float x = b.pos.x + dx;
        const float c = std::sqrt(r * r - dx * dx);
        const float prevBottom = b.prevPos.y + c;
        for (std::uint32_t si : index_.at(x)) {
            const float line = surfaces_[si].lineAt(x);
            if (line == kNoSurface) continue;
            // Surfaces that were above the ball are in front of it: pass through.
            if (line < prevBottom - 4.0f * b.scale) continue;
            if (heldPointerY != kNoSurface && heldPointerY > line + 0.5f * r) continue;
            const float req = line - c;
            if (req < bestReq) {
                bestReq = req;
                bestDx = dx;
            }
        }
    }
    if (bestReq == kNoSurface || b.pos.y <= bestReq) return;
    b.pos.y = bestReq;
    b.contact = true;
    if (heldPointerY != kNoSurface) return;  // dragged: just ride on top
    b.impactSpeed = std::max(b.impactSpeed, b.vel.y);
    if (b.vel.y > 0.0f) b.vel.y = b.vel.y > 150.0f * b.scale ? -b.vel.y * 0.15f : 0.0f;
    b.vel.x *= std::exp(-4.0f * dt);
    // Resting on a corner only: roll off towards the unsupported side.
    if (std::abs(bestDx) > 0.3f * r) b.vel.x -= (bestDx > 0.0f ? 1.0f : -1.0f) * kGravity * b.scale * 0.35f * dt;
}

Snowball& World::addBall(Snowball b) {
    if (balls_.size() >= (cfg_.unlimited ? kMaxBallsUnlimited : kMaxBalls)) {
        // Drop the oldest ball that isn't part of something (or just the oldest).
        std::size_t victim = 0;
        for (std::size_t k = 0; k < balls_.size(); ++k) {
            const bool hasChild = std::any_of(balls_.begin(), balls_.end(),
                                              [&](const Snowball& o) { return o.parent == balls_[k].id; });
            if (!balls_[k].held && balls_[k].parent == 0 && !hasChild) {
                victim = k;
                break;
            }
        }
        removeBall(victim);
    }
    b.id = nextBallId_++;
    balls_.push_back(b);
    return balls_.back();
}

void World::removeBall(std::size_t i) {
    const std::uint32_t id = balls_[i].id;
    for (Snowball& o : balls_) {
        if (o.parent == id) o.parent = 0;
    }
    balls_.erase(balls_.begin() + static_cast<std::ptrdiff_t>(i));
}

bool World::isAncestor(std::uint32_t maybeAncestor, const Snowball& b) const {
    std::uint32_t p = b.parent;
    for (int guard = 0; p != 0 && guard < 64; ++guard) {
        if (p == maybeAncestor) return true;
        const int k = ballIndex(p);
        if (k < 0) break;
        p = balls_[static_cast<std::size_t>(k)].parent;
    }
    return false;
}

int World::ballIndex(std::uint32_t id) const {
    // balls_ stays sorted by id (ids only grow, erase keeps order).
    const auto it = std::lower_bound(balls_.begin(), balls_.end(), id,
                                     [](const Snowball& b, std::uint32_t v) { return b.id < v; });
    return it != balls_.end() && it->id == id ? static_cast<int>(it - balls_.begin()) : -1;
}

void World::followParents() {
    // Glued clusters can be any shape and depth: place parents before their
    // children by walking the tree in depth order.
    const std::size_t n = balls_.size();
    std::vector<int> depth(n, -1);
    std::vector<int> parentIdx(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        if (balls_[i].parent == 0) continue;
        parentIdx[i] = ballIndex(balls_[i].parent);
        if (parentIdx[i] < 0) balls_[i].parent = 0;  // parent is gone: fall free
    }
    int maxDepth = 0;
    for (std::size_t i = 0; i < n; ++i) {
        // Walk up to the first ball with a known depth (guarded against cycles).
        int d = 0;
        int k = static_cast<int>(i);
        while (k >= 0 && depth[static_cast<std::size_t>(k)] < 0 && d <= static_cast<int>(n)) {
            k = parentIdx[static_cast<std::size_t>(k)];
            ++d;
        }
        const int base = k >= 0 ? depth[static_cast<std::size_t>(k)] + 1 : 0;
        // Fill the chain we just walked.
        int j = static_cast<int>(i);
        for (int step = d; step > 0 && j >= 0; --step) {
            depth[static_cast<std::size_t>(j)] = base + step - 1;
            j = parentIdx[static_cast<std::size_t>(j)];
        }
        maxDepth = std::max(maxDepth, depth[i]);
    }
    for (int level = 1; level <= maxDepth; ++level) {
        for (std::size_t i = 0; i < n; ++i) {
            Snowball& b = balls_[i];
            if (depth[i] != level || b.parent == 0 || b.held) continue;
            const Snowball& p = balls_[static_cast<std::size_t>(parentIdx[i])];
            b.prevPos = b.pos;
            b.pos = p.pos + b.offset;
            b.vel = p.vel;
        }
    }
}

int World::rootOf(std::size_t i) const {
    int k = static_cast<int>(i);
    for (std::size_t guard = 0; guard <= balls_.size(); ++guard) {
        const Snowball& b = balls_[static_cast<std::size_t>(k)];
        if (b.parent == 0 || b.held) return k;
        const int p = ballIndex(b.parent);
        if (p < 0) return k;
        k = p;
    }
    return k;
}

void World::stickResting(float dt) {
    // Stuck balls slowly settle into the one below, as packed snow does.
    for (Snowball& a : balls_) {
        if (a.parent == 0 || a.held || a.posed) continue;
        const int k = ballIndex(a.parent);
        if (k < 0) continue;
        const Snowball& b = balls_[static_cast<std::size_t>(k)];
        const float target = a.radius + b.radius - kMergeDepth * std::min(a.radius, b.radius);
        const float len = length(a.offset);
        if (len <= target + 0.01f || len < 1e-3f) continue;
        const float next = std::max(target, len - (len - target) * (1.0f - std::exp(-dt / kMergeTime)) - 0.5f * a.scale * dt);
        a.offset = a.offset * (next / len);
    }
    for (Snowball& a : balls_) {
        if (a.held || a.parent != 0) continue;
        // Any resting ball touching it from above or from the side: snow
        // packs together, so clusters of any size and shape hold. The ball
        // most directly underneath wins.
        std::uint32_t on = 0;
        float bestBelow = -1e30f;
        for (const Snowball& b : balls_) {
            if (&a == &b || b.held || isAncestor(a.id, b)) continue;
            const float dist = length(a.pos - b.pos);
            if (dist > a.radius + b.radius + 1.5f * a.scale || dist < 1e-3f) continue;
            const float below = (b.pos.y - a.pos.y) / dist;  // 1 = straight under, 0 = beside
            if (below < -0.3f) continue;                     // don't hang from a ball above
            if (length(a.vel - b.vel) > kStickSpeed * a.scale) continue;
            if (below > bestBelow) {
                bestBelow = below;
                on = b.id;
            }
        }
        if (on == 0) {
            a.settleOn = 0;
            a.settleTime = 0.0f;
            continue;
        }
        if (a.settleOn != on) {
            a.settleOn = on;
            a.settleTime = 0.0f;
        }
        a.settleTime += dt;
        if (a.settleTime < kStickDelay) continue;
        const Snowball& b = balls_[static_cast<std::size_t>(ballIndex(on))];
        const Vec2 d = a.pos - b.pos;
        const float len = std::max(length(d), 1e-3f);
        a.parent = on;
        a.offset = d * ((a.radius + b.radius) / len);  // snug contact
        a.pos = b.pos + a.offset;
        a.vel = b.vel;
        a.settleOn = 0;
    }
}

void World::shatter(std::size_t i) {
    const Snowball b = balls_[i];
    removeBall(i);
    const float s = b.scale;
    float mass = kPi * b.radius * b.radius / kBallGrow;  // the snow it was rolled from

    if (mass <= 0.0f) return;
    // The whole ball bursts into loose snow: many small flakes, the outer
    // ones flying fastest, all of it settling back as fresh powder.
    const float unit = std::max(0.8f * s * s, mass / 900.0f);
    for (float m = mass; m > 0.0f; m -= unit) {
        const float ang = rng_.uniform(0.0f, 2.0f * kPi);
        const float u = std::sqrt(rng_.uniform());
        const float rr = u * b.radius;
        const Vec2 dir{std::cos(ang), std::sin(ang)};
        const Vec2 p = b.pos + dir * rr;
        const Vec2 v = dir * (rng_.uniform(40.0f, 140.0f) + 180.0f * u) * s +
                       Vec2{b.vel.x * 0.2f, -rng_.uniform(40.0f, 220.0f) * s};
        addDebris(p.x, p.y, v, std::min(unit, m), s);
    }
}

void World::stepBalls(float dt) {
    if (balls_.empty()) {
        snowmen_.clear();
        roundSnowmen_.clear();
        return;
    }
    for (Snowball& b : balls_) {
        b.contact = false;
        b.impactSpeed = 0.0f;
        if (b.kinematic()) continue;
        b.prevPos = b.pos;
        b.vel.y += kGravity * b.scale * dt;
        b.vel = b.vel * std::exp(-0.3f * dt);
        b.pos = b.pos + b.vel * dt;
    }
    for (int round = 0; round < 2; ++round) {
        for (Snowball& b : balls_) {
            if (!b.kinematic()) collideBallWithSurfaces(b, dt);
        }
        followParents();
        resolveBallContacts(balls_, 3);
    }
    followParents();
    stickResting(dt);

    for (std::size_t i = 0; i < balls_.size();) {
        Snowball& b = balls_[i];
        // A hard landing (dropped from high, thrown, hit by the wiper) breaks it.
        if (!b.kinematic() && b.impactSpeed > kShatterSpeed * b.scale) {
            shatter(i);
            continue;
        }
        // Rolling: angle follows horizontal travel (for the renderer's texture),
        // and a ball rolling over snow picks it up.
        if (b.held) {
            b.angle += (b.pos.x - b.prevPos.x) / b.radius;
        } else if (b.contact && b.parent == 0) {
            b.angle += b.vel.x * dt / b.radius;
            if (std::abs(b.vel.x) > 5.0f * b.scale) growHeld(b, std::abs(b.vel.x) * dt);
        }
        if (!b.kinematic()) {
            if (b.pos.x - b.radius < bounds_.left) {
                b.pos.x = bounds_.left + b.radius;
                b.vel.x = std::abs(b.vel.x) * 0.3f;
            } else if (b.pos.x + b.radius > bounds_.right) {
                b.pos.x = bounds_.right - b.radius;
                b.vel.x = -std::abs(b.vel.x) * 0.3f;
            }
            if (b.contact && length(b.vel) < 8.0f * b.scale) {
                b.stillTime += dt;
                if (b.stillTime > 0.3f) b.vel = {};
            } else {
                b.stillTime = 0.0f;
            }
            if (b.pos.y - b.radius > bounds_.bottom) {
                removeBall(i);
                continue;
            }
        }
        ++i;
    }

    findSnowmenAndDress(dt);
}

void World::findSnowmenAndDress(float dt) {
    snowmen_ = findSnowmen(balls_);
    roundSnowmen_ = findRoundSnowmen(balls_);
    for (Snowball& b : balls_) b.posed = false;
    // Parts of a round snowman that came apart stay one pose group until
    // they no longer overlap: pulling the sunk-in body out of the legs mustn't
    // shove the legs through the floor.
    for (Snowball& b : balls_) {
        if (b.pose == 0) continue;
        const bool overlaps = std::any_of(balls_.begin(), balls_.end(), [&](const Snowball& o) {
            return &o != &b && o.pose == b.pose && length(o.pos - b.pos) < o.radius + b.radius;
        });
        if (!overlaps) b.pose = 0;
    }
    for (const RoundSnowman& m : roundSnowmen_) {
        const std::uint32_t id = balls_[m.body].id;
        balls_[m.body].pose = balls_[m.legLeft].pose = balls_[m.legRight].pose = id;
    }
    for (const RoundSnowman& m : roundSnowmen_) {
        Snowball& body = balls_[m.body];
        Snowball& l = balls_[m.legLeft];
        Snowball& r = balls_[m.legRight];
        // Glue the leg the body isn't stuck to into the same cluster, so the
        // whole snowman can be carried by a leg.
        Snowball& carrier = body.parent == l.id ? l : r;
        Snowball& other = &carrier == &l ? r : l;
        if (rootOf(m.legLeft) != rootOf(m.legRight) && other.parent == 0 && !isAncestor(other.id, carrier)) {
            other.parent = carrier.id;
            other.offset = other.pos - carrier.pos;
            other.vel = carrier.vel;
        }
        // Settle into his pose: the legs spread apart and the body sinks
        // between them until the leg centres lie on its rim (as in the
        // artwork), while the body still clears the ground. Both hang off the
        // leg the cluster stands on.
        const int root = rootOf(m.body);
        Snowball* stand = root == static_cast<int>(m.legLeft)    ? &l
                          : root == static_cast<int>(m.legRight) ? &r
                                                                 : nullptr;
        if (!stand) continue;  // hangs off some other ball glued to his side
        Snowball& free = stand == &l ? r : l;
        for (Snowball* s : {&body, &free}) {
            if (s->parent == stand->id) continue;
            s->parent = stand->id;
            s->offset = s->pos - stand->pos;
        }
        const float R = body.radius;
        const float legR = 0.5f * (l.radius + r.radius);
        const float cosA = std::clamp(1.05f - legR / R, 0.8f, 0.97f);  // angle of the legs from straight down
        const float sinA = std::sqrt(1.0f - cosA * cosA);
        const float side = stand == &l ? 1.0f : -1.0f;  // towards the other leg
        const Vec2 wantBody{side * R * sinA, -R * cosA};
        const Vec2 wantFree{side * 2.0f * R * sinA, stand->radius - free.radius};  // bottoms level
        body.posed = free.posed = true;
        const float ease = 1.0f - std::exp(-dt / kMergeTime);
        body.offset = body.offset + (wantBody - body.offset) * ease;
        free.offset = free.offset + (wantFree - free.offset) * ease;
        body.pos = stand->pos + body.offset;
        free.pos = stand->pos + free.offset;
    }
    // A fresh snowman gets dressed (the timestamp drives the renderer's pop-in).
    for (Snowball& b : balls_) {
        const bool head = std::any_of(snowmen_.begin(), snowmen_.end(),
                                      [&](const Snowman& m) { return &balls_[m.head] == &b; }) ||
                          std::any_of(roundSnowmen_.begin(), roundSnowmen_.end(),
                                      [&](const RoundSnowman& m) { return &balls_[m.body] == &b; });
        if (!head) b.decoratedAt = -1.0;
        else if (b.decoratedAt < 0.0) b.decoratedAt = time_;
    }
}

// ============================================================================
// Step / clear
// ============================================================================

void World::step(float dt) {
    time_ += dt;
    if (monitors_.empty()) return;
    windNow_ = computeWind();
    air_.update(time_, windNow_, cfg_.turbulence);
    spawn(dt);
    updateGrab();
    applyMitten();
    stepWiper(dt);
    integrateFlakes(flakes_, dt, &air_);
    landFlakes();
    stepBalls(dt);
    relaxPiles();
    erodePiles(dt);
    if (garlandCfg_.enabled()) {
        garlands_.update(dt, surfaces_, windNow_);
    } else {
        garlands_.clear();
    }
    prevPointer_ = pointer_.pos;
    havePrevPointer_ = pointer_.valid;
}

void World::clear() {
    flakes_.clear();
    for (Surface& s : surfaces_) {
        s.pile.clear();
        s.spillCarry = 0.0f;
        s.settled = true;
    }
    balls_.clear();
    snowmen_.clear();
    roundSnowmen_.clear();
    mittenCarry_ = 0.0f;
    plowCarry_ = 0.0f;
    wiperHeld_ = false;
}

}  // namespace sim
