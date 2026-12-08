// Dash Learner - a tiny self-learning Geometry Dash bot (Geode mod).
//
// What it does:
//   * Looks at the next hazard ahead of the player (distance + height difference).
//   * Picks one of two actions from a small Q-table, depending on the game mode:
//       - cube: tap to jump (only from the ground)
//       - ship: hold to fly up, release to fall
//       - ufo : tap to bump up (any time)
//   * Every time it clears a hazard the decisions it made are rewarded,
//     every time it dies next to one they are punished.
//   * Game mode and gravity (normal / upside down after a gravity portal) are part
//     of the state, so each combination is learned separately.
//   * The table is relative (distance/height), not per-level, so what it learns on
//     one level carries over to others. It is saved to disk between sessions.
//
// Known limits: cube, ship and UFO only. Reacts only to hazard objects
// (spikes, saws). Understands gravity portals. Ignores blocks, orbs, pads, ball,
// wave, robot, spider and swing. It is a baseline, not a finished level-beater.

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>
#include <span>
#include <vector>

using namespace geode::prelude;

namespace {
	constexpr int   DX_BUCKETS = 15;     // 15 buckets x 10 units = 150 units look-ahead
	constexpr float DX_STEP    = 10.f;
	constexpr int   DY_BUCKETS = 7;      // hazard height relative to player: -3..+3 (30 units each)
	constexpr float LOOKAHEAD  = DX_BUCKETS * DX_STEP;
	constexpr float ALPHA      = 0.2f;   // learning rate
	constexpr int   LOG_LIMIT  = 400;    // max remembered decisions before a reward

	enum Mode   { MODE_CUBE = 0, MODE_SHIP = 1, MODE_UFO = 2, MODE_COUNT = 3 };
	enum Action { WAIT = 0, JUMP = 1 };  // cube/ufo: tap or not; ship: release or hold

	constexpr int GRAVITY_STATES = 2;    // 0 = normal gravity, 1 = upside down
	constexpr int N_STATES = MODE_COUNT * GRAVITY_STATES * DY_BUCKETS * DX_BUCKETS;

	struct Hazard   { float x, y; };
	struct Decision { int state; int action; };

	// The decision that was taken closest to the hazard we are currently facing.
	// That is the one that actually decided whether the hazard was cleared or not,
	// so it is the one that gets rewarded or punished.
	struct Focus {
		int   state  = -1;
		int   action = WAIT;
		float bestDx = 1e9f;
	};

	struct Brain {
		std::array<std::array<float, 2>, N_STATES> q{};
		std::vector<Hazard>   hazards;
		std::vector<Decision> log;      // decisions made since the last reward
		Focus                focus;     // decision closest to the current hazard
		size_t next = 0;                // index of the next hazard ahead
		int    deaths = 0;
		bool   releasePending = false;  // a one-frame tap must be released
		bool   holding = false;         // ship is currently holding the button
		bool   timeScaled = false;
		std::mt19937 rng{std::random_device{}()};
	} g;

	auto brainPath() {
		return Mod::get()->getSaveDir() / "qtable.bin";
	}

	void initBrain() {
		for (auto& row : g.q) {
			row[WAIT] = 0.1f;  // slight bias towards not acting
			row[JUMP] = 0.f;
		}
	}

	void saveBrain() {
		std::vector<uint8_t> buf(sizeof(g.deaths) + sizeof(g.q));
		std::memcpy(buf.data(), &g.deaths, sizeof(g.deaths));
		std::memcpy(buf.data() + sizeof(g.deaths), g.q.data(), sizeof(g.q));
		(void)geode::utils::file::writeBinary(brainPath(), std::span<const uint8_t>(buf));
	}

	void loadBrain() {
		initBrain();
		if (Mod::get()->getSettingValue<bool>("reset-brain")) {
			std::error_code ec;
			std::filesystem::remove(std::filesystem::path(brainPath().string()), ec);
			Mod::get()->setSettingValue<bool>("reset-brain", false);
			return;
		}
		auto res = geode::utils::file::readBinary(brainPath());
		if (!res) return;
		auto const& buf = *res;
		// Old save files have a different size, so they are ignored.
		if (buf.size() != sizeof(g.deaths) + sizeof(g.q)) return;
		std::memcpy(&g.deaths, buf.data(), sizeof(g.deaths));
		std::memcpy(g.q.data(), buf.data() + sizeof(g.deaths), sizeof(g.q));
	}

	// -1 means a mode the bot does not handle yet.
	int currentMode(PlayerObject* p) {
		if (p->m_isShip) return MODE_SHIP;
		if (p->m_isBird) return MODE_UFO;
		if (p->m_isBall || p->m_isDart || p->m_isRobot || p->m_isSpider || p->m_isSwing) return -1;
		return MODE_CUBE;
	}

	int stateIndex(int mode, bool flipped, float dx, float dy) {
		int xb = std::clamp(static_cast<int>(dx / DX_STEP), 0, DX_BUCKETS - 1);
		int yb = std::clamp(static_cast<int>(std::lround(dy / 30.f)), -3, 3) + 3;
		int gb = flipped ? 1 : 0;
		return ((mode * GRAVITY_STATES + gb) * DY_BUCKETS + yb) * DX_BUCKETS + xb;
	}

	void logDecision(int state, int action) {
		if (g.log.size() < LOG_LIMIT) g.log.push_back({state, action});
	}

	// Move the remembered decisions towards reward r, then clear the log.
	void applyReward(float r) {
		for (auto const& d : g.log) {
			if (g.focus.state >= 0 && d.state == g.focus.state && d.action == g.focus.action) continue;
			float& v = g.q[d.state][d.action];
			v += ALPHA * (r - v);
		}
		if (g.focus.state >= 0) {
			// The decision closest to the hazard carries the most weight.
			float& v = g.q[g.focus.state][g.focus.action];
			v += ALPHA * (r - v);
		}
		g.log.clear();
		g.focus = {};
	}

	float epsilon() {
		// Explore a lot at first, settle at 2% random choices.
		return std::max(0.02f, 0.25f * std::exp(-static_cast<float>(g.deaths) / 300.f));
	}

	int chooseAction(int state) {
		std::uniform_real_distribution<float> u(0.f, 1.f);
		if (u(g.rng) < epsilon()) return (u(g.rng) < 0.5f) ? JUMP : WAIT;
		return g.q[state][JUMP] > g.q[state][WAIT] ? JUMP : WAIT;
	}

	char const* modeName(int mode) {
		switch (mode) {
			case MODE_SHIP: return "ship";
			case MODE_UFO:  return "ufo";
			case MODE_CUBE: return "cube";
			default:        return "idle";
		}
	}
}

$on_mod(Loaded) {
	loadBrain();
}

class $modify(LearnerLayer, PlayLayer) {
	struct Fields {
		CCLabelBMFont* hud = nullptr;
		int frame = 0;
	};

	void setHold(bool on) {
		if (!m_player1) return;
		if (on == g.holding) return;
		if (on) m_player1->pushButton(PlayerButton::Jump);
		else    m_player1->releaseButton(PlayerButton::Jump);
		g.holding = on;
	}

	void setupHasCompleted() {
		PlayLayer::setupHasCompleted();

		g.hazards.clear();
		g.log.clear();
		g.focus = {};
		g.next = 0;
		g.releasePending = false;
		g.holding = false;

		for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
			if (obj && obj->m_objectType == GameObjectType::Hazard) {
				g.hazards.push_back({obj->getPositionX(), obj->getPositionY()});
			}
		}
		std::sort(g.hazards.begin(), g.hazards.end(),
			[](Hazard const& a, Hazard const& b) { return a.x < b.x; });

		// The level can be set up more than once, so never stack HUD labels.
		if (m_fields->hud) {
			m_fields->hud->removeFromParent();
			m_fields->hud = nullptr;
		}
		if (!m_uiLayer) return;

		auto hud = CCLabelBMFont::create("", "bigFont.fnt");
		hud->setScale(0.3f);
		hud->setAnchorPoint({0.f, 1.f});
		hud->setPosition({6.f, CCDirector::get()->getWinSize().height - 6.f});
		hud->setOpacity(160);
		m_uiLayer->addChild(hud);
		m_fields->hud = hud;
	}

	void resetLevel() {
		PlayLayer::resetLevel();
		g.log.clear();
		g.focus = {};
		g.next = 0;
		g.releasePending = false;
		g.holding = false;
	}

	void postUpdate(float dt) {
		PlayLayer::postUpdate(dt);

		bool on = Mod::get()->getSettingValue<bool>("enabled");
		auto* sched = CCDirector::get()->getScheduler();

		if (!on) {
			if (g.timeScaled) {
				sched->setTimeScale(1.f);
				g.timeScaled = false;
			}
			// The ship must not keep flying after the bot is turned off.
			setHold(false);
			return;
		}
		sched->setTimeScale(static_cast<float>(Mod::get()->getSettingValue<double>("train-speed")));
		g.timeScaled = true;

		auto* p = m_player1;
		if (!p || p->m_isDead) return;

		// A cube or UFO tap lasts exactly one frame.
		if (g.releasePending) {
			m_player1->releaseButton(PlayerButton::Jump);
			g.releasePending = false;
		}

		int mode = currentMode(p);
		if (mode < 0) {
			setHold(false);
			return;
		}
		// Ship hold must not leak into another mode.
		if (mode != MODE_SHIP) setHold(false);

		if (m_fields->hud && (++m_fields->frame % 20 == 0)) {
			m_fields->hud->setString(
				fmt::format("Learner  {}  deaths {}  explore {:.0f}%",
					modeName(mode), g.deaths, epsilon() * 100.f).c_str());
		}

		float px = p->getPositionX();
		float py = p->getPositionY();

		// Hazards we have passed: whatever we did around them worked, so reward it.
		while (g.next < g.hazards.size() && g.hazards[g.next].x < px - 15.f) {
			applyReward(+1.f);
			g.next++;
		}
		if (g.next >= g.hazards.size()) {
			setHold(false);
			return;
		}

		auto const& h = g.hazards[g.next];
		float dx = h.x - px;
		if (dx > LOOKAHEAD) {            // nothing close enough to react to
			setHold(false);
			return;
		}
		if (mode == MODE_CUBE && !p->m_isOnGround) return;  // a cube can only jump from the ground

		// Upside down, "above" and "below" swap, so mirror the height difference.
		bool flipped = p->m_isUpsideDown;
		float dy = flipped ? (py - h.y) : (h.y - py);
		int state  = stateIndex(mode, flipped, dx, dy);
		int action = chooseAction(state);
		logDecision(state, action);

		// Remember the decision that was made closest to the hazard.
		if (dx < g.focus.bestDx) {
			g.focus = {state, action, dx};
		}

		if (mode == MODE_SHIP) {
			setHold(action == JUMP);     // hold = fly up, release = fall
		} else if (action == JUMP) {
			m_player1->pushButton(PlayerButton::Jump);   // cube / ufo tap
			g.releasePending = true;
		}
	}

	void destroyPlayer(PlayerObject* player, GameObject* object) {
		bool on = Mod::get()->getSettingValue<bool>("enabled");
		if (on && player == m_player1 && !m_player1->m_isDead) {
			g.deaths++;
			// Only blame the decisions if we really died close to a hazard.
			if (g.next < g.hazards.size() &&
			    g.hazards[g.next].x - m_player1->getPositionX() < 100.f) {
				applyReward(-1.f);
			} else {
				g.log.clear();
				g.focus = {};
			}
			if (g.deaths % 20 == 0) saveBrain();
		}
		setHold(false);
		PlayLayer::destroyPlayer(player, object);
	}

	void onQuit() {
		setHold(false);
		if (g.timeScaled) {
			CCDirector::get()->getScheduler()->setTimeScale(1.f);
			g.timeScaled = false;
		}
		saveBrain();
		PlayLayer::onQuit();
	}
};
