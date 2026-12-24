#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/MusicDownloadManager.hpp>
#include <algorithm>
#include <ctime>
#include <random>
using namespace geode::prelude;

static std::vector<int> s_runs;  // metres, this session
static std::string s_song;       // replacement music path while in a run

static Mod* jfp() { return Loader::get()->getLoadedMod("gdsrwave.jfp"); }
static bool isJFP(GJGameLevel* l) { return l && std::string(l->m_levelName).starts_with("JFP "); }

template <class T> static T load(std::string const& k) { return Mod::get()->getSavedValue<T>(k); }
template <class T> static void save(std::string const& k, T v) { Mod::get()->setSavedValue<T>(k, v); }

static std::vector<int> localSongs() {
    std::vector<int> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dirs::getSaveDir(), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".mp3") continue;
        int id = utils::numFromString<int>(utils::string::pathToString(it->path().stem())).unwrapOr(-1);
        if (id > 0) out.push_back(id);
    }
    return out;
}

static std::string songName(int id) {
    auto info = MusicDownloadManager::sharedState()->getSongInfoObject(id);
    return info ? std::string(info->m_songName) : fmt::format("Song {}", id);
}

static void useSeed(uint32_t seed) {
    // the ramp changes the level, so a chosen seed turns it off
    if (Mod::get()->getSavedValue<bool>("ramp")) {
        Mod::get()->setSavedValue<bool>("ramp", false);
        int base = Mod::get()->getSavedValue<int>("base-height");
        if (base > 0) jfp()->setSavedValue<int>("opt-0-corridor-height", base);
    }
    jfp()->setSavedValue<uint32_t>("opt-0-seed", seed);
    jfp()->setSavedValue<bool>("opt-0-using-set-seed", true);
    Notification::create("Seed set. Restart the run to play it.")->show();
}

static uint32_t dailySeed() {
    std::time_t now = std::time(nullptr);
    auto t = *std::gmtime(&now);
    return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

struct Row {
    std::string text;
    std::function<void(CCLabelBMFont*)> tap = nullptr;
};

// one scrolling list, used for every screen
class ListPopup : public Popup {
    bool init(char const* title, std::vector<Row> const& rows) {
        if (!Popup::init(360.f, 260.f)) return false;
        this->setTitle(title);
        float height = std::max(200.f, rows.size() * 26.f);
        auto scroll = ScrollLayer::create({320.f, 200.f});
        scroll->setPosition({20.f, 20.f});
        scroll->m_contentLayer->setContentSize({320.f, height});
        auto menu = CCMenu::create();
        menu->ignoreAnchorPointForPosition(false);
        menu->setAnchorPoint({0.f, 0.f});
        menu->setContentSize({320.f, height});
        menu->setPosition({0, 0});
        scroll->m_contentLayer->addChild(menu);
        float y = height - 13.f;
        for (auto const& row : rows) {
            auto label = CCLabelBMFont::create(row.text.c_str(), row.tap ? "goldFont.fnt" : "bigFont.fnt");
            label->limitLabelWidth(310.f, row.tap ? 0.6f : 0.4f, 0.1f);
            if (row.tap) {
                auto item = CCMenuItemExt::createSpriteExtra(label, [tap = row.tap, label](auto) { tap(label); });
                item->setPosition({160.f, y});
                menu->addChild(item);
            } else {
                label->setPosition({160.f, y});
                scroll->m_contentLayer->addChild(label);
            }
            y -= 26.f;
        }
        m_mainLayer->addChild(scroll);
        scroll->moveToTop();
        return true;
    }
public:
    static void open(char const* title, std::vector<Row> const& rows) {
        auto ret = new ListPopup;
        if (ret->init(title, rows)) {
            ret->autorelease();
            ret->show();
        } else delete ret;
    }
};

static bool on(char const* k) { return load<bool>(k); }

static Row toggleRow(std::string name, std::string key, std::function<void(bool)> changed = nullptr) {
    auto text = [name](bool v) { return (v ? "[ON] " : "[OFF] ") + name; };
    return {text(load<bool>(key)), [text, key, changed](CCLabelBMFont* label) {
        bool v = !load<bool>(key);
        save(key, v);
        if (changed) changed(v);
        label->setString(text(v).c_str());
    }};
}

static int height() { return jfp()->getSavedValue<int>("opt-0-corridor-height", 60); }
static void setHeight(int h) { jfp()->setSavedValue<int>("opt-0-corridor-height", h); }

// turning the ramp on remembers your height; turning it off puts it back
static void rampChanged(bool v) {
    if (v) save("base-height", height());
    else if (load<int>("base-height") > 0) setHeight(load<int>("base-height"));
}

static int target() { return std::max(50, load<int>("target")); }

static void afterRun(int metres) {
    bool cleared = metres >= target();
    if (on("ramp")) {
        int base = load<int>("base-height");
        int next = cleared ? std::max(std::min(40, base), height() - 5) : std::min(base, height() + 5);
        setHeight(next);
        if (on("popups")) Notification::create(fmt::format("Next corridor height: {}", next))->show();
    }
    if (on("streak")) {
        int n = cleared ? load<int>("streak-count") + 1 : 0;
        auto msg = fmt::format("Streak {}/3 at {}m", n, target());
        if (n >= 3) {
            save("target", target() + 25);
            n = 0;
            msg = fmt::format("Streak done! New target {}m", target());
        }
        save("streak-count", n);
        Notification::create(msg)->show();
    }
}

static std::string shareCard() {
    auto last = load<std::string>("last");
    return last.empty() ? "" : "Juggernaut Freeplay challenge: beat my " + last;
}

static void showStats() {
    int best = load<int>("best"), total = 0;
    for (int m : s_runs) total += m;
    int top = s_runs.empty() ? 1 : std::max(1, *std::max_element(s_runs.begin(), s_runs.end()));
    std::vector<Row> rows = {
        {fmt::format("All-time best: {}m", best)},
        {fmt::format("Runs: {}  Average: {}m", s_runs.size(), s_runs.empty() ? 0 : total / (int)s_runs.size())},
    };
    for (size_t i = s_runs.size(); i > 0 && rows.size() < 102; --i) {
        rows.push_back({fmt::format("#{} {}m {}", i, s_runs[i - 1], std::string(s_runs[i - 1] * 20 / top, '|'))});
    }
    ListPopup::open("Runs", rows);
}

static void showSeeds() {
    auto history = load<std::vector<std::string>>("history");  // "seed code", newest first
    auto favs = load<std::vector<std::string>>("favs");
    std::vector<Row> rows = {{"Back to random seeds", [](auto) {
        jfp()->setSavedValue<bool>("opt-0-using-set-seed", false);
        Notification::create("Random seeds from the next run")->show();
    }}};
    auto add = [&](std::string const& entry, bool fav) {
        auto seed = utils::numFromString<uint32_t>(entry.substr(0, entry.find(' '))).unwrapOr(0);
        rows.push_back({(fav ? "FAVOURITE " : "") + entry});
        rows.push_back({"Play this seed", [seed](auto) { useSeed(seed); }});
        rows.push_back({fav ? "Remove favourite" : "Add favourite", [entry](CCLabelBMFont* label) {
            auto f = load<std::vector<std::string>>("favs");
            bool had = std::erase(f, entry) > 0;
            if (!had) f.push_back(entry);
            save("favs", f);
            label->setString(had ? "Add favourite" : "Remove favourite");
        }});
        rows.push_back({"Copy seed and code", [entry](auto) {
            utils::clipboard::write(entry);
            Notification::create("Copied")->show();
        }});
    };
    for (auto const& e : favs) add(e, true);
    for (auto const& e : history) if (std::ranges::find(favs, e) == favs.end()) add(e, false);
    ListPopup::open("Seeds", rows);
}

static void showSongs() {
    std::vector<Row> rows = {{"Tick the songs to pick from. None = JFP's choice."}};
    auto ticked = load<std::vector<int>>("songs");
    for (int id : localSongs()) {
        auto text = [id](bool on) { return (on ? "[x] " : "[ ] ") + songName(id); };
        rows.push_back({text(std::ranges::find(ticked, id) != ticked.end()), [id, text](CCLabelBMFont* label) {
            auto t = load<std::vector<int>>("songs");
            bool had = std::erase(t, id) > 0;
            if (!had) t.push_back(id);
            save("songs", t);
            label->setString(text(!had).c_str());
        }});
    }
    ListPopup::open("Music", rows);
}

static void showDaily() {
    auto seed = dailySeed();
    auto code = jfp()->getSavedValue<std::string>("global-option-str");
    ListPopup::open("Daily challenge", {
        {fmt::format("Today's seed: {}", seed)},
        {fmt::format("Your best today: {}m", load<int>(fmt::format("daily-{}", seed)))},
        {"Play today's seed", [seed](auto) { useSeed(seed); }},
        {"Friends need the same settings code:"},
        {code.empty() ? "(play a run first)" : code},
        {"Copy settings code", [code](auto) { utils::clipboard::write(code); }},
    });
}

class $modify(PlayLayer) {
    struct Fields { bool saved = false; };

    bool init(GJGameLevel* level, bool replay, bool dontCreate) {
        s_song.clear();
        if (isJFP(level) && load<bool>("music")) {
            auto ticked = load<std::vector<int>>("songs");
            auto have = localSongs();
            std::erase_if(ticked, [&](int id) { return std::ranges::find(have, id) == have.end(); });
            if (!ticked.empty()) {
                static std::mt19937 rng{std::random_device{}()};
                int id = ticked[rng() % ticked.size()];
                s_song = utils::string::pathToString(dirs::getSaveDir() / fmt::format("{}.mp3", id));
                if (load<bool>("popups")) Notification::create("Music: " + songName(id))->show();
            }
        }
        return PlayLayer::init(level, replay, dontCreate);
    }

    void record() {
        if (m_fields->saved || !isJFP(m_level) || !m_player1 || !jfp()) return;
        int start = jfp()->getSavedValue<uint32_t>("opt-0-starting-dist", 345);
        int length = jfp()->getSavedValue<int>("opt-0-length");
        int metres = std::clamp((static_cast<int>(m_player1->getPositionX()) - start) / 30, 0, std::max(0, length));
        if (metres == 0) return;
        m_fields->saved = true;
        auto code = jfp()->getSavedValue<std::string>("global-option-str");
        save("last", fmt::format("{}m\nSeed: {}\nSettings code: {}", metres,
            std::string(m_level->m_levelName).substr(4), code));
        if (on("track")) {
            s_runs.push_back(metres);
            save("best", std::max(load<int>("best"), metres));
        }

        auto seed = std::string(m_level->m_levelName).substr(4);
        auto entry = seed + " " + jfp()->getSavedValue<std::string>("global-option-str");
        auto history = load<std::vector<std::string>>("history");
        std::erase(history, entry);
        if (on("history-on")) history.insert(history.begin(), entry);
        if (history.size() > 30) history.resize(30);
        save("history", history);

        if (on("track") && seed == fmt::to_string(dailySeed())) {
            auto key = "daily-" + seed;
            save(key, std::max(load<int>(key), metres));
        }
        afterRun(metres);
    }

    void levelComplete() {
        this->record();
        PlayLayer::levelComplete();
    }

    void onQuit() {
        this->record();
        s_song.clear();
        PlayLayer::onQuit();
    }
};

class $modify(MusicDownloadManager) {
    gd::string pathForSong(int id) {
        auto original = MusicDownloadManager::pathForSong(id);
        if (!s_song.empty()) return s_song;
        return original;
    }
};

class $modify(PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto play = PlayLayer::get();
        if (!play || !isJFP(play->m_level) || !jfp()) return;
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        auto sprite = ButtonSprite::create("JFP+");
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ListPopup::open("JFP+", {
                {"Runs", [](auto) { showStats(); }},
                {"Seeds", [](auto) { showSeeds(); }},
                {"Music", [](auto) { showSongs(); }},
                {"Daily challenge", [](auto) { showDaily(); }},
                {"Share last run", [](auto) {
                    auto card = shareCard();
                    if (!card.empty()) utils::clipboard::write(card);
                    Notification::create(card.empty() ? "Finish a run first" : "Copied")->show();
                }},
                {"Options", [](auto) {
                    ListPopup::open("Options", {
                        toggleRow("Track runs", "track"),
                        toggleRow("Save seed history", "history-on"),
                        toggleRow("Random music", "music"),
                        toggleRow("Popups", "popups"),
                        toggleRow("Streak mode", "streak", [](bool) { save("streak-count", 0); }),
                        toggleRow("Difficulty ramp", "ramp", rampChanged),
                        {fmt::format("Target: {}m (tap to change)", target()), [](CCLabelBMFont* label) {
                            int t = target() >= 500 ? 50 : target() + 50;
                            save("target", t);
                            save("streak-count", 0);
                            label->setString(fmt::format("Target: {}m (tap to change)", t).c_str());
                        }},
                    });
                }},
            });
        });
        button->setPosition({35.f, 55.f});
        menu->addChild(button);
        this->addChild(menu, 10);
    }
};
