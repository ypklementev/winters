// Facade over the whole snow simulation. The platform layer feeds it monitors,
// windows (z-ordered) and the pointer, and reads back render data.
// Coordinates: physical px in the overlay's space, y grows downwards.
#pragma once

#include <cstdint>
#include <vector>

#include "sim/flakes.h"
#include "sim/garlands.h"
#include "sim/rng.h"
#include "sim/snowballs.h"
#include "sim/snowman_look.h"
#include "sim/surfaces.h"
#include "sim/types.h"
#include "sim/wind.h"
#include "sim/wiper.h"

namespace sim {

struct SnowConfig {
    // Flakes spawned per second per 1000 logical (DPI-independent) px of width.
    float spawnRate = 110.0f;
    std::size_t maxFlakes = 16000;
    // Horizontal wind, logical px/s (positive = to the right).
    float wind = 0.0f;
    // 0..1: how much the wind varies over time.
    float gustiness = 0.35f;
    // Eddy speed of the air, logical px/s (on top of the wind).
    float turbulence = 14.0f;
    // Snow (px^2, logical) a typical 1 px flake leaves when it lands; sets how
    // fast piles grow independently of how many particles are drawn.
    float flakeMass = 0.4f;
    // No cap on how deep snow piles up (up to the top of the screen), more
    // snowballs and a larger flake pool.
    bool unlimited = false;
    // EZ mode: snow lies only on window edges. Screen bottoms and taskbars
    // collect nothing (flakes fall through), but snowballs still rest on them.
    bool onlyWindows = false;
};

struct PointerInput {
    bool valid = false;
    Vec2 pos;              // overlay space
    Vec2 vel;              // px/s, smoothed by the caller
    bool sculpt = false;   // sculpt modifier held (Ctrl+Alt): make balls from snow
    bool pressed = false;  // primary button down
};

// What is under the cursor that the user can grab with the mouse.
enum class HitKind { None, Snowball, WiperPivot };

class World {
public:
    explicit World(std::uint64_t seed = 1);

    // --- inputs -------------------------------------------------------------
    // Replaces the display layout. Flakes off-screen are culled; screen-bottom
    // snow is reset.
    void setMonitors(std::vector<Monitor> monitors);
    // Top-level windows, topmost first. Piles of windows that moved, vanished
    // or got covered collapse into falling snow; resized ones are rescaled.
    void setWindows(const std::vector<WindowInfo>& windowsTopFirst);
    void setPointer(const PointerInput& p) { pointer_ = p; }
    void setConfig(const SnowConfig& cfg);

    // Fill the screens with flakes at steady-state density.
    void prewarm();
    void step(float dt);
    // The "shovel": removes all snow (falling, lying, snowballs).
    void clear();

    // --- outputs ------------------------------------------------------------
    const std::vector<Monitor>& monitors() const { return monitors_; }
    const RectF& bounds() const { return bounds_; }
    const SnowConfig& config() const { return cfg_; }
    const FlakePool& flakes() const { return flakes_; }
    const std::vector<Surface>& surfaces() const { return surfaces_; }
    const std::vector<Snowball>& snowballs() const { return balls_; }
    // Complete snowmen (indices into snowballs()), refreshed every step.
    const std::vector<Snowman>& snowmen() const { return snowmen_; }
    // Round snowmen (a big ball on two small legs), refreshed every step.
    const std::vector<RoundSnowman>& roundSnowmen() const { return roundSnowmen_; }
    double time() const { return time_; }
    float currentWind() const { return windNow_; }
    bool holdingSnowball() const;
    // A snowball or the wiper is being dragged.
    bool holdingSomething() const { return holdingSnowball() || wiperHeld_; }
    HitKind hitTest(Vec2 p) const;

    // --- snowmen ------------------------------------------------------------
    void setSnowmanStyle(const SnowmanStyle& s) { snowmanStyle_ = sanitize(s); }
    const SnowmanStyle& snowmanStyle() const { return snowmanStyle_; }
    // The snowman under p (any of its balls or its hat), as its head ball's
    // id; 0 = none. Snowmen are addressed by head id: indices change every step.
    std::uint32_t snowmanAt(Vec2 p) const;
    // A snowman's own choices; false if there is no such snowman (any more).
    bool snowmanOverride(std::uint32_t headId, SnowmanOverride* out) const;
    bool setSnowmanOverride(std::uint32_t headId, const SnowmanOverride& own);
    // v = -1: as in the general style.
    bool setSnowmanPart(std::uint32_t headId, SnowmanPart part, int v);
    // Picks a random variant of every part for this snowman.
    bool randomizeSnowman(std::uint32_t headId);
    SnowmanLook lookOf(const Snowman& m) const;
    // Three stacked balls standing on whatever is below `base` (the bottom
    // ball's lowest point). For previews and tests. Returns the head's id.
    std::uint32_t spawnSnowman(Vec2 base, float baseRadius);
    // A round snowman with its legs standing at `base`. Returns the body's id.
    std::uint32_t spawnRoundSnowman(Vec2 base, float legRadius);

    // --- garlands -------------------------------------------------------------
    void setGarlandConfig(const GarlandConfig& cfg) { garlandCfg_ = cfg; }
    const GarlandConfig& garlandConfig() const { return garlandCfg_; }
    const std::vector<Festoon>& festoons() const { return garlands_.festoons(); }

    // --- wiper ----------------------------------------------------------------
    void setWiperEnabled(bool on) { wiper_.setEnabled(on); }
    // Puts the pivot at p (clamped to the screens); arm length follows the monitor size.
    void placeWiper(Vec2 p);
    const Wiper& wiper() const { return wiper_; }
    // True once after the user finished dragging the wiper (to persist it).
    bool takeWiperMoved() {
        const bool m = wiperMoved_;
        wiperMoved_ = false;
        return m;
    }

    // Total snow lying on surfaces, px^2 (for tests/diagnostics).
    float lyingArea() const;

private:
    FlakeSpawn makeFlake(float x, float y, float scale);
    // A clump knocked off a pile; `mass` px^2 of snow is conserved.
    void addDebris(float x, float y, Vec2 vel, float mass, float scale);
    bool spawnRoom() const { return flakes_.size() < cfg_.maxFlakes; }
    void spawn(float dt);
    void cull();
    void rebuildFloors();
    float exactFloor(float x) const;
    // Off the sides, far above, or below the screen bottom in its column.
    bool outOfWorld(float x, float y, float r) const;
    float averageScale() const;
    float scaleAt(Vec2 p) const;
    float computeWind() const;

    Surface makeSurface(std::uint64_t id, const RectF& rect, bool ground, bool taskbar);
    void collapseCells(Surface& s, std::size_t i0, std::size_t i1, Vec2 vel);
    void collapseAll(Surface& s, Vec2 vel) { collapseCells(s, 0, s.pile.size(), vel); }
    void recomputeVisibility();
    void rebuildIndex();

    void landFlakes();
    void relaxPiles();
    void erodePiles(float dt);
    void applyMitten();
    void plowIntoBall(float mass, Vec2 cursor, float scale);
    void updateGrab();
    void stepWiper(float dt);
    void growHeld(Snowball& b, float movedX);
    void stepBalls(float dt);
    Snowball& addBall(Snowball b);   // assigns an id, enforces the ball limit
    void removeBall(std::size_t i);  // anything stuck on it falls free
    void followParents();            // stuck balls ride along with their parent
    void stickResting(float dt);     // balls resting on top of another stick to it
    void findSnowmenAndDress(float dt);
    bool roundSnowmanHatAt(Vec2 p) const;
    void shatter(std::size_t i);
    bool isAncestor(std::uint32_t maybeAncestor, const Snowball& b) const;
    int ballIndex(std::uint32_t id) const;  // fast findBall (balls_ is sorted by id)
    Snowball* snowmanHead(std::uint32_t headId);  // null unless it heads a snowman now
    int rootOf(std::size_t i) const;  // the free ball a glued cluster hangs from
    float pileCap(const Surface& s) const;  // max pile height on this surface
    // False for screen bottoms and taskbars in EZ mode (balls still collide).
    bool holdsSnow(const Surface& s) const { return !cfg_.onlyWindows || (!s.ground && !s.taskbar); }
    // heldPointerY: for a dragged ball, the cursor y. Surfaces the cursor has
    // been pulled well below are passed through (lets you lift a ball off a ledge).
    void collideBallWithSurfaces(Snowball& b, float dt, float heldPointerY = kNoSurface);

    SnowConfig cfg_;
    std::vector<Monitor> monitors_;
    RectF bounds_;
    FlakePool flakes_;
    Rng rng_;
    double time_ = 0.0;  // double: a float clock stalls after a few days of uptime
    float windNow_ = 0.0f;
    WindField air_;
    std::vector<float> floors_;  // lowest screen bottom per column bucket

    // Window surfaces in z-order (topmost first), followed by screen bottoms.
    std::vector<Surface> surfaces_;
    SurfaceIndex index_;
    std::vector<Heightmap::Spill> spillScratch_;

    PointerInput pointer_;
    Vec2 prevPointer_;
    bool havePrevPointer_ = false;
    bool wasPressed_ = false;
    float mittenCarry_ = 0.0f;
    float plowCarry_ = 0.0f;  // snow pushed by the cursor, not yet a ball
    double lastPlowTime_ = -1.0;

    Wiper wiper_;
    GarlandConfig garlandCfg_;
    Garlands garlands_;
    bool wiperHeld_ = false;
    bool wiperMoved_ = false;

    std::vector<Snowball> balls_;
    std::vector<Snowman> snowmen_;
    std::vector<RoundSnowman> roundSnowmen_;
    SnowmanStyle snowmanStyle_;
    std::uint32_t nextBallId_ = 1;
};

}  // namespace sim
