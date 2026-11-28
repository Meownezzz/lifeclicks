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

        std::vector<PendingEvent> takeDue(int tick) {
            std::vector<PendingEvent> due;
            auto end = m_pending.upper_bound(tick);
            for (auto it = m_pending.begin(); it != end; ++it) {
                due.push_back(it->second);
            }
            m_pending.erase(m_pending.begin(), end);
            return due;
        }

    private:
        void ensureLoaded() {
            if (m_loaded) return;
            m_loaded = true;
            auto* mod = Mod::get();
            if (!mod) return;
            m_mode = static_cast<Mode>(std::clamp(mod->getSavedValue<int>("mode", 0), 0, 2));
            m_tolerance = std::clamp(
                mod->getSavedValue<int>("tolerance", kDefaultTolerance), 0, kMaxTolerance
            );
        }

        void rewindTo(int tick) {
            m_pending.clear();
            if (m_mode == Mode::Record) {
                std::erase_if(m_events, [tick](InputEvent const& e) { return e.tick >= tick; });
            }
            for (auto& e : m_events) {
                e.consumed = e.tick < tick;
            }
        }

        int lastPendingTick(int button, bool player2) const {
            int result = INT_MIN;
            for (auto const& [tick, ev] : m_pending) {
                if (ev.button == button && ev.player2 == player2) {
                    result = std::max(result, tick);
                }
            }
            return result;
        }

        bool m_loaded = false;
        bool m_resync = true;
        Mode m_mode = Mode::Off;
        int m_tolerance = kDefaultTolerance;
        int m_lastTick = -1;
        void const* m_layer = nullptr;
        GJGameLevel* m_levelPtr = nullptr;
        std::string m_levelKey;
        std::vector<InputEvent> m_events;
        std::multimap<int, PendingEvent> m_pending;
    };

    class TickPopup : public geode::Popup {
    protected:
        inline static TickPopup* s_instance = nullptr;

        Slider* m_slider = nullptr;
        CCLabelBMFont* m_tolLabel = nullptr;
        CCLabelBMFont* m_countLabel = nullptr;
        std::array<ButtonSprite*, 3> m_modeSprites{};

        bool init() {
            if (!Popup::init(340.f, 240.f)) return false;
            if (!m_mainLayer || !m_buttonMenu) return false;

            s_instance = this;
            this->setTitle("Tick Hizalama");

            char const* labels[3] = {"Kapali", "Kayit", "Hizala"};
            for (int i = 0; i < 3; ++i) {
                auto* spr = ButtonSprite::create(
                    labels[i], 85, true, "bigFont.fnt", "GJ_button_04.png", 30.f, 0.7f
                );
                if (!spr) continue;
                m_modeSprites[i] = spr;
                auto* btn = CCMenuItemSpriteExtra::create(
                    spr, this, menu_selector(TickPopup::onMode)
                );
                if (!btn) continue;
                btn->setTag(i);
                m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {(i - 1) * 100.f, 60.f});
            }

            m_tolLabel = CCLabelBMFont::create("", "bigFont.fnt");
            if (m_tolLabel) {
                m_tolLabel->setScale(0.5f);
                m_mainLayer->addChildAtPosition(m_tolLabel, Anchor::Center, {0.f, 22.f});
            }

            m_slider = Slider::create(this, menu_selector(TickPopup::onSlider), 0.8f);
            if (m_slider) {
                m_slider->setValue(
                    static_cast<float>(State::get().tolerance()) / static_cast<float>(kMaxTolerance)
                );
                m_mainLayer->addChildAtPosition(m_slider, Anchor::Center, {0.f, 0.f});
            }

            m_countLabel = CCLabelBMFont::create("", "bigFont.fnt");
            if (m_countLabel) {
                m_countLabel->setScale(0.5f);
                m_mainLayer->addChildAtPosition(m_countLabel, Anchor::Center, {0.f, -42.f});
            }

            auto* clearSpr = ButtonSprite::create(
                "Kaydi Temizle", 140, true, "bigFont.fnt", "GJ_button_06.png", 30.f, 0.7f
            );
            if (clearSpr) {
                auto* clearBtn = CCMenuItemSpriteExtra::create(
                    clearSpr, this, menu_selector(TickPopup::onClear)
                );
                if (clearBtn) {
                    m_buttonMenu->addChildAtPosition(clearBtn, Anchor::Center, {0.f, -80.f});
                }
            }

            this->refresh();
            return true;
        }

        void refresh() {
            auto& state = State::get();
            int const mode = static_cast<int>(state.mode());
            for (int i = 0; i < 3; ++i) {
                if (m_modeSprites[i]) {
                    m_modeSprites[i]->updateBGImage(i == mode ? "GJ_button_01.png" : "GJ_button_04.png");
                }
            }
            if (m_tolLabel) {
                m_tolLabel->setString(fmt::format("Tolerans: {} tick", state.tolerance()).c_str());
            }
            if (m_countLabel) {
                m_countLabel->setString(fmt::format("Kayitli tiklama: {}", state.clickCount()).c_str());
            }
        }

        void onMode(CCObject* sender) {
            auto* node = typeinfo_cast<CCNode*>(sender);
            if (!node) return;
            int const tag = std::clamp(node->getTag(), 0, 2);
            State::get().setMode(static_cast<Mode>(tag));
            this->refresh();
        }

        void onSlider(CCObject* sender) {
            auto* thumb = typeinfo_cast<SliderThumb*>(sender);
            if (!thumb) return;
            float const v = std::clamp(thumb->getValue(), 0.f, 1.f);
            State::get().setTolerance(static_cast<int>(std::lround(v * kMaxTolerance)));
            this->refresh();
        }

        void onClear(CCObject*) {
            State::get().clear();
            this->refresh();
        }

    public:
        ~TickPopup() override {
            if (s_instance == this) s_instance = nullptr;
        }

        static TickPopup* create() {
            auto* ret = new TickPopup();
            if (ret->init()) {
                ret->autorelease();
                return ret;
            }
            delete ret;
            return nullptr;
        }

        static void open() {
            if (s_instance) return;
            if (auto* popup = create()) popup->show();
        }
    };

} // namespace tick_align

class $modify(TickGameLayer, GJBaseGameLayer) {
    void processCommands(float dt) {
        auto& state = tick_align::State::get();
        auto const mode = state.mode();
        if (mode != tick_align::Mode::Off) {
            int const tick = this->m_gameState.m_currentProgress;
            state.beginTick(this, this->m_level, tick);

            if (mode == tick_align::Mode::Assist) {
                for (auto const& ev : state.takeDue(tick)) {
                    GJBaseGameLayer::handleButton(ev.down, ev.button, !ev.player2);
                }
            }
        }
        GJBaseGameLayer::processCommands(dt);
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        auto& state = tick_align::State::get();
        auto const mode = state.mode();

        if (mode == tick_align::Mode::Off) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
            return;
        }

        int const tick = this->m_gameState.m_currentProgress;
        bool const player2 = !isPlayer1;

        if (mode == tick_align::Mode::Record) {
            state.record(tick, down, button, player2);
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
            return;
        }

        if (state.route(tick, down, button, player2)) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
    }
};

class $modify(TickPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto* menu = CCMenu::create();
        if (!menu) return;
        menu->setID("tick-align-menu"_spr);
        menu->setPosition({0.f, 0.f});

        auto* spr = ButtonSprite::create("Tick", 60, true, "bigFont.fnt", "GJ_button_01.png", 30.f, 0.7f);
        if (!spr) return;
        auto* btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(TickPauseLayer::onTickAlign));
        if (!btn) return;

        auto const win = CCDirector::get()->getWinSize();
        btn->setPosition({win.width - 50.f, 30.f});
        menu->addChild(btn);
        this->addChild(menu, 10);
    }

    void onTickAlign(CCObject*) {
        tick_align::TickPopup::open();
    }
};
