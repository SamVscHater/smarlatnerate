#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/ui/Notification.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <random>
#include <string>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

template <class T>
static T S(char const* key) {
	return Mod::get()->template getSettingValue<T>(key);
}

// "Use Experimental Settings": when on, the exp-* values replace the normal ones.
static bool expOn() {
	return S<bool>("exp-override");
}

static double num(char const* key) {
	std::string k = key;
	if (expOn()) return S<double>(("exp-" + k).c_str());
	if (k == "min-clicks" || k == "window-ms" || k == "duty-cycle" || k == "hold-release-ms" ||
		k == "idle-timeout-ms" || k == "wave-steepness" || k == "wave-deadzone") {
		return static_cast<double>(S<int64_t>(key));
	}
	return S<double>(key);
}

static double nowMs() {
	using namespace std::chrono;
	return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

static std::mt19937& rng() {
	static std::mt19937 r{std::random_device{}()};
	return r;
}

static double rand01() {
	return std::uniform_real_distribution<double>(0.0, 1.0)(rng());
}

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

struct Cycle {
	double down;  // when the real button went down (ms)
	double up;    // when it came back up (ms)
};

struct SpamState {
	std::deque<double> downs;   // timestamps (ms) of recent REAL presses
	std::deque<Cycle> cycles;   // completed press+release pairs (for alternation detection)
	bool active = false;        // assist currently driving the input
	bool physDown = false;      // is the real button held right now
	bool gameDown = false;      // is the game currently receiving "down"
	bool injecting = false;     // guard so our own clicks bypass the hook
	bool pressWasAlt = false;   // last injected press used player alternation
	bool targetP1 = true;       // which player got the last alternated press
	double physDownAt = 0.0;
	double lastPhys = 0.0;
	double phaseStart = 0.0;    // when the current press/release phase began
	double jit = 1.0;           // humanization multiplier for the current phase
	double cps = 0.0;           // detected (smoothed) CPS
	double drift = 0.0;         // humanization CPS drift
	double driftTarget = 0.0;
	double driftTimer = 0.0;

	// ship straight-flight controller
	bool hasTarget = false;
	double targetY = 0.0;
	double lastY = 0.0;
	double bias = 0.5;          // learned hold/release balance
	bool shipLocked = false;

	// wave direction (zigzag trending up / down / straight)
	int waveDir = -2;           // -2 not in wave, -1 down, 0 straight, 1 up
	double userDuty = 0.5;      // smoothed share of each cycle the player holds
	bool hasUserDuty = false;
	bool waveAhead = false;     // direction came from reading ahead in the level
	double laSlope = 0.0;       // smoothed corridor slope ahead (1 = 45 degrees up)
	bool hasLa = false;
	double laLastValid = 0.0;
	double laNext = 0.0;

	// forcing the wave up / down
	int forceDir = 0;           // +1 up, -1 down, 0 none
	bool forced = false;        // assist was started by a force key / button
	bool waveForced = false;
	std::string shownText;

	long shownTenths = -1;
	int shownWaveDir = -2;
	bool shownAhead = false;
	bool shownShip = false;
	unsigned altCounter = 0;
	WeakRef<CCLabelBMFont> label;   // weak: the label dies with its PlayLayer
};

static SpamState g;

static void clearHistory() {
	g.downs.clear();
	g.cycles.clear();
}

// The highest CPS the assist may click at.
static double maxCps() {
	return num("max-cps");
}

static void resetState() {
	auto weak = g.label;
	g = SpamState{};
	g.label = weak;
	if (auto label = weak.lock()) label->setVisible(false);
}

static void updateLabel() {
	auto label = g.label.lock();
	if (!label) return;
	bool show = g.active && S<bool>("show-indicator");
	label->setVisible(show);
	if (!show) {
		g.shownText.clear();
		return;
	}

	std::string text;
	double cps = S<std::string>("mode") == "Fixed" ? num("fixed-cps") : g.cps;
	cps = std::min(cps, maxCps());
	text = fmt::format("SPAM ASSIST  {:.1f} CPS", std::round(cps * 10.0) / 10.0);
	if (g.shipLocked) text += "  |  SHIP";
	else if (g.waveDir == 1) text += "  |  WAVE UP";
	else if (g.waveDir == -1) text += "  |  WAVE DOWN";
	else if (g.waveDir == 0) text += "  |  WAVE STRAIGHT";
	if (!g.shipLocked && g.waveDir != -2) {
		if (g.waveForced) text += " (FORCED)";
		else if (g.waveAhead) text += " (AHEAD)";
	}
	if (text != g.shownText) {
		g.shownText = text;
		label->setString(text.c_str());
	}
}

static bool isActivePlayLayer(GJBaseGameLayer* layer) {
	auto pl = PlayLayer::get();
	return pl && static_cast<GJBaseGameLayer*>(pl) == layer;
}

static bool inShip(GJBaseGameLayer* l) {
	return l->m_player1 && l->m_player1->m_isShip;
}

// Send a synthetic press/release into the game.
static void sendInput(GJBaseGameLayer* l, bool down) {
	g.injecting = true;
	bool dual = l->m_gameState.m_isDualMode;
	if (down) {
		bool alt = dual && S<bool>("alternate-players");
		g.pressWasAlt = alt;
		if (alt) {
			g.targetP1 = (g.altCounter++ % 2 == 0);
			l->handleButton(true, 1, g.targetP1);
		} else {
			l->handleButton(true, 1, true);
			if (dual) l->handleButton(true, 1, false);
		}
	} else {
		if (g.pressWasAlt) {
			l->handleButton(false, 1, g.targetP1);
		} else {
			l->handleButton(false, 1, true);
			if (dual) l->handleButton(false, 1, false);
		}
	}
	g.injecting = false;
	g.gameDown = down;
}

// Stop driving input and make the game match what the real button is doing.
static void deactivate(GJBaseGameLayer* l) {
	if (!g.active) return;
	g.active = false;
	if (g.physDown) {
		if (!g.gameDown) {
			sendInput(l, true);
		} else if (g.pressWasAlt) {
			sendInput(l, false);
			sendInput(l, true);
		}
	} else if (g.gameDown) {
		sendInput(l, false);
	}
	clearHistory();
	g.hasTarget = false;
	g.shipLocked = false;
	g.waveDir = -2;
	g.hasUserDuty = false;
	g.waveAhead = false;
	g.hasLa = false;
	updateLabel();
}

// Record real player-button presses after Geometry Dash resolves its keybinds.
static void noteDown(double t) {
	// Both players receive the same click in dual mode: ignore the duplicate.
	if (!g.downs.empty() && t - g.downs.back() < 4.0) {
		g.physDown = true;
		g.lastPhys = t;
		return;
	}
	// Smooth the detected CPS while active ("Match" mode).
	if (g.active && !g.downs.empty()) {
		double gap = t - g.downs.back();
		if (gap > 1.0) {
			double inst = std::clamp(1000.0 / gap, 2.0, 60.0);
			g.cps = g.cps * 0.7 + inst * 0.3;
		}
	}
	g.physDown = true;
	g.physDownAt = t;
	g.lastPhys = t;
	g.downs.push_back(t);
	if (g.downs.size() > 64) g.downs.pop_front();
}

static void noteUp(GJBaseGameLayer* l, double t) {
	if (!g.physDown) return;
	g.physDown = false;
	g.lastPhys = t;
	double held = t - g.physDownAt;
	g.cycles.push_back({g.physDownAt, t});
	if (g.cycles.size() > 64) g.cycles.pop_front();
	if (held > static_cast<double>(num("hold-release-ms"))) {
		// A deliberate hold is not spam.
		clearHistory();
		deactivate(l);
	}
}

// Measures the player's own hold/release balance. Holding longer than releasing
// makes the wave zigzag climb, releasing longer makes it fall.
static bool measureUserDuty(double now, double& out) {
	double window = static_cast<double>(num("window-ms"));
	while (!g.cycles.empty() && now - g.cycles.front().up > window) g.cycles.pop_front();

	size_t n = g.cycles.size();
	if (n < 3) return false;

	size_t first = n > 8 ? n - 8 : 0;
	double holdSum = 0.0, gapSum = 0.0;
	size_t holdN = 0, gapN = 0;
	for (size_t i = first; i < n; i++) {
		holdSum += g.cycles[i].up - g.cycles[i].down;
		holdN++;
		if (i + 1 < n) {
			gapSum += g.cycles[i + 1].down - g.cycles[i].up;
			gapN++;
		}
	}
	if (gapN == 0 || holdSum <= 0.0 || gapSum <= 0.0) return false;

	double H = holdSum / static_cast<double>(holdN);
	double G = gapSum / static_cast<double>(gapN);
	out = H / (H + G);
	return true;
}

// Does the recent input look like real up/down alternation?
// Every completed press+release must have a short, even hold, and the gaps
// between presses must be short and even too (press, release, press, release...).
static bool looksAlternating(double now) {
	double window = static_cast<double>(num("window-ms"));
	while (!g.cycles.empty() && now - g.cycles.front().up > window) g.cycles.pop_front();

	size_t need = std::max<size_t>(3, static_cast<size_t>(num("min-clicks")) - 1);
	if (g.cycles.size() < need || g.downs.empty()) return false;

	// The press that is happening right now must come after the last release.
	double currentDown = g.downs.back();
	if (currentDown <= g.cycles.back().up) return false;

	std::vector<double> holds, gaps;
	for (size_t i = 0; i < g.cycles.size(); i++) {
		double hold = g.cycles[i].up - g.cycles[i].down;
		if (hold <= 0.0) return false;
		holds.push_back(hold);

		double nextDown = (i + 1 < g.cycles.size()) ? g.cycles[i + 1].down : currentDown;
		double gap = nextDown - g.cycles[i].up;
		if (gap <= 0.0) return false;
		gaps.push_back(gap);
	}

	auto cv = [](std::vector<double> const& v) {
		double mean = 0.0;
		for (double x : v) mean += x;
		mean /= static_cast<double>(v.size());
		double var = 0.0;
		for (double x : v) var += (x - mean) * (x - mean);
		var /= static_cast<double>(v.size());
		return std::sqrt(var) / mean;
	};

	double tol = num("alternate-tolerance");
	return cv(holds) <= tol && cv(gaps) <= tol;
}

// Decide whether the player's recent clicks count as "spam".
static bool shouldEngage(GJBaseGameLayer* l) {
	if (l->m_player1 && l->m_player1->m_isDead) return false;

	double now = nowMs();
	double window = static_cast<double>(num("window-ms"));
	while (!g.downs.empty() && now - g.downs.front() > window) g.downs.pop_front();

	size_t n = g.downs.size();
	if (n < static_cast<size_t>(num("min-clicks"))) return false;

	double span = g.downs.back() - g.downs.front();
	if (span <= 0.0) return false;

	double cps = (n - 1) * 1000.0 / span;
	if (cps < num("cps-threshold")) return false;

	if (S<bool>("smart-detect")) {
		std::vector<double> iv;
		iv.reserve(n - 1);
		for (size_t i = 1; i < n; i++) iv.push_back(g.downs[i] - g.downs[i - 1]);

		double mean = span / static_cast<double>(n - 1);
		double var = 0.0;
		for (double v : iv) var += (v - mean) * (v - mean);
		var /= static_cast<double>(iv.size());
		double cv = std::sqrt(var) / mean;

		// Timing must be even enough to look like rhythmic spam.
		if (cv > num("consistency")) return false;
		// Player is slowing down / ending the spam: don't take over.
		if (iv.back() > mean * 1.8) return false;
	}

	// Alternation detection: the player must really be alternating up and down.
	if (S<bool>("alternate-detect") && !looksAlternating(now)) return false;

	g.cps = cps;
	return true;
}

// Ship straight-flight: a small PID-style controller that picks the share of each
// click cycle the button is held, so the ship's height stays locked in place.
static double shipDuty(GJBaseGameLayer* l, double dt) {
	auto p = l->m_player1;
	double y = p->getPositionY();
	double sdt = std::clamp(dt, 1e-4, 0.05);

	if (!g.hasTarget) {
		g.targetY = y;
		g.lastY = y;
		g.bias = 0.5;
		g.hasTarget = true;
		return 0.5;
	}

	double vy = (y - g.lastY) / sdt;
	g.lastY = y;

	// Big jump (portal, gravity change, etc.): lock onto the new height.
	if (std::abs(g.targetY - y) > 150.0) {
		g.targetY = y;
		g.bias = 0.5;
		return 0.5;
	}

	double k = num("ship-correction");
	double err = g.targetY - y;
	double sign = p->m_isUpsideDown ? -1.0 : 1.0;

	g.bias += sign * 0.002 * k * err * sdt;
	g.bias = std::clamp(g.bias, 0.2, 0.8);

	double u = g.bias + sign * (0.006 * k * err - 0.003 * k * vy);
	return std::clamp(u, 0.12, 0.88);
}

// Random timing multiplier for the next press/release phase.
static double phaseJitter(bool humanizeActive) {
	if (!humanizeActive) return 1.0;
	double sigma = num("humanize-timing") / 100.0 / 2.0;
	if (sigma <= 0.0) return 1.0;
	std::normal_distribution<double> nd(0.0, sigma);
	return std::clamp(1.0 + nd(rng()), 0.5, 1.6);
}

// ---------------------------------------------------------------------------
// Look ahead (experimental): read the level in front of the player
// ---------------------------------------------------------------------------

struct Pt {
	float x, y;
};

static std::vector<Pt> g_pts;      // solid / hazard / slope objects, sorted by x
static void* g_ptsFor = nullptr;   // the layer these points were built for

static void clearPoints() {
	g_pts.clear();
	g_ptsFor = nullptr;
}

static void buildPoints(GJBaseGameLayer* l) {
	g_pts.clear();
	g_ptsFor = l;
	if (!l->m_objects) return;
	for (auto obj : CCArrayExt<GameObject*>(l->m_objects)) {
		if (!obj) continue;
		auto t = obj->m_objectType;
		if (t == GameObjectType::Solid || t == GameObjectType::Hazard || t == GameObjectType::Slope) {
			auto p = obj->getPosition();
			g_pts.push_back({p.x, p.y});
		}
	}
	std::sort(g_pts.begin(), g_pts.end(), [](Pt const& a, Pt const& b) { return a.x < b.x; });
}

// Looks up and down from refY at column x for the nearest solid / hazard.
static void sampleColumn(double x, double refY, double& up, double& down, bool& hasUp, bool& hasDown) {
	const double w = 45.0;       // half width of the column that is sampled
	const double range = 300.0;  // how far above / below to look
	auto lo = std::lower_bound(g_pts.begin(), g_pts.end(), x - w,
		[](Pt const& p, double v) { return p.x < v; });

	up = 1e9;
	down = 1e9;
	for (auto it = lo; it != g_pts.end() && it->x <= x + w; ++it) {
		double dy = it->y - refY;
		if (dy > 8.0 && dy < range) up = std::min(up, dy);
		else if (dy < -8.0 && dy > -range) down = std::min(down, -dy);
	}
	hasUp = up < 1e8;
	hasDown = down < 1e8;
}

// Follows the middle of a corridor from column to column. If only one wall is
// visible, the last known width is used to keep following it.
struct Tracker {
	double refY;
	double half = 0.0;
};

static bool trackMid(Tracker& tr, double x, double& mid, double* halfOut = nullptr) {
	double up, down;
	bool hasUp, hasDown;
	sampleColumn(x, tr.refY, up, down, hasUp, hasDown);

	if (hasUp && hasDown) {
		tr.half = (up + down) / 2.0;
		mid = tr.refY + (up - down) / 2.0;
	} else if (hasDown && tr.half > 0.0) {
		mid = (tr.refY - down) + tr.half;
	} else if (hasUp && tr.half > 0.0) {
		mid = (tr.refY + up) - tr.half;
	} else {
		return false;
	}
	tr.refY = mid;
	if (halfOut) *halfOut = tr.half;
	return true;
}

// Slope of the corridor ahead, in "height per distance": 1 = 45 degrees up,
// -1 = 45 degrees down, 0 = flat. Positive always means "the way you hold".
// Several columns are sampled and a straight line is fitted through them, which
// is much steadier than comparing just two points.
static bool lookAheadSlope(GJBaseGameLayer* l, double& slope) {
	auto p = l->m_player1;
	if (!p || g_pts.empty()) return false;

	double dist = std::max(60.0, S<double>("exp-lookahead-distance"));
	double px = p->getPositionX();
	double py = p->getPositionY();

	Tracker tr{py};
	double mid;
	trackMid(tr, px + 15.0, mid);   // learn the corridor width at the player (may fail)

	std::vector<std::pair<double, double>> pts;
	const int N = 7;
	for (int i = 0; i < N; i++) {
		double x = px + dist * (0.2 + 0.8 * i / (N - 1));
		if (trackMid(tr, x, mid)) pts.push_back({x, mid});
	}
	if (pts.size() < 3) return false;

	// least squares line through (x, mid)
	double mx = 0.0, my = 0.0;
	for (auto const& q : pts) { mx += q.first; my += q.second; }
	mx /= pts.size();
	my /= pts.size();
	double num_ = 0.0, den = 0.0;
	for (auto const& q : pts) {
		num_ += (q.first - mx) * (q.second - my);
		den += (q.first - mx) * (q.first - mx);
	}
	if (den < 1e-6) return false;

	slope = num_ / den;
	if (p->m_isUpsideDown) slope = -slope;   // holding goes down when gravity is flipped
	return true;
}

// ---------------------------------------------------------------------------
// Forcing the wave up / down
// ---------------------------------------------------------------------------

static bool inWave(GJBaseGameLayer* l) {
	return l->m_player1 && l->m_player1->m_isDart;
}

static bool isPaused() {
	auto scene = CCScene::get();
	return scene && scene->getChildByType<PauseLayer>(0);
}

// dir: +1 = up, -1 = down, 0 = off. Starts the assist if it is not running.
static void setForce(int dir) {
	g.forceDir = dir;
	auto pl = PlayLayer::get();
	if (!pl || isPaused()) return;
	auto l = static_cast<GJBaseGameLayer*>(pl);

	if (dir != 0 && !g.active && inWave(l) && S<bool>("enabled")) {
		g.active = true;
		g.forced = true;
		g.phaseStart = nowMs();
		g.jit = 1.0;
		g.hasTarget = false;
		if (g.cps < 2.0) g.cps = num("fixed-cps");
		updateLabel();
	}
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------

class $modify(SpamAssistLayer, GJBaseGameLayer) {
	void handleButton(bool down, int button, bool isPlayer1) {
		if (g.injecting || button != 1 || !isActivePlayLayer(this)) {
			return GJBaseGameLayer::handleButton(down, button, isPlayer1);
		}

		if (!S<bool>("enabled")) {
			return GJBaseGameLayer::handleButton(down, button, isPlayer1);
		}

		double t = nowMs();
		if (down) noteDown(t);
		else noteUp(this, t);

		// While the assist drives, real input is swallowed.
		if (g.active) return;

		GJBaseGameLayer::handleButton(down, button, isPlayer1);
		g.gameDown = down;

		if (down && shouldEngage(this)) {
			g.active = true;
			g.phaseStart = nowMs();
			g.jit = 1.0;
			g.hasTarget = false;
			updateLabel();
		}
	}

	void update(float dt) {
		if (g.active && isActivePlayLayer(this)) {
			double t = nowMs();
			double hold = static_cast<double>(num("hold-release-ms"));
			double idle = static_cast<double>(num("idle-timeout-ms"));

			if (!S<bool>("enabled")) {
				deactivate(this);
			} else if (g.forced && (g.forceDir == 0 || !inWave(this))) {
				g.forced = false;          // force key released (or the wave ended)
				deactivate(this);
			} else if (!g.forced && g.physDown && t - g.physDownAt > hold) {
				deactivate(this);          // user is holding: give control back
			} else if (!g.forced && !g.physDown && t - g.lastPhys > idle) {
				deactivate(this);          // user stopped spamming
			} else if (this->m_player1 && this->m_player1->m_isDead) {
				deactivate(this);
			} else {
				bool ship = inShip(this) && S<bool>("ship-straight");
				g.shipLocked = ship;
				if (!ship) g.hasTarget = false;

				// Humanization is skipped in ship mode unless explicitly allowed,
				// so the ship stays perfectly straight.
				bool human = S<bool>("humanize") && (!ship || S<bool>("humanize-ship"));

				// Slow CPS drift, like a real hand speeding up and slowing down.
				double drift = 0.0;
				if (human) {
					g.driftTimer -= dt;
					if (g.driftTimer <= 0.0) {
						g.driftTarget = (rand01() * 2.0 - 1.0) * num("humanize-drift");
						g.driftTimer = 0.4 + rand01() * 0.9;
					}
					g.drift += (g.driftTarget - g.drift) * std::min(1.0, static_cast<double>(dt) * 3.0);
					drift = g.drift;
				} else {
					g.drift = g.driftTarget = 0.0;
				}

				double cps = S<std::string>("mode") == "Fixed" ? num("fixed-cps") : g.cps;
				cps = std::clamp(cps + drift, 2.0, std::max(2.0, maxCps()));

				double period = 1000.0 / cps;
				double duty = std::clamp(num("duty-cycle"), 1.0, 99.0) / 100.0;
				if (ship) duty = shipDuty(this, dt);

				// Wave: recognise whether the player's zigzag climbs, falls or runs
				// straight, and keep the same direction.
				int dirNow = -2;
				bool wave = !ship && this->m_player1 && this->m_player1->m_isDart;
				// Experimental look ahead: read the corridor in front of the player.
				if (wave && S<bool>("exp-lookahead")) {
					if (g_ptsFor != this) buildPoints(this);
					if (t >= g.laNext) {
						g.laNext = t + 30.0;
						double sl;
						if (lookAheadSlope(this, sl)) {
							double alpha = 1.0 - std::clamp<int64_t>(S<int64_t>("la-smoothing"), 0, 95) / 100.0;
							g.laSlope = g.hasLa ? g.laSlope * (1.0 - alpha) + sl * alpha : sl;
							g.hasLa = true;
							g.laLastValid = t;
						}
					}
					if (g.hasLa && t - g.laLastValid > 600.0) g.hasLa = false;
				}

				bool useAhead = wave && S<bool>("exp-lookahead") && g.hasLa;
				if (useAhead) {
					// Following a corridor with slope s needs a hold share of (1 + s) / 2.
					double strength = std::clamp<int64_t>(S<int64_t>("la-strength"), 10, 300) / 100.0;
					double minS = std::clamp<int64_t>(S<int64_t>("la-min-slope"), 0, 60) / 100.0;
					double maxHold = std::clamp<int64_t>(S<int64_t>("la-max-hold"), 60, 100) / 100.0;
					double sl = std::clamp(g.laSlope * strength, -1.0, 1.0);
					if (std::abs(sl) < minS) sl = 0.0;
					double d = std::clamp(0.5 + 0.5 * sl, 1.0 - maxHold, maxHold);
					double dz = std::clamp(num("wave-deadzone"), 0.0, 40.0) / 100.0;
					if (d > 0.5 + dz) dirNow = 1;
					else if (d < 0.5 - dz) dirNow = -1;
					else dirNow = 0;
					duty = dirNow == 0 ? 0.5 : d;
				} else if (wave) {
					std::string wd = S<std::string>("wave-direction");
					double steep = std::clamp(num("wave-steepness"), 50.0, 99.0) / 100.0;
					double dz = std::clamp(num("wave-deadzone"), 0.0, 40.0) / 100.0;
					if (wd == "Straight") {
						duty = 0.5;
						dirNow = 0;
					} else if (wd == "Up") {
						duty = steep;
						dirNow = 1;
					} else if (wd == "Down") {
						duty = 1.0 - steep;
						dirNow = -1;
					} else {
						// "Match Me": copy the balance of the player's own clicks.
						double meas;
						if (measureUserDuty(t, meas)) {
							g.userDuty = g.hasUserDuty ? g.userDuty * 0.8 + meas * 0.2 : meas;
							g.hasUserDuty = true;
						}
						double d = g.hasUserDuty ? g.userDuty : duty;
						if (d > 0.5 + dz) dirNow = 1;
						else if (d < 0.5 - dz) dirNow = -1;
						else dirNow = 0;
						duty = dirNow == 0 ? 0.5 : std::clamp(d, 0.15, 0.85);
					}
				}
				// A force key / button wins over everything else: go up or down right now.
				bool forcedNow = wave && g.forceDir != 0;
				if (forcedNow) {
					double fs = std::clamp<int64_t>(S<int64_t>("wave-force-strength"), 60, 100) / 100.0;
					duty = g.forceDir > 0 ? fs : 1.0 - fs;
					if (this->m_player1->m_isUpsideDown) duty = 1.0 - duty;
					dirNow = g.forceDir;
				}
				g.waveForced = forcedNow;
				g.waveDir = dirNow;
				g.waveAhead = useAhead && !forcedNow;

				double downDur = period * duty;
				double upDur = period - downDur;

				// Experimental: extra time added to every press / release phase.
				if (expOn()) {
					downDur += std::max(0.0, S<double>("exp-press-delay-ms"));
					upDur += std::max(0.0, S<double>("exp-release-delay-ms"));
				}

				// If we fell far behind (lag spike), resync instead of burst-clicking.
				if (t - g.phaseStart > period * 2.0) g.phaseStart = t;

				// At the extremes there is nothing to toggle: just hold (or stay released).
				bool solid = duty >= 0.995 || duty <= 0.005;
				if (solid) {
					bool wantDown = duty >= 0.995;
					if (g.gameDown != wantDown) sendInput(this, wantDown);
					g.phaseStart = t;
				}

				double dur = (g.gameDown ? downDur : upDur) * g.jit;
				if (!solid && t - g.phaseStart >= dur) {
					g.phaseStart += dur;
					g.jit = phaseJitter(human);

					if (g.gameDown) {
						sendInput(this, false);
					} else {
						// Optional human "missed click" (never in ship mode).
						bool miss = human && !ship &&
							rand01() < num("humanize-miss") / 100.0;
						if (!miss) sendInput(this, true);
					}
				}
				updateLabel();
			}
		}
		GJBaseGameLayer::update(dt);
	}
};

class $modify(SpamAssistPlayLayer, PlayLayer) {
	void setupHasCompleted() {
		// Drop any label from a previous level before the original runs,
		// because it calls resetLevel (our hook) internally.
		g.label = WeakRef<CCLabelBMFont>();
		clearPoints();
		resetState();
		PlayLayer::setupHasCompleted();
		resetState();

		auto label = CCLabelBMFont::create("", "bigFont.fnt");
		label->setID("indicator"_spr);
		label->setScale(0.35f);
		label->setOpacity(170);
		label->setAnchorPoint({0.f, 1.f});
		auto win = CCDirector::get()->getWinSize();
		label->setPosition({6.f, win.height - 6.f});
		label->setVisible(false);
		label->setZOrder(100);
		this->m_uiLayer->addChild(label);
		g.label = label;

#ifdef GEODE_IS_MOBILE
		// On-screen buttons for phones, where there are no keys: force the wave up
		// or down (tap again to release) and switch look ahead on or off.
		if (S<bool>("show-touch-controls")) {
			auto menu = CCMenu::create();
			menu->setID("touch-menu"_spr);
			menu->setPosition({0.f, 0.f});

			auto make = [&](char const* text, SEL_MenuHandler cb, float y) {
				auto spr = ButtonSprite::create(text, "bigFont.fnt", "GJ_button_04.png", .6f);
				spr->setScale(.5f);
				auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
				btn->setPosition({win.width - 30.f, y});
				menu->addChild(btn);
			};
			make("UP", menu_selector(SpamAssistPlayLayer::onForceUp), 120.f);
			make("DN", menu_selector(SpamAssistPlayLayer::onForceDown), 90.f);
			make("AH", menu_selector(SpamAssistPlayLayer::onToggleAhead), 60.f);
			this->m_uiLayer->addChild(menu, 99);
		}
#endif
	}

	void onForceUp(CCObject*) {
		setForce(g.forceDir == 1 ? 0 : 1);
	}

	void onForceDown(CCObject*) {
		setForce(g.forceDir == -1 ? 0 : -1);
	}

	void onToggleAhead(CCObject*) {
		bool on = !S<bool>("exp-lookahead");
		(void)Mod::get()->setSettingValue<bool>("exp-lookahead", on);
		Notification::create(on ? "Look ahead ON" : "Look ahead OFF", NotificationIcon::Info, 1.f)->show();
	}

	void resetLevel() {
		resetState();
		PlayLayer::resetLevel();
	}

	void destroyPlayer(PlayerObject* player, GameObject* obj) {
		resetState();
		PlayLayer::destroyPlayer(player, obj);
	}

	void pauseGame(bool p0) {
		if (g.active && g.gameDown && !g.physDown) sendInput(this, false);
		resetState();
		PlayLayer::pauseGame(p0);
	}

	void onQuit() {
		resetState();
		g.label = WeakRef<CCLabelBMFont>();
		clearPoints();
		PlayLayer::onQuit();
	}
};

// ---------------------------------------------------------------------------
// Force-direction bindings are Geode gameplay actions and are shown in the
// in-game keybindings screen on Geode 6. On Android they work with a physical
// or Bluetooth keyboard; the on-screen buttons cover plain touch play.
// ---------------------------------------------------------------------------

$on_game(Loaded) {
	// Hold to make the wave go up / down right away.
	listenForKeybindSettingPresses("wave-up-key",
		[](Keybind const& keybind, bool down, bool repeat, double timestamp) {
			if (repeat) return;
			if (down) setForce(1);
			else if (g.forceDir == 1) setForce(0);
		}
	);
	listenForKeybindSettingPresses("wave-down-key",
		[](Keybind const& keybind, bool down, bool repeat, double timestamp) {
			if (repeat) return;
			if (down) setForce(-1);
			else if (g.forceDir == -1) setForce(0);
		}
	);
}
