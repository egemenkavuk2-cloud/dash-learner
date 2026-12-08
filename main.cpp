// Dash Learner - a tiny self-learning Geometry Dash bot (Geode mod).
//
// What it does:
//   * Looks at the next spike/hazard ahead of the cube (distance + height difference).
//   * Chooses "jump" or "wait" from a small Q-table (105 states x 2 actions).
//   * Every time it clears a hazard the decisions it made are rewarded,
//     every time it dies next to one they are punished. Over many attempts
//     the table converges on "jump when a spike is about X units away".
//   * The table is relative (distance/height), not per-level, so what it learns
//     on one level carries over to others. It is saved to disk between sessions.
//
// Known limits (v0.1): cube gamemode only, only reacts to hazard objects (spikes,
// saws), ignores blocks/orbs/pads/portals. It is a baseline to build on, not a
// finished level-beater.

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>

using namespace geode::prelude;

namespace {
	constexpr int   DX_BUCKETS = 15;     // 15 buckets x 10 units = 150 units look-ahead
	constexpr float DX_STEP    = 10.f;
	constexpr int   DY_BUCKETS = 7;      // hazard height relative to player: -3..+3 (30 units each)
	constexpr int   N_STATES   = DX_BUCKETS * DY_BUCKETS;
	constexpr float LOOKAHEAD  = DX_BUCKETS * DX_STEP;
	constexpr float ALPHA      = 0.2f;   // learning rate

	enum Action { WAIT = 0, JUMP = 1 };

	struct Hazard   { float x, y; };
	struct Decision { int state; int action; };

	struct Brain {
		std::array<std::array<float, 2>, N_STATES> q{};
		std::vector<Hazard>   hazards;
		std::vector<Decision> log;      // decisions made for the current target hazard
		size_t next = 0;                // index of the next hazard ahead
		int    deaths = 0;
		bool   releasePending = false;
		bool   timeScaled = false;
		std::mt19937 rng{std::random_device{}()};
	} g;

	std::filesystem::path brainPath() {
		return Mod::get()->getSaveDir() / "qtable.bin";
	}

	void initBrain() {
		for (auto& row : g.q) {
			row[WAIT] = 0.1f;  // slight bias towards not jumping
			row[JUMP] = 0.f;
		}
	}

	void saveBrain() {
		std::ofstream f(brainPath(), std::ios::binary | std::ios::trunc);
		if (!f) return;
		f.write(reinterpret_cast<const char*>(&g.deaths), sizeof(g.deaths));
		f.write(reinterpret_cast<const char*>(g.q.data()), sizeof(g.q));
	}

	void loadBrain() {
		initBrain();
		if (Mod::get()->getSettingValue<bool>("reset-brain")) {
			std::error_code ec;
			std::filesystem::remove(brainPath(), ec);
			Mod::get()->setSettingValue<bool>("reset-brain", false);
			return;
		}
		std::ifstream f(brainPath(), std::ios::binary);
		if (!f) return;
		int deaths = 0;
		decltype(g.q) q{};
		f.read(reinterpret_cast<char*>(&deaths), sizeof(deaths));
		f.read(reinterpret_cast<char*>(q.data()), sizeof(q));
		if (f) {
			g.deaths = deaths;
			g.q = q;
		}
	}

	int stateIndex(float dx, float dy) {
		int xb = std::clamp(static_cast<int>(dx / DX_STEP), 0, DX_BUCKETS - 1);
		int yb = std::clamp(static_cast<int>(std::lround(dy / 30.f)), -3, 3) + 3;
		return yb * DX_BUCKETS + xb;
	}

	// Move every logged (state, action) pair towards reward r, then clear the log.
	void applyReward(float r) {
		for (auto const& d : g.log) {
			float& v = g.q[d.state][d.action];
			v += ALPHA * (r - v);
		}
		g.log.clear();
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

	bool isCube(PlayerObject* p) {
		return !(p->m_isShip || p->m_isBird || p->m_isBall || p->m_isDart ||
		         p->m_isRobot || p->m_isSpider || p->m_isSwing);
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

	void setupHasCompleted() {
		PlayLayer::setupHasCompleted();

		g.hazards.clear();
		g.log.clear();
		g.next = 0;
		g.releasePending = false;

		for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
			if (obj && obj->m_objectType == GameObjectType::Hazard) {
				g.hazards.push_back({obj->getPositionX(), obj->getPositionY()});
			}
		}
		std::sort(g.hazards.begin(), g.hazards.end(),
			[](Hazard const& a, Hazard const& b) { return a.x < b.x; });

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
		g.next = 0;
		g.releasePending = false;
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
			return;
		}
		sched->setTimeScale(static_cast<float>(Mod::get()->getSettingValue<double>("train-speed")));
		g.timeScaled = true;

		if (m_fields->hud && (++m_fields->frame % 20 == 0)) {
			m_fields->hud->setString(
				fmt::format("Learner  deaths {}  explore {:.0f}%", g.deaths, epsilon() * 100.f).c_str());
		}

		auto* p = m_player1;
		if (!p || p->m_isDead) return;

		// A jump press lasts exactly one frame.
		if (g.releasePending) {
			this->releaseButton(1, true);
			g.releasePending = false;
		}

		if (!isCube(p)) return;

		float px = p->getPositionX();
		float py = p->getPositionY();

		// Hazards we have passed: whatever we did around them worked, so reward it.
		while (g.next < g.hazards.size() && g.hazards[g.next].x < px - 15.f) {
			applyReward(+1.f);
			g.next++;
		}
		if (g.next >= g.hazards.size()) return;

		auto const& h = g.hazards[g.next];
		float dx = h.x - px;
		if (dx > LOOKAHEAD) return;      // nothing close enough to react to
		if (!p->m_isOnGround) return;    // a cube can only jump from the ground

		int state  = stateIndex(dx, h.y - py);
		int action = chooseAction(state);
		g.log.push_back({state, action});

		if (action == JUMP) {
			this->pushButton(1, true);
			g.releasePending = true;
		}
	}

	void destroyPlayer(PlayerObject* player, GameObject* object) {
		bool on = Mod::get()->getSettingValue<bool>("enabled");
		if (on && player == m_player1 && !m_player1->m_isDead) {
			g.deaths++;
			// Only blame the hazard decisions if we really died close to a hazard.
			if (g.next < g.hazards.size() &&
			    g.hazards[g.next].x - m_player1->getPositionX() < 100.f) {
				applyReward(-1.f);
			} else {
				g.log.clear();
			}
			if (g.deaths % 20 == 0) saveBrain();
		}
		PlayLayer::destroyPlayer(player, object);
	}

	void onQuit() {
		if (g.timeScaled) {
			CCDirector::get()->getScheduler()->setTimeScale(1.f);
			g.timeScaled = false;
		}
		saveBrain();
		PlayLayer::onQuit();
	}
};
