#include "robot_language.h"

#include <cctype>
#include <mutex>

#include <esp_log.h>

#include "assets/lang_config.h"
#include "settings.h"

static const char* const TAG = "RobotLanguage";

namespace {

// NVS location of the persisted conversation language.
constexpr const char* kNvsNamespace = "drzobot_lang";
constexpr const char* kNvsKey = "jazyk";

// Wake-hint wording per conversation language. These mirror the WAKE_HINT
// strings in assets/locales/<lang>/language.json — keep them in sync.
// Both variants are embedded because gen_lang.py only compiles the build
// locale into lang_config.h. That way an en-US firmware build can still show
// the Czech hint (and vice versa), while an unknown language falls back to
// the build-locale string.
struct WakeHintEntry {
    const char* prefix;  // language prefix matched against the stored code
    const char* text;    // wake hint wording for that language
};

constexpr WakeHintEntry kWakeHints[] = {
    {"cs", "Řekni „Computer!“"},  // assets/locales/cs-CZ/language.json
    {"en", "Say “Computer!”"},  // assets/locales/en-US/language.json
};

// Normalizes free-form language input to a canonical code:
//   "cs-CZ", "cs", "česky", "čeština", "czech" -> "cs-CZ"
//   "en-US", "en", "english", "angličtina"     -> "en-US"
// Empty input stays empty (clears the override). Unknown codes are kept
// (lowercased) for reporting; the label falls back to the build locale.
std::string NormalizeLanguage(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (char c : raw) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= 'A' && uc <= 'Z') {
            s.push_back(static_cast<char>(uc - 'A' + 'a'));
        } else if ((uc >= 'a' && uc <= 'z') || uc >= 0x80) {
            s.push_back(c);
        }
        // digits, punctuation and whitespace are skipped
    }
    if (s.empty()) {
        return "";
    }
    // Language codes ("cs-CZ") and czech/english names. "ešt" also matches
    // "Čeština", whose initial 'Č' cannot be ASCII-lowercased.
    const bool czech = s.rfind("cs", 0) == 0 || s.find("czech") != std::string::npos ||
                       s.find("češ") != std::string::npos ||
                       s.find("ešt") != std::string::npos;
    const bool english = s.rfind("en", 0) == 0 || s.find("english") != std::string::npos ||
                         s.find("angl") != std::string::npos;
    if (czech) {
        return "cs-CZ";
    }
    if (english) {
        return "en-US";
    }
    return s;
}

}  // namespace

RobotLanguage& RobotLanguage::Instance() {
    static RobotLanguage instance;
    return instance;
}

void RobotLanguage::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    Settings settings(kNvsNamespace, false);
    lang_ = NormalizeLanguage(settings.GetString(kNvsKey, ""));
    if (!lang_.empty()) {
        ESP_LOGI(TAG, "Conversation language from NVS: %s", lang_.c_str());
    }
    loaded_ = true;
}

std::string RobotLanguage::Get() {
    Load();
    std::lock_guard<std::mutex> lock(mutex_);
    return lang_;
}

const char* RobotLanguage::WakeHint() {
    Load();
    std::string current;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current = lang_;
    }
    if (!current.empty()) {
        for (const auto& entry : kWakeHints) {
            if (current.rfind(entry.prefix, 0) == 0) {
                return entry.text;
            }
        }
    }
    // No runtime language (or unknown code): use the build-locale string.
    return Lang::Strings::WAKE_HINT;
}

bool RobotLanguage::Set(const std::string& lang, bool save) {
    Load();
    const std::string normalized = NormalizeLanguage(lang);
    if (normalized.empty() && !lang.empty()) {
        // Input contained no usable language characters.
        ESP_LOGW(TAG, "Ignoring unparsable language input: %s", lang.c_str());
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (normalized == lang_) {
            return false;
        }
        lang_ = normalized;
    }

    if (save) {
        Settings settings(kNvsNamespace, true);
        if (normalized.empty()) {
            settings.EraseKey(kNvsKey);
        } else {
            settings.SetString(kNvsKey, normalized);
        }
    }
    ESP_LOGI(TAG, "Conversation language set to '%s' (save=%d)", normalized.c_str(), save);
    return true;
}
