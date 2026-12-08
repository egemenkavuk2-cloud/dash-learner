// Dash Learner v0.2 - a hybrid self-learning Geometry Dash bot (Geode mod).
//
// How it works:
//   * Perception: every level object is classified (hazard, block, jump orb,
//     flip orb, gravity orb, pad) and kept in a list sorted by x.
//   * Every frame the bot looks at the next relevant object ahead and describes
//     the situation as a state:
//         (player mode, object type, gravity, distance bucket, height bucket)
//   * The table stores, per state, the value of "act" versus "wait". That is the
//     timing policy: when exactly should the button be used?
//   * A reflex layer decides WHAT to do for the current mode and object
//     (tap = jump / flip, hold = fly up / dash / speed up).
//   * The bot is rewarded +1 when it clears the object it was dealing with and
//     -1 when it dies next to it. Orbs and pads are only rewarded when used.
//   * States that were never visited fall back to a sensible reflex timing, so the
//     bot plays reasonably from the first run and gets better over time.
//   * The table is relative (distance/height), not per level, so what is learned on
//     one level carries over to others. It is saved to disk between sessions.
//
// Known limits: all 9 player modes are handled, but the reflexes are rough. Blocks,
// orbs, pads, gravity flips and portal transitions are only handled approximately.
// It is a baseline learner, not a finished level-beater.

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
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {
	// ---------------------------------------------------------------- modes
	enum Mode {
		MODE_CUBE = 0,
		MODE_SHIP,
		MODE_UFO,
		MODE_BALL,
		MODE_WAVE,
		MODE_ROBOT,
		MODE_SPIDER,
		MODE_SWING,
		MODE_COUNT
	};

	// --------------------------------------------------------- object types
	enum ObjType {
		OBJ_DANGER = 0,   // spike, saw, animated hazard
		OBJ_BLOCK,        // solid block, slope, breakable
		OBJ_JUMP_ORB,     // yellow / red / dash ring
		OBJ_FLIP_ORB,     // pink (flip) ring
		OBJ_GRAVITY,      // gravity ring / gravity pad
		OBJ_PAD,          // jump pad
		OBJ_OTHER,
		OBJ_TYPE_COUNT
	};

	// ---------------------------------------------------------- table shape
	constexpr int   GRAVITY_STATES  = 2;   // 0 = normal gravity, 1 = upside down
	constexpr int   DX_BUCKETS      = 15;  // 15 buckets x 10 units
	constexpr float DX_STEP         = 10.f;
	constexpr int   DY_BUCKETS      = 7;   // -3..+3 (30 units each)
	constexpr float ALPHA           = 0.25f;
	constexpr int   VISIT_THRESHOLD = 4;   // after this many visits the table decides
	constexpr float LOOKAHEAD       = 260.f;
	constexpr uint32_t TABLE_MAGIC   = 0x444C5232;  // "DLR2"
	constexpr uint32_t TABLE_VERSION = 2;

	constexpr int N_STATES =
		MODE_COUNT * OBJ_TYPE_COUNT * GRAVITY_STATES * DY_BUCKETS * DX_BUCKETS;

	// physical action the reflex layer picks for the current situation
	enum Action { ACT_NONE = 0, ACT_TAP = 1, ACT_HOLD = 2 };

	struct WorldObject {
		ObjType type;
		float   x;
		float   y;
		float   w;
		float   h;
	};

	// one remembered decision: which state, and whether the bot acted in it
	struct Decision {
		int state;
		int acted;   // 0 = waited, 1 = acted
	};

	struct Brain {
		std::vector<float>    q{N_STATES * 2, 0.f};   // [state*2] = wait, [state*2+1] = act
		std::vector<uint32_t> visits{N_STATES, 0};
		std::vector<WorldObject> objects;

		int    deaths = 0;
		size_t nextObject = 0;      // index of the next object ahead
		bool   releasePending = false;  // a one frame tap must be released
		bool   holding = false;         // the jump button is currently held down
		bool   timeScaled = false;

		// credit bookkeeping for the object the bot is currently dealing with
		bool   hasCommit = false;
		int    commitState = 0;
		int    commitActed = 0;
		bool   commitLocked = false;  // discrete modes lock on their first jump
		float  closestDx = 1e9f;

		std::mt19937 rng{std::random_device{}()};
	} g;

	auto brainPath() {
		return Mod::get()->getSaveDir() / "qtable2.bin";
	}

	void initBrain() {
		g.q.assign(N_STATES * 2, 0.f);
		g.visits.assign(N_STATES, 0);
	}

	void saveBrain() {
		std::vector<uint8_t> buf;
		buf.resize(sizeof(uint32_t) * 2 + sizeof(g.deaths) +
			g.q.size() * sizeof(float) + g.visits.size() * sizeof(uint32_t));
		uint8_t* p = buf.data();
		std::memcpy(p, &TABLE_MAGIC, sizeof(TABLE_MAGIC)); p += sizeof(TABLE_MAGIC);
		std::memcpy(p, &TABLE_VERSION, sizeof(TABLE_VERSION)); p += sizeof(TABLE_VERSION);
		std::memcpy(p, &g.deaths, sizeof(g.deaths)); p += sizeof(g.deaths);
		std::memcpy(p, g.q.data(), g.q.size() * sizeof(float)); p += g.q.size() * sizeof(float);
		std::memcpy(p, g.visits.data(), g.visits.size() * sizeof(uint32_t));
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
		const size_t expected = sizeof(uint32_t) * 2 + sizeof(g.deaths) +
			g.q.size() * sizeof(float) + g.visits.size() * sizeof(uint32_t);
		if (buf.size() != expected) return;   // old or broken save files are ignored
		uint8_t const* p = buf.data();
		uint32_t magic = 0, version = 0;
		std::memcpy(&magic, p, sizeof(magic)); p += sizeof(magic);
		std::memcpy(&version, p, sizeof(version)); p += sizeof(version);
		if (magic != TABLE_MAGIC || version != TABLE_VERSION) return;
		std::memcpy(&g.deaths, p, sizeof(g.deaths)); p += sizeof(g.deaths);
		std::memcpy(g.q.data(), p, g.q.size() * sizeof(float)); p += g.q.size() * sizeof(float);
		std::memcpy(g.visits.data(), p, g.visits.size() * sizeof(uint32_t));
	}

	int currentMode(PlayerObject* p) {
		if (p->m_isShip) return MODE_SHIP;
		if (p->m_isBird) return MODE_UFO;
		if (p->m_isBall) return MODE_BALL;
		if (p->m_isDart) return MODE_WAVE;
		if (p->m_isRobot) return MODE_ROBOT;
		if (p->m_isSpider) return MODE_SPIDER;
		if (p->m_isSwing) return MODE_SWING;
		return MODE_CUBE;
	}

	bool isContinuous(int mode) {
		// these modes keep flying while the button is held
		return mode == MODE_SHIP || mode == MODE_UFO || mode == MODE_WAVE;
	}

	char const* modeName(int mode) {
		switch (mode) {
			case MODE_CUBE:   return "cube";
			case MODE_SHIP:   return "ship";
			case MODE_UFO:    return "ufo";
			case MODE_BALL:   return "ball";
			case MODE_WAVE:   return "wave";
			case MODE_ROBOT:  return "robot";
			case MODE_SPIDER: return "spider";
			case MODE_SWING:  return "swing";
			default:          return "idle";
		}
	}

	char const* objName(int type) {
		switch (type) {
			case OBJ_DANGER:   return "danger";
			case OBJ_BLOCK:    return "block";
			case OBJ_JUMP_ORB: return "jump orb";
			case OBJ_FLIP_ORB: return "flip orb";
			case OBJ_GRAVITY:  return "gravity orb";
			case OBJ_PAD:      return "pad";
			default:           return "object";
		}
	}

	ObjType classify(GameObject* obj) {
		switch (obj->m_objectType) {
			case GameObjectType::Hazard:
			case GameObjectType::AnimatedHazard:
				return OBJ_DANGER;
			case GameObjectType::Solid:
			case GameObjectType::Breakable:
			case GameObjectType::Slope:
				return OBJ_BLOCK;
			case GameObjectType::YellowJumpRing:
			case GameObjectType::RedJumpRing:
			case GameObjectType::DashRing:
			case GameObjectType::SpiderOrb:
				return OBJ_JUMP_ORB;
			case GameObjectType::PinkJumpRing:
				return OBJ_FLIP_ORB;
			case GameObjectType::GravityRing:
			case GameObjectType::GravityDashRing:
				return OBJ_GRAVITY;
			case GameObjectType::YellowJumpPad:
			case GameObjectType::PinkJumpPad:
			case GameObjectType::RedJumpPad:
			case GameObjectType::SpiderPad:
				return OBJ_PAD;
			default:
				return OBJ_OTHER;
		}
	}

	int stateIndex(int mode, int objType, bool flipped, float dx, float dy) {
		// continuous modes do not need fine distance buckets
		float step = isContinuous(mode) ? DX_STEP * 3.f : DX_STEP;
		int xb = std::clamp(static_cast<int>(dx / step), 0, DX_BUCKETS - 1);
		int yb = std::clamp(static_cast<int>(std::lround(dy / 30.f)), -3, 3) + 3;
		int gb = flipped ? 1 : 0;
		return (((mode * OBJ_TYPE_COUNT + objType) * GRAVITY_STATES + gb) * DY_BUCKETS + yb)
			* DX_BUCKETS + xb;
	}

	// what the reflex layer does for this mode and object
	Action reflexAction(int mode, int objType) {
		switch (mode) {
			case MODE_CUBE:
			case MODE_BALL:
			case MODE_SPIDER:
				return ACT_TAP;
			case MODE_SHIP:
			case MODE_UFO:
			case MODE_WAVE:
				return ACT_HOLD;
			case MODE_ROBOT:
				// dash through blocks, jump over spikes
				return objType == OBJ_BLOCK ? ACT_HOLD : ACT_TAP;
			case MODE_SWING:
				return objType == OBJ_DANGER || objType == OBJ_BLOCK ? ACT_TAP : ACT_HOLD;
			default:
				return ACT_NONE;
		}
	}

	// fallback timing used until the table knows the state
	bool reflexTiming(int mode, int objType, float dx, float dy) {
		switch (mode) {
			case MODE_CUBE:
				return dx <= 100.f;
			case MODE_BALL:
			case MODE_SPIDER:
				return dx <= 55.f;
			case MODE_SHIP:
			case MODE_UFO:
			case MODE_WAVE:
				// hold to rise, but let go when the obstacle is above us
				return dx <= 110.f && dy > -40.f;
			case MODE_ROBOT:
				return objType == OBJ_BLOCK ? dx <= 70.f : dx <= 100.f;
			case MODE_SWING:
				return dx <= 60.f;
			default:
				return false;
		}
	}

	float explorationRate() {
		float base = static_cast<float>(Mod::get()->getSettingValue<double>("explore"));
		// explore a lot at first, settle down as the bot gets better
		return std::clamp(base + 0.15f * std::exp(-static_cast<float>(g.deaths) / 400.f),
			0.f, 0.6f);
	}

	// move one table entry towards the given reward
	void updateState(int state, int acted, float reward) {
		if (state < 0 || state >= N_STATES) return;
		float& v = g.q[static_cast<size_t>(state) * 2 + acted];
		v += ALPHA * (reward - v);
		g.visits[static_cast<size_t>(state)]++;
	}

	void clearCommit() {
		g.hasCommit = false;
		g.commitLocked = false;
		g.closestDx = 1e9f;
	}

	void commit(int state, int acted, float dx, bool continuous) {
		if (continuous) {
			// the decision made closest to the object is the one that mattered
			if (dx > g.closestDx) return;
			g.closestDx = dx;
			g.commitState = state;
			g.commitActed = acted;
			g.hasCommit = true;
			return;
		}
		if (g.commitLocked) return;   // the first jump is what matters
		if (acted) {
			g.commitState = state;
			g.commitActed = 1;
			g.hasCommit = true;
			g.commitLocked = true;
			return;
		}
		if (!g.hasCommit) {
			g.commitState = state;
			g.commitActed = 0;
			g.hasCommit = true;
		}
	}

	// reward or punish the decision that was made for the object we just cleared
	void scoreCommit(float reward) {
		if (!g.hasCommit) return;
		updateState(g.commitState, g.commitActed, reward);
	}

	bool isOrbLike(int objType) {
		return objType == OBJ_JUMP_ORB || objType == OBJ_FLIP_ORB ||
			objType == OBJ_GRAVITY || objType == OBJ_PAD;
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

		g.objects.clear();
		g.nextObject = 0;
		clearCommit();
		g.releasePending = false;
		g.holding = false;

		for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
			if (!obj) continue;
			ObjType type = classify(obj);
			if (type == OBJ_OTHER) continue;
			auto size = obj->getContentSize();
			g.objects.push_back({type, obj->getPositionX(), obj->getPositionY(),
				size.width, size.height});
		}
		std::sort(g.objects.begin(), g.objects.end(),
			[](WorldObject const& a, WorldObject const& b) { return a.x < b.x; });

		// the level can be set up more than once, so never stack HUD labels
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
		g.nextObject = 0;
		clearCommit();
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
			// the ship must not keep flying after the bot is turned off
			setHold(false);
			return;
		}
		sched->setTimeScale(static_cast<float>(Mod::get()->getSettingValue<double>("train-speed")));
		g.timeScaled = true;

		auto* p = m_player1;
		if (!p || p->m_isDead) return;

		// a tap lasts exactly one frame
		if (g.releasePending) {
			m_player1->releaseButton(PlayerButton::Jump);
			g.releasePending = false;
		}

		int mode = currentMode(p);
		bool continuous = isContinuous(mode);

		// hold states must not leak into another mode
		if (!continuous && g.holding) setHold(false);

		float px = p->getPositionX();
		float py = p->getPositionY();

		// objects we already cleared are behind us
		while (g.nextObject < g.objects.size() && g.objects[g.nextObject].x < px - 20.f) {
			auto const& cleared = g.objects[g.nextObject];
			// clearing a hazard or a block is good, skipping an orb is neutral
			if (!isOrbLike(cleared.type)) scoreCommit(+1.f);
			g.nextObject++;
			clearCommit();
		}

		// find the next object that matters
		size_t target = g.nextObject;
		float dx = 0.f, dy = 0.f;
		ObjType objType = OBJ_OTHER;
		bool found = false;
		while (target < g.objects.size()) {
			auto const& o = g.objects[target];
			float ddx = o.x - px;
			if (ddx > LOOKAHEAD) break;
			float ddy = o.y - py;
			if (ddy < -80.f || ddy > 160.f) { target++; continue; }   // far below or above
			objType = o.type;
			dx = ddx;
			dy = ddy;
			found = true;
			break;
		}

		if (!found) {
			setHold(false);
			return;
		}

		if (m_fields->hud && (++m_fields->frame % 20 == 0)) {
			m_fields->hud->setString(
				fmt::format("Learner  {}  {}  dx {}  deaths {}  explore {:.0f}%",
					modeName(mode), objName(objType), static_cast<int>(dx),
					g.deaths, explorationRate() * 100.f).c_str());
		}

		bool flipped = p->m_isUpsideDown;
		int state = stateIndex(mode, objType, flipped, dx, dy);

		// decide: act now or wait
		bool acted = false;
		std::uniform_real_distribution<float> u(0.f, 1.f);
		if (u(g.rng) < explorationRate()) {
			acted = u(g.rng) < 0.5f;
		} else if (g.visits[static_cast<size_t>(state)] >= VISIT_THRESHOLD) {
			acted = g.q[static_cast<size_t>(state) * 2 + 1] > g.q[static_cast<size_t>(state) * 2];
		} else {
			acted = reflexTiming(mode, objType, dx, dy);
		}

		Action action = reflexAction(mode, objType);
		bool executable = true;
		if (action == ACT_TAP && mode == MODE_CUBE && !p->m_isOnGround) {
			executable = false;   // a cube can only jump from the ground
		}
		if (action == ACT_NONE) executable = false;

		if (acted && executable) {
			if (action == ACT_HOLD) {
				setHold(true);
			} else {
				m_player1->pushButton(PlayerButton::Jump);
				g.releasePending = true;
			}
			commit(state, 1, dx, continuous);
		} else {
			if (action == ACT_HOLD) setHold(false);
			if (!executable) {
				// cannot act right now, do not overwrite the remembered decision
			} else {
				commit(state, 0, dx, continuous);
			}
		}

		// using an orb or a pad right away is worth something
		if (isOrbLike(objType) && acted && executable && dx < 40.f) {
			scoreCommit(+1.f);
			clearCommit();
		}
	}

	void destroyPlayer(PlayerObject* player, GameObject* object) {
		bool on = Mod::get()->getSettingValue<bool>("enabled");
		if (on && player == m_player1 && !m_player1->m_isDead) {
			g.deaths++;
			// only blame the decision if we really died close to the object we chased
			if (g.hasCommit) {
				float dist = 1e9f;
				if (g.nextObject < g.objects.size()) {
					dist = g.objects[g.nextObject].x - m_player1->getPositionX();
				}
				if (dist < 200.f) scoreCommit(-1.f);
			}
			clearCommit();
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
