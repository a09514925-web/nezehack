#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <random>

using namespace geode::prelude;

static async::TaskHolder<web::WebResponse> s_request;

static bool noclip() { return Mod::get()->getSavedValue<bool>("noclip", false); }

static void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
    Notification::create(text, icon)->show();
}

static std::vector<int> decoIds() {
    std::vector<int> ids;
    for (auto const& part : string::split(Mod::get()->getSettingValue<std::string>("deco-ids"), ",")) {
        if (auto n = numFromString<int>(string::trim(part))) ids.push_back(n.unwrap());
    }
    return ids;
}

// Solid blocks that the decoration is built around
static std::vector<CCPoint> solids(LevelEditorLayer* editor) {
    std::vector<CCPoint> out;
    for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
        if (obj->m_objectType == GameObjectType::Solid) out.push_back(obj->getPosition());
        if (out.size() >= 150) break;
    }
    return out;
}

// Deco goes to editor layer 99, has no hitbox (key 121)
static std::string object(int id, float x, float y, float scale, float rot) {
    return fmt::format("1,{},2,{},3,{},32,{},6,{},20,99,24,-1,121,1;", id, x, y - 90.f, scale, rot);
}

static void place(LevelEditorLayer* editor, std::string const& data, int count) {
    if (!count) return notify("Nothing to place", NotificationIcon::Warning);
    editor->createObjectsFromString(data, false, false);
    notify(fmt::format("Placed {} objects on layer 99", count), NotificationIcon::Success);
}

// Offline generator, works without an API key
static void randomDeco(LevelEditorLayer* editor) {
    auto ids = decoIds();
    if (ids.empty()) return notify("No deco IDs", NotificationIcon::Error);
    std::mt19937 rng(std::random_device{}());
    std::string data;
    int count = 0;
    for (auto p : solids(editor)) {
        if (rng() % 2) continue;
        float side = rng() % 2 ? 30.f : -30.f;
        data += object(ids[rng() % ids.size()], p.x, p.y + side, 1.f, side > 0 ? 0.f : 180.f);
        ++count;
    }
    place(editor, data, count);
}

static void aiDeco(LevelEditorLayer* editor, std::string const& style) {
    auto key = Mod::get()->getSettingValue<std::string>("api-key");
    auto blocks = solids(editor);
    auto ids = decoIds();
    if (key.empty()) return notify("Set API key in mod settings", NotificationIcon::Error);
    if (blocks.empty() || ids.empty()) return notify("Need blocks and deco IDs", NotificationIcon::Error);

    std::string list;
    for (auto p : blocks) list += fmt::format("[{},{}]", p.x, p.y);

    auto prompt = fmt::format(
        "You decorate a Geometry Dash level. Grid cell is 30 units. Style: {}. "
        "Block centers: {}. Allowed object ids: {}. Add up to 120 decorations next to blocks, "
        "never over the player's path. Reply with ONLY a JSON array of "
        "{{\"id\":int,\"x\":num,\"y\":num,\"scale\":num,\"rot\":num}}.",
        style, list, Mod::get()->getSettingValue<std::string>("deco-ids"));

    auto message = matjson::makeObject({{"role", "user"}, {"content", prompt}});
    auto body = matjson::makeObject({
        {"model", Mod::get()->getSettingValue<std::string>("model")},
        {"messages", std::vector<matjson::Value>{message}}
    });

    auto req = web::WebRequest();
    req.header("Authorization", "Bearer " + key);
    req.bodyJSON(body);
    req.timeout(std::chrono::seconds(90));

    notify("AI is thinking...");
    s_request.spawn(
        req.post(Mod::get()->getSettingValue<std::string>("api-url")),
        [ref = Ref(editor), ids](web::WebResponse res) {
            if (LevelEditorLayer::get() != ref.data()) return;
            auto fail = [] { notify("AI request failed", NotificationIcon::Error); };
            if (!res.ok()) return fail();
            auto json = res.json();
            if (!json) return fail();
            auto root = json.unwrap();
            auto content = root["choices"][0]["message"]["content"].asString();
            if (!content) return fail();
            auto text = content.unwrap();
            auto a = text.find('['), b = text.rfind(']');
            if (a == std::string::npos || b == std::string::npos || b < a) return fail();
            auto parsed = matjson::parse(text.substr(a, b - a + 1));
            if (!parsed) return fail();

            std::string data;
            int count = 0;
            for (auto const& item : parsed.unwrap()) {
                int id = item["id"].asInt().unwrapOr(0);
                if (std::find(ids.begin(), ids.end(), id) == ids.end()) continue;
                auto x = item["x"].asDouble(), y = item["y"].asDouble();
                if (!x || !y) continue;
                float scale = std::clamp<float>(item["scale"].asDouble().unwrapOr(1.0), .2f, 3.f);
                data += object(id, x.unwrap(), y.unwrap(), scale, item["rot"].asDouble().unwrapOr(0));
                if (++count >= 120) break;
            }
            place(ref.data(), data, count);
        });
}

class HackMenu : public geode::Popup {
    TextInput* m_style = nullptr;

    void button(char const* text, float y, std::function<void()> action) {
        auto item = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create(text), [action](auto) { action(); });
        item->setPosition({m_size.width / 2, y});
        m_buttonMenu->addChild(item);
    }

    bool init() {
        if (!Popup::init(300.f, 240.f)) return false;
        this->setTitle("NezeHack");

        auto toggle = CCMenuItemExt::createTogglerWithStandardSprites(.7f, [](CCMenuItemToggler* t) {
            bool on = !t->isToggled();
            Mod::get()->setSavedValue("noclip", on);
            if (on) if (auto play = PlayLayer::get()) play->m_isTestMode = true;
        });
        toggle->toggle(noclip());
        toggle->setPosition({90.f, 185.f});
        m_buttonMenu->addChild(toggle);
        auto label = CCLabelBMFont::create("Noclip (safe)", "bigFont.fnt");
        label->setScale(.5f);
        m_mainLayer->addChildAtPosition(label, Anchor::BottomLeft, {170.f, 185.f});

        if (LevelEditorLayer::get()) {
            m_style = TextInput::create(220.f, "Style: neon, hell, space");
            m_mainLayer->addChildAtPosition(m_style, Anchor::BottomLeft, {150.f, 135.f});
            button("AI Auto Deco", 85.f, [this] {
                std::string style = m_style->getString();
                aiDeco(LevelEditorLayer::get(), style.empty() ? "neon" : style);
            });
            button("Quick Deco", 40.f, [] { randomDeco(LevelEditorLayer::get()); });
        }
        return true;
    }

public:
    static HackMenu* create() {
        auto ret = new HackMenu;
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

static void addOpenButton(CCNode* parent) {
    auto item = CCMenuItemExt::createSpriteExtra(
        ButtonSprite::create("NH"), [](auto) { HackMenu::create()->show(); });
    auto menu = CCMenu::create();
    menu->addChild(item);
    menu->setPosition({40.f, CCDirector::get()->getWinSize().height / 2});
    parent->addChild(menu, 100);
}

class $modify(PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        addOpenButton(this);
    }
};

class $modify(EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        addOpenButton(this);
        return true;
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        if (noclip()) m_isTestMode = true; // no progress is saved
        return true;
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (noclip() && object != m_anticheatSpike) return;
        PlayLayer::destroyPlayer(player, object);
    }
};
