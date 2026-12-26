#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <fstream>
#include <random>
#include <algorithm>

using namespace geode::prelude;

constexpr int TPS = 240;
// A genome is the sorted list of ticks where the jump button flips.
using Genome = std::vector<int>;

static std::mt19937 rng{std::random_device{}()};
static int randInt(int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); }

struct Trainer {
    bool active = false, runOver = false, held = false;
    int generation = 1, agent = 0, tick = 0, population = 20, limit = 60 * TPS;
    size_t next = 0;
    float runPercent = 0;
    Genome current, best, genBest;
    float bestPercent = 0, genPercent = -1;
    int bestTick = 0, genTick = 0;
    // Compare mode: 0 = off, 1 = old generation, 2 = newest generation
    int replay = 0, oldGen = 0, newGen = 0;
    Genome newRun;
    float oldPercent = 0;

    // Keep the parent up to a point before it died, then try new inputs.
    Genome mutate() {
        int window = randInt(0, 9) == 0 ? TPS * 10 : TPS * 2;
        int cut = std::max(0, bestTick - randInt(10, window));
        Genome g;
        for (int t : best) if (t < cut) g.push_back(t);
        for (int t = cut + randInt(1, 100); t < limit; t += randInt(5, 100)) g.push_back(t);
        return g;
    }
};

static std::filesystem::path savePath(GJGameLevel* level) {
    std::string name = std::to_string(level->m_levelID.value());
    if (name == "0") {
        name = "local_";
        for (char c : std::string(level->m_levelName))
            if (std::isalnum((unsigned char)c)) name += c;
    }
    return std::filesystem::path((Mod::get()->getSaveDir() / (name + ".txt")).native());
}

static void save(Trainer const& t, GJGameLevel* level) {
    auto path = savePath(level);
    auto temp = path; temp += ".tmp";
    {
        std::ofstream out(temp);
        out << t.generation << ' ' << t.bestPercent << ' ' << t.bestTick << ' ' << t.best.size() << '\n';
        for (int x : t.best) out << x << ' ';
        if (!out) return;
    }
    std::error_code ec; // replace only after a complete write
    std::filesystem::rename(temp, path, ec);
    if (ec) log::warn("Save failed: {}", ec.message());
}

static bool load(Trainer& t, GJGameLevel* level) {
    std::ifstream in(savePath(level));
    size_t n = 0;
    if (!(in >> t.generation >> t.bestPercent >> t.bestTick >> n) || n > 1000000) return false;
    t.best.resize(n);
    for (int& x : t.best) if (!(in >> x)) return false;
    return true;
}

static std::filesystem::path historyPath(GJGameLevel* level) {
    auto path = savePath(level); path += ".history";
    return path;
}

static void addHistory(GJGameLevel* level, int gen, float percent, Genome const& g) {
    std::ofstream out(historyPath(level), std::ios::app);
    out << gen << ' ' << percent << ' ' << g.size();
    for (int x : g) out << ' ' << x;
    out << '\n';
}

class $modify(TrainerPlayLayer, PlayLayer) {
    struct Fields {
        Trainer t;
        CCLabelBMFont* label = nullptr;
    };

    void startAgent() {
        auto& t = m_fields->t;
        if (t.best.empty()) { Genome none; t.best = none; t.current = t.mutate(); }
        else t.current = t.agent == 0 ? t.best : t.mutate(); // agent 0 replays the champion
        this->resetLevel();
        if (m_fields->label) m_fields->label->setString(fmt::format(
            "Gen {}  AI {}/{}  Best {:.2f}%", t.generation, t.agent + 1, t.population, t.bestPercent).c_str());
    }

    void startTraining(bool resume) {
        if (m_isPracticeMode || m_level->isPlatformer()) {
            FLAlertLayer::create("AI Trainer", "Use a classic level with practice mode off.", "OK")->show();
            return;
        }
        Trainer t;
        if (resume && !load(t, m_level)) {
            FLAlertLayer::create("AI Trainer", "No valid save for this level.", "OK")->show();
            return;
        }
        if (!resume) { // back up the old save before starting over
            std::error_code ec;
            auto old = savePath(m_level), bak = old; bak += ".bak";
            std::filesystem::rename(old, bak, ec);
            auto history = historyPath(m_level), historyBak = history; historyBak += ".bak";
            std::filesystem::rename(history, historyBak, ec);
        }
        t.population = Mod::get()->getSettingValue<int64_t>("population");
        t.limit = Mod::get()->getSettingValue<int64_t>("time-limit") * TPS;
        t.active = true;
        m_fields->t = t;
        m_isTestMode = true; // so bot runs don't count as your progress
        if (!m_fields->label) {
            auto label = CCLabelBMFont::create("", "bigFont.fnt");
            label->setScale(0.35f);
            label->setAnchorPoint({0, 1});
            label->setPosition({5, CCDirector::get()->getWinSize().height - 5});
            this->addChild(label, 1000);
            m_fields->label = label;
        }
        this->startAgent();
    }

    void showLabel(std::string const& text) {
        if (!m_fields->label) {
            auto label = CCLabelBMFont::create("", "bigFont.fnt");
            label->setScale(0.35f);
            label->setAnchorPoint({0, 1});
            label->setPosition({5, CCDirector::get()->getWinSize().height - 5});
            this->addChild(label, 1000);
            m_fields->label = label;
        }
        m_fields->label->setString(text.c_str());
    }

    void startCompare() {
        std::ifstream in(historyPath(m_level));
        int wanted = Mod::get()->getSettingValue<int64_t>("compare-gen");
        int gen = 0; float percent = 0; size_t n = 0;
        Trainer t;
        Genome old;
        while (in >> gen >> percent >> n && n <= 1000000) {
            Genome g(n);
            for (int& x : g) in >> x;
            if (!in) break;
            if (gen == wanted) { t.oldGen = gen; old = g; }
            t.newGen = gen; t.newRun = g;
        }
        if (!t.oldGen) {
            FLAlertLayer::create("AI Trainer", "That generation isn't in this level's history.", "OK")->show();
            return;
        }
        t.active = true;
        t.replay = 1;
        t.current = old;
        t.limit = Mod::get()->getSettingValue<int64_t>("time-limit") * TPS;
        m_fields->t = t;
        m_isTestMode = true;
        this->showLabel(fmt::format("OLD: gen {}", t.oldGen));
        this->resetLevel();
    }

    void finishRun() {
        auto& t = m_fields->t;
        float p = t.runPercent;
        if (t.replay == 1) {
            t.oldPercent = p;
            t.replay = 2;
            t.current = t.newRun;
            this->showLabel(fmt::format("NEW: gen {}  (gen {} got {:.2f}%)", t.newGen, t.oldGen, p));
            this->resetLevel();
            return;
        }
        if (t.replay == 2) {
            t.active = false;
            this->showLabel(fmt::format("Gen {}: {:.2f}%   Gen {}: {:.2f}%", t.oldGen, t.oldPercent, t.newGen, p));
            return;
        }
        if (p > t.genPercent) { t.genPercent = p; t.genTick = t.tick; t.genBest = t.current; }
        if (++t.agent >= t.population) {
            if (t.genPercent >= t.bestPercent) {
                t.best = t.genBest; t.bestPercent = t.genPercent; t.bestTick = t.genTick;
            }
            float lastPercent = t.genPercent;
            t.generation++;
            t.agent = 0;
            t.genPercent = -1;
            save(t, m_level);
            addHistory(m_level, t.generation - 1, lastPercent, t.genBest);
        }
        this->startAgent();
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto& t = m_fields->t;
        t.tick = 0; t.next = 0; t.held = false; t.runOver = false;
        if (t.active) this->handleButton(false, 1, true);
    }

    void delayedResetLevel() {
        if (!m_fields->t.active) PlayLayer::delayedResetLevel();
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);
        auto& t = m_fields->t;
        if (t.active && !t.runOver && player->m_isDead) {
            t.runPercent = this->getCurrentPercent();
            t.runOver = true;
        }
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (m_fields->t.active && m_fields->t.runOver) this->finishRun();
    }

    void levelComplete() {
        auto& t = m_fields->t;
        if (!t.active) return PlayLayer::levelComplete();
        if (t.replay) { t.runPercent = 100; t.runOver = true; return; }
        addHistory(m_level, t.generation, 100, t.current);
        t.best = t.current; t.bestPercent = 100; t.bestTick = t.tick;
        save(t, m_level);
        t.active = false;
        if (m_fields->label) m_fields->label->setString("BEATEN! Winner saved");
        PlayLayer::levelComplete(); // m_isTestMode is still on
    }
};

class $modify(GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto pl = PlayLayer::get();
        if (!isHalfTick && pl && static_cast<GJBaseGameLayer*>(pl) == this) {
            auto& t = static_cast<TrainerPlayLayer*>(pl)->m_fields->t;
            if (t.active && !t.runOver) {
                while (t.next < t.current.size() && t.current[t.next] <= t.tick) {
                    t.held = !t.held;
                    t.next++;
                    this->handleButton(t.held, 1, true);
                }
                if (++t.tick >= t.limit) {
                    t.runPercent = pl->getCurrentPercent();
                    t.runOver = true;
                }
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(TrainerPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto menu = CCMenu::create();
        menu->setPosition({45, CCDirector::get()->getWinSize().height / 2});
        auto add = [&](char const* text, SEL_MenuHandler fn, float y) {
            auto sprite = ButtonSprite::create(text);
            sprite->setScale(0.55f);
            auto button = CCMenuItemSpriteExtra::create(sprite, this, fn);
            button->setPosition({0, y});
            menu->addChild(button);
        };
        add("Compare", menu_selector(TrainerPauseLayer::onCompare), -60);
        add("New AI", menu_selector(TrainerPauseLayer::onNew), 30);
        add("Load AI", menu_selector(TrainerPauseLayer::onLoad), 0);
        add("Stop AI", menu_selector(TrainerPauseLayer::onStop), -30);
        this->addChild(menu, 10);
    }
    void begin(bool resume) {
        auto pl = static_cast<TrainerPlayLayer*>(PlayLayer::get());
        this->onResume(nullptr);
        if (pl) pl->startTraining(resume);
    }
    void onCompare(CCObject*) {
        auto pl = static_cast<TrainerPlayLayer*>(PlayLayer::get());
        this->onResume(nullptr);
        if (pl) pl->startCompare();
    }
    void onNew(CCObject*) { begin(false); }
    void onLoad(CCObject*) { begin(true); }
    void onStop(CCObject*) {
        if (auto pl = static_cast<TrainerPlayLayer*>(PlayLayer::get())) {
            pl->m_fields->t.active = false;
            if (pl->m_fields->label) pl->m_fields->label->setString("AI stopped - exit level to play");
        }
        this->onResume(nullptr);
    }
};
