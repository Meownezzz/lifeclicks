#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace tick_align {

    enum class Mode : int { Off = 0, Record = 1, Assist = 2 };

    constexpr int kDefaultTolerance = 40;
    constexpr int kMaxTolerance = 340;

    struct InputEvent {
        int tick = 0;
        int button = 0;
        bool down = false;
        bool player2 = false;
        bool consumed = false;
    };

    struct PendingEvent {
        int button = 0;
        bool down = false;
        bool player2 = false;
    };

    class State {
    public:
        static State& get() {
            static State instance;
            return instance;
        }

        Mode mode() {
            this->ensureLoaded();
            return m_mode;
        }

        int tolerance() {
            this->ensureLoaded();
            return m_tolerance;
        }

        void setMode(Mode mode) {
            this->ensureLoaded();
            m_mode = mode;
            m_pending.clear();
            m_resync = true;
            if (auto* mod = Mod::get()) {
                mod->setSavedValue<int>("mode", static_cast<int>(mode));
            }
        }

        void setTolerance(int value) {
            this->ensureLoaded();
            m_tolerance = std::clamp(value, 0, kMaxTolerance);
            if (auto* mod = Mod::get()) {
                mod->setSavedValue<int>("tolerance", m_tolerance);
            }
        }

        size_t clickCount() const {
            return static_cast<size_t>(std::count_if(
                m_events.begin(), m_events.end(),
                [](InputEvent const& e) { return e.down; }
            ));
        }

        void clear() {
            m_events.clear();
            m_pending.clear();
        }

        void beginTick(void const* layer, GJGameLevel* level, int tick) {
            if (level != m_levelPtr || layer != m_layer) {
                m_levelPtr = level;
                std::string key;
                if (level) {
                    key = fmt::format("{}:{}", level->m_levelID.value(), std::string(level->m_levelName));
                }
                if (key != m_levelKey) {
                    m_levelKey = std::move(key);
                    m_events.clear();
                    m_pending.clear();
                    m_resync = true;
                }
            }
            if (m_resync || layer != m_layer || tick < m_lastTick) {
                this->rewindTo(tick);
                m_resync = false;
            }
            m_layer = layer;
            m_lastTick = tick;
        }

        void record(int tick, bool down, int button, bool player2) {
            if (!m_events.empty() && m_events.back().tick > tick) {
                std::erase_if(m_events, [tick](InputEvent const& e) { return e.tick > tick; });
            }
            m_events.push_back(InputEvent{tick, button, down, player2, false});
        }

        bool route(int tick, bool down, int button, bool player2) {
            int const tol = std::clamp(m_tolerance, 0, kMaxTolerance);

            auto first = std::lower_bound(
                m_events.begin(), m_events.end(), tick - tol,
                [](InputEvent const& e, int value) { return e.tick < value; }
            );

            InputEvent* best = nullptr;
            int bestDist = INT_MAX;
            for (auto it = first; it != m_events.end() && it->tick <= tick + tol; ++it) {
                if (it->consumed || it->down != down || it->button != button || it->player2 != player2) {
                    continue;
                }
                int const dist = std::abs(it->tick - tick);
                if (dist < bestDist) {
                    bestDist = dist;
                    best = &*it;
                }
            }

            int fireTick = tick;
            if (best) {
                best->consumed = true;
                fireTick = std::max(tick, best->tick);
            }

            fireTick = std::max(fireTick, this->lastPendingTick(button, player2));

            if (fireTick <= tick) return true;

            m_pending.emplace(fireTick, PendingEvent{button, down, player2});
            return false;
        }
