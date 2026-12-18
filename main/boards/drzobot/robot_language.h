#pragma once

#include <mutex>
#include <string>

/**
 * Runtime conversation language of the robot.
 *
 * The conversation language is configured on the server (web UI, "jazyk
 * rozhovoru") and reaches the robot through the MCP tool
 * `self.drzobot.set_language`, which persists it in NVS under the
 * "drzobot_lang" namespace ("jazyk" key) — the same pattern as other
 * web-configurable robot settings (face, display colors).
 *
 * The idle wake-hint label (e.g. Řekni „Computer!“ / Say “Computer!”) reads this
 * language instead of the build-time locale. When no language is stored, the
 * build-locale string from `assets/lang_config.h` is used.
 */
class RobotLanguage {
   public:
    static RobotLanguage& Instance();

    // Loads the persisted language from NVS. Idempotent; also runs lazily on
    // first access.
    void Load();

    // Current conversation language code (e.g. "cs-CZ", "en-US"), or "" when
    // unset — meaning the build locale applies.
    std::string Get();
    // Text for the idle wake-hint label. Maps the runtime language to its
    // wording; falls back to the build-locale string (Lang::Strings::WAKE_HINT)
    // when no language is set or the language is unknown.
    const char* WakeHint();

    // Sets the conversation language. Accepts codes ("cs-CZ", "en-US") and
    // common names ("čeština", "czech", "angličtina", "english"); input is
    // normalized to a canonical code. Empty input clears the override, so the
    // build locale applies again. save=true persists the value in NVS.
    // Returns true when the stored value changed.
    bool Set(const std::string& lang, bool save);

   private:
    RobotLanguage() = default;

    std::string lang_;          // canonical code ("" = follow build locale)
    mutable std::mutex mutex_;  // guards lang_ (NVS load, MCP tool vs display)
    bool loaded_ = false;
};
