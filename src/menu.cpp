#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/general.hpp>
#include <functional>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {

// ---------------------------------------------------------------------------
// Tab / row definitions. Keys and ranges match mod.json.
// ---------------------------------------------------------------------------

enum class Kind { Bool, Float, Int, Choice };

struct Row {
	char const* key;
	char const* label;
	Kind kind;
	double min = 0.0;
	double max = 1.0;
	double step = 0.0;                 // 0 = free (no snapping)
	std::vector<std::string> options;  // for Kind::Choice
};

struct Tab {
	char const* name;
	std::vector<Row> rows;
	char const* note = "";
};

std::vector<Tab> const& tabs() {
	static std::vector<Tab> t = {
		{"Main", {
			{"enabled", "Enabled", Kind::Bool},
			{"mode", "Spam Speed Mode", Kind::Choice, 0, 0, 0, {"Match", "Fixed"}},
			{"fixed-cps", "Fixed CPS", Kind::Float, 3.0, 30.0, 0.5},
			{"max-cps", "Max CPS Cap", Kind::Float, 5.0, 40.0, 0.5},
			{"duty-cycle", "Hold Percentage", Kind::Int, 10, 90, 1},
			{"alternate-players", "Alternate Players (Dual)", Kind::Bool},
			{"show-indicator", "Show Indicator", Kind::Bool},
			{"show-touch-controls", "On-Screen Buttons", Kind::Bool},
		}, "Jump input follows the keybinds set in Geometry Dash."},

		{"Detect", {
			{"cps-threshold", "Activation CPS", Kind::Float, 3.0, 30.0, 0.5},
			{"min-clicks", "Min Clicks To Detect", Kind::Int, 3, 15, 1},
			{"window-ms", "Detection Window (ms)", Kind::Int, 300, 3000, 50},
			{"smart-detect", "Smart Detect", Kind::Bool},
			{"consistency", "Smart Detect Tolerance", Kind::Float, 0.05, 1.0, 0.05},
			{"alternate-detect", "Alternate Detection", Kind::Bool},
			{"alternate-tolerance", "Alternation Tolerance", Kind::Float, 0.1, 1.0, 0.05},
			{"hold-release-ms", "Hold Override (ms)", Kind::Int, 100, 1000, 10},
			{"idle-timeout-ms", "Stop When Idle (ms)", Kind::Int, 150, 2000, 50},
		}},

		{"Wave", {
			{"wave-direction", "Wave Spam Direction", Kind::Choice, 0, 0, 0,
				{"Match Me", "Straight", "Up", "Down"}},
			{"wave-steepness", "Up/Down Steepness (%)", Kind::Int, 55, 90, 1},
			{"wave-deadzone", "Straight Dead Zone (%)", Kind::Int, 0, 20, 1},
			{"wave-force-strength", "Force Up/Down Strength (%)", Kind::Int, 60, 100, 1},
			{"exp-lookahead", "Look Ahead", Kind::Bool},
			{"la-strength", "Look Ahead Strength (%)", Kind::Int, 10, 300, 5},
			{"la-smoothing", "Look Ahead Smoothing (%)", Kind::Int, 0, 95, 1},
			{"la-min-slope", "Look Ahead Min Slope (%)", Kind::Int, 0, 60, 1},
			{"la-max-hold", "Look Ahead Max Hold (%)", Kind::Int, 60, 100, 1},
		}, "Force up/down: hold the wave keybinds (PC, or a keyboard on Android) or tap UP / DN (phone)."},

		{"Ship", {
			{"ship-straight", "Ship Straight Flight", Kind::Bool},
			{"ship-correction", "Correction Strength", Kind::Float, 0.2, 3.0, 0.1},
		}, "Raise correction if the ship drifts, lower it if it wobbles."},

		{"Human", {
			{"humanize", "Humanization", Kind::Bool},
			{"humanize-timing", "Timing Variation (%)", Kind::Float, 0.0, 40.0, 1.0},
			{"humanize-drift", "CPS Drift", Kind::Float, 0.0, 3.0, 0.1},
			{"humanize-miss", "Missed Click Chance (%)", Kind::Float, 0.0, 10.0, 0.5},
			{"humanize-ship", "Humanize In Ship", Kind::Bool},
		}},


		{"Exp", {
			{"exp-override", "Use Experimental Settings", Kind::Bool},
			{"exp-lookahead", "Look Ahead (Wave)", Kind::Bool},
			{"exp-lookahead-distance", "Look Ahead Distance", Kind::Float, 60.0, 800.0, 0.0},
			{"exp-cps-threshold", "Activation CPS", Kind::Float, 1.0, 60.0, 0.0},
			{"exp-min-clicks", "Min Clicks To Detect", Kind::Float, 2.0, 40.0, 0.0},
			{"exp-window-ms", "Detection Window (ms)", Kind::Float, 100.0, 6000.0, 0.0},
			{"exp-consistency", "Smart Detect Tolerance", Kind::Float, 0.01, 3.0, 0.0},
			{"exp-alternate-tolerance", "Alternation Tolerance", Kind::Float, 0.02, 3.0, 0.0},
			{"exp-hold-release-ms", "Hold Override (ms)", Kind::Float, 20.0, 3000.0, 0.0},
			{"exp-idle-timeout-ms", "Stop When Idle (ms)", Kind::Float, 50.0, 5000.0, 0.0},
			{"exp-fixed-cps", "Fixed CPS", Kind::Float, 1.0, 120.0, 0.0},
			{"exp-max-cps", "Max CPS Cap", Kind::Float, 2.0, 240.0, 0.0},
			{"exp-duty-cycle", "Hold Percentage", Kind::Float, 1.0, 99.0, 0.0},
			{"exp-wave-steepness", "Wave Steepness (%)", Kind::Float, 50.0, 99.0, 0.0},
			{"exp-wave-deadzone", "Straight Dead Zone (%)", Kind::Float, 0.0, 40.0, 0.0},
			{"exp-ship-correction", "Ship Correction", Kind::Float, 0.05, 10.0, 0.0},
			{"exp-humanize-timing", "Timing Variation (%)", Kind::Float, 0.0, 100.0, 0.0},
			{"exp-humanize-drift", "CPS Drift", Kind::Float, 0.0, 10.0, 0.0},
			{"exp-humanize-miss", "Missed Click Chance (%)", Kind::Float, 0.0, 50.0, 0.0},
			{"exp-release-delay-ms", "Release Delay (ms)", Kind::Float, 0.0, 500.0, 0.0},
			{"exp-press-delay-ms", "Press Delay (ms)", Kind::Float, 0.0, 500.0, 0.0},
		}, "Free sliders. Turn on 'Use Experimental Settings' so they replace the normal ones."},
	};
	return t;
}

// ---------------------------------------------------------------------------
// Popup
// ---------------------------------------------------------------------------

constexpr float POPUP_W = 440.f;
constexpr float POPUP_H = 300.f;

class AssPopup : public Popup {
protected:
	int m_tab = 0;
	std::vector<CCNode*> m_nodes;            // everything that belongs to the current page
	std::vector<CCLabelBMFont*> m_values;    // value labels, indexed by row
	std::vector<Row> m_rows;                 // rows shown on the current page
	int m_page = 0;
	static constexpr int ROWS_PER_PAGE = 8;

	bool init() {
		if (!Popup::init(POPUP_W, POPUP_H)) return false;
		this->setTitle("Alternate Spam Assist");
		addTransferButton("Export", 145.f, menu_selector(AssPopup::onExport));
		addTransferButton("Import", 255.f, menu_selector(AssPopup::onImport));
		this->rebuild();
		return true;
	}

	void addTransferButton(char const* label, float x, SEL_MenuHandler handler) {
		auto sprite = ButtonSprite::create(label, "bigFont.fnt", "GJ_button_01.png", .65f);
		sprite->setScale(.55f);
		auto button = CCMenuItemSpriteExtra::create(sprite, this, handler);
		m_buttonMenu->addChildAtPosition(button, Anchor::BottomLeft, {x, 39.f});
	}

	template<class Callback>
	static void forEachPortableSetting(Callback callback) {
		auto mod = Mod::get();
		for (auto const& key : mod->getSettingKeys()) {
			auto setting = mod->getSetting(key);
			if (auto value = cast::typeinfo_pointer_cast<BoolSettingV3>(setting)) callback(key, value);
			else if (auto value = cast::typeinfo_pointer_cast<IntSettingV3>(setting)) callback(key, value);
			else if (auto value = cast::typeinfo_pointer_cast<FloatSettingV3>(setting)) callback(key, value);
			else if (auto value = cast::typeinfo_pointer_cast<StringSettingV3>(setting)) callback(key, value);
		}
	}

	static void transferNotice(std::string const& message, bool ok) {
		Notification::create(message, ok ? NotificationIcon::Success : NotificationIcon::Error)->show();
	}

	void onExport(CCObject*) {
		auto data = matjson::Value::object();
		data["format"] = "alternate-spam-assist-settings-v1";
		auto values = matjson::Value::object();
		forEachPortableSetting([&](auto const& key, auto const& setting) {
			values[key] = setting->getValue();
		});
		data["settings"] = std::move(values);
		const bool copied = utils::clipboard::write(data.dump());
		transferNotice(copied ? "Settings copied to clipboard." : "Could not write to clipboard.", copied);
	}

	void onImport(CCObject*) {
		auto clipboard = utils::clipboard::read();
		if (clipboard.size() > 65536) return transferNotice("Settings text is too large.", false);
		auto parsed = matjson::parse(clipboard);
		if (!parsed || !parsed.unwrap().isObject()) return transferNotice("Copy an exported settings preset first.", false);
		auto const& data = parsed.unwrap();
		if (!data.contains("format") || data["format"].asString().unwrapOr("") != "alternate-spam-assist-settings-v1" ||
			!data.contains("settings") || !data["settings"].isObject()) {
			return transferNotice("Copy an exported settings preset first.", false);
		}

		auto const& values = data["settings"];
		std::vector<std::function<void()>> changes;
		std::string invalid;
		forEachPortableSetting([&](auto const& key, auto const& setting) {
			if (!invalid.empty() || !values.contains(key)) return;
			using Value = typename std::decay_t<decltype(*setting)>::ValueType;
			auto value = values[key].template as<Value>();
			if (!value || !setting->isValid(value.unwrap())) {
				invalid = key;
				return;
			}
			changes.emplace_back([setting, value = std::move(value).unwrap()] { setting->setValue(value); });
		});
		if (!invalid.empty()) return transferNotice("Invalid setting: " + invalid, false);
		if (changes.empty()) return transferNotice("No compatible settings found.", false);
		for (auto const& apply : changes) apply();
		const bool saved = Mod::get()->saveData().isOk();
		rebuild();
		transferNotice(saved ? "Settings imported." : "Settings applied, but could not save.", saved);
	}

	static std::string formatValue(Row const& r, double v) {
		char buf[32];
		if (r.kind == Kind::Int || (r.step >= 1.0)) {
			std::snprintf(buf, sizeof(buf), "%.0f", v);
		} else if (r.step > 0.0) {
			std::snprintf(buf, sizeof(buf), "%.1f", v);
		} else {
			std::snprintf(buf, sizeof(buf), "%.2f", v);
		}
		return buf;
	}

	double currentNumber(Row const& r) {
		if (r.kind == Kind::Int) return static_cast<double>(Mod::get()->getSettingValue<int64_t>(r.key));
		return Mod::get()->getSettingValue<double>(r.key);
	}

	void track(CCNode* node) {
		m_nodes.push_back(node);
	}

	void rebuild() {
		for (auto n : m_nodes) n->removeFromParent();
		m_nodes.clear();
		m_values.clear();

		auto const& all = tabs();

		// ---- tab buttons -------------------------------------------------
		std::vector<CCMenuItemSpriteExtra*> buttons;
		float totalW = 0.f;
		for (int i = 0; i < static_cast<int>(all.size()); i++) {
			auto spr = ButtonSprite::create(
				all[i].name, "bigFont.fnt",
				i == m_tab ? "GJ_button_01.png" : "GJ_button_04.png", .8f
			);
			spr->setScale(.42f);
			auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(AssPopup::onTab));
			btn->setTag(i);
			buttons.push_back(btn);
			totalW += spr->getScaledContentSize().width;
		}
		float gap = 6.f;
		totalW += gap * (buttons.size() - 1);
		float x = (POPUP_W - totalW) / 2.f;
		for (auto btn : buttons) {
			float bw = btn->getContentSize().width * btn->getScale();
			m_buttonMenu->addChildAtPosition(btn, Anchor::BottomLeft, {x + bw / 2.f, POPUP_H - 52.f});
			x += bw + gap;
			track(btn);
		}

		// ---- rows ---------------------------------------------------------
		auto const& tab = all[m_tab];
		std::vector<Row> visible;
		for (auto const& r : tab.rows) {
#ifndef GEODE_IS_MOBILE
			// On-screen buttons only exist on phones.
			if (std::string(r.key) == "show-touch-controls") continue;
#endif
			visible.push_back(r);
		}

		int pages = std::max(1, (static_cast<int>(visible.size()) + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE);
		m_page = std::clamp(m_page, 0, pages - 1);
		m_rows.clear();
		for (int i = m_page * ROWS_PER_PAGE; i < std::min(static_cast<int>(visible.size()), (m_page + 1) * ROWS_PER_PAGE); i++) {
			m_rows.push_back(visible[i]);
		}
		m_values.assign(m_rows.size(), nullptr);

		float y = POPUP_H - 84.f;
		float spacing = 22.f;
		for (int i = 0; i < static_cast<int>(m_rows.size()); i++) {
			auto const& r = m_rows[i];

			auto label = CCLabelBMFont::create(r.label, "bigFont.fnt");
			label->setScale(.4f);
			label->setAnchorPoint({0.f, .5f});
			m_mainLayer->addChildAtPosition(label, Anchor::BottomLeft, {24.f, y});
			track(label);

			if (r.kind == Kind::Bool) {
				auto toggle = CCMenuItemToggler::createWithStandardSprites(
					this, menu_selector(AssPopup::onToggle), .55f
				);
				toggle->toggle(Mod::get()->getSettingValue<bool>(r.key));
				toggle->setTag(i);
				m_buttonMenu->addChildAtPosition(toggle, Anchor::BottomLeft, {330.f, y});
				track(toggle);
			} else if (r.kind == Kind::Choice) {
				auto cur = Mod::get()->getSettingValue<std::string>(r.key);
				auto spr = ButtonSprite::create(cur.c_str(), "bigFont.fnt", "GJ_button_01.png", .8f);
				spr->setScale(.45f);
				auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(AssPopup::onChoice));
				btn->setTag(i);
				m_buttonMenu->addChildAtPosition(btn, Anchor::BottomLeft, {345.f, y});
				track(btn);
			} else {
				double v = currentNumber(r);
				float norm = static_cast<float>(std::clamp((v - r.min) / (r.max - r.min), 0.0, 1.0));

				auto slider = Slider::create(this, menu_selector(AssPopup::onSlider), .45f);
				slider->setValue(norm);
				slider->getThumb()->setTag(i);
				m_mainLayer->addChildAtPosition(slider, Anchor::BottomLeft, {315.f, y});
				track(slider);

				auto val = CCLabelBMFont::create(formatValue(r, v).c_str(), "bigFont.fnt");
				val->setScale(.35f);
				val->setAnchorPoint({0.f, .5f});
				m_mainLayer->addChildAtPosition(val, Anchor::BottomLeft, {378.f, y});
				m_values[i] = val;
				track(val);
			}

			y -= spacing;
		}

		// ---- note ---------------------------------------------------------
		std::string noteText = tab.note ? tab.note : "";
		bool isExpTab = (m_tab == static_cast<int>(all.size()) - 1);
		if (!isExpTab && Mod::get()->getSettingValue<bool>("exp-override")) {
			noteText = "Experimental override is ON: the Experimental tab replaces these values.";
		}
		if (!noteText.empty()) {
			auto note = CCLabelBMFont::create(noteText.c_str(), "chatFont.fnt");
			note->setScale(.5f);
			note->setOpacity(190);
			m_mainLayer->addChildAtPosition(note, Anchor::Bottom, {0.f, 16.f});
			track(note);
		}

		// ---- page arrows --------------------------------------------------
		if (pages > 1) {
			auto left = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
			left->setScale(.6f);
			auto leftBtn = CCMenuItemSpriteExtra::create(left, this, menu_selector(AssPopup::onPrev));
			m_buttonMenu->addChildAtPosition(leftBtn, Anchor::BottomLeft, {22.f, 16.f});
			track(leftBtn);

			auto right = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
			right->setFlipX(true);
			right->setScale(.6f);
			auto rightBtn = CCMenuItemSpriteExtra::create(right, this, menu_selector(AssPopup::onNext));
			m_buttonMenu->addChildAtPosition(rightBtn, Anchor::BottomLeft, {POPUP_W - 22.f, 16.f});
			track(rightBtn);

			char buf[24];
			std::snprintf(buf, sizeof(buf), "%d / %d", m_page + 1, pages);
			auto pageLabel = CCLabelBMFont::create(buf, "bigFont.fnt");
			pageLabel->setScale(.35f);
			m_mainLayer->addChildAtPosition(pageLabel, Anchor::BottomLeft, {POPUP_W - 58.f, 16.f});
			track(pageLabel);
		}
	}

	void onTab(CCObject* sender) {
		m_tab = sender->getTag();
		m_page = 0;
		this->rebuild();
	}

	void onPrev(CCObject*) {
		m_page--;
		this->rebuild();
	}

	void onNext(CCObject*) {
		m_page++;
		this->rebuild();
	}

	void onToggle(CCObject* sender) {
		auto toggle = static_cast<CCMenuItemToggler*>(sender);
		auto const& r = m_rows[toggle->getTag()];
		// The callback runs before the toggler flips its own state.
		(void)Mod::get()->setSettingValue<bool>(r.key, !toggle->isToggled());
	}

	void onChoice(CCObject* sender) {
		auto const& r = m_rows[sender->getTag()];
		auto cur = Mod::get()->getSettingValue<std::string>(r.key);
		size_t idx = 0;
		for (size_t i = 0; i < r.options.size(); i++) {
			if (r.options[i] == cur) idx = i;
		}
		auto next = r.options[(idx + 1) % r.options.size()];
		(void)Mod::get()->setSettingValue<std::string>(r.key, next);
		this->rebuild();
	}

	void onSlider(CCObject* sender) {
		auto thumb = static_cast<SliderThumb*>(sender);
		int i = thumb->getTag();
		auto const& r = m_rows[i];

		double v = r.min + static_cast<double>(thumb->getValue()) * (r.max - r.min);
		if (r.kind == Kind::Int) v = std::round(v);
		else if (r.step > 0.0) v = std::round(v / r.step) * r.step;
		v = std::clamp(v, r.min, r.max);

		if (r.kind == Kind::Int) {
			(void)Mod::get()->setSettingValue<int64_t>(r.key, static_cast<int64_t>(v));
		} else {
			(void)Mod::get()->setSettingValue<double>(r.key, v);
		}

		if (i < static_cast<int>(m_values.size()) && m_values[i]) {
			m_values[i]->setString(formatValue(r, v).c_str());
		}
	}

public:
	static AssPopup* create() {
		auto ret = new AssPopup();
		if (ret->init()) {
			ret->autorelease();
			return ret;
		}
		delete ret;
		return nullptr;
	}
};

} // namespace

// ---------------------------------------------------------------------------
// Pause screen button
// ---------------------------------------------------------------------------

class $modify(SpamAssistPause, PauseLayer) {
	void customSetup() {
		PauseLayer::customSetup();

		CCNode* icon = nullptr;
		if (auto base = CCSprite::create("ass_button.png"_spr)) {
			// The image is just the green GD-style button; the text is a real
			// bigFont (Pusab) label centered on top of it.
			auto size = base->getContentSize();
			auto label = CCLabelBMFont::create("A.S.S", "bigFont.fnt");
			label->setScale(size.width * .74f / label->getContentSize().width);
			label->setPosition({size.width / 2.f, size.height / 2.f + size.height * .01f});
			base->addChild(label);
			// Size the button to ~40 units wide whatever texture quality is loaded.
#ifdef GEODE_IS_MOBILE
			base->setScale(46.f / size.width);   // slightly bigger for fingers
#else
			base->setScale(40.f / size.width);
#endif
			icon = base;
		} else {
			// Fallback if the image is missing: a plain green GD button.
			icon = ButtonSprite::create("A.S.S", "bigFont.fnt", "GJ_button_01.png", .8f);
		}

		auto btn = CCMenuItemSpriteExtra::create(icon, this, menu_selector(SpamAssistPause::onAss));
		btn->setID("settings-button"_spr);

		auto menu = CCMenu::create();
		menu->setID("menu"_spr);
		menu->setPosition({0.f, 0.f});
		btn->setPosition({36.f, 36.f});
		menu->addChild(btn);

		this->addChild(menu);
	}

	void onAss(CCObject*) {
		if (auto popup = AssPopup::create()) popup->show();
	}
};
