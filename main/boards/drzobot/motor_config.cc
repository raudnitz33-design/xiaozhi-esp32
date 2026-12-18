#include "motor_config.h"

#include <esp_log.h>
#include <cJSON.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "application.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"

#define TAG "MotorDetect"

const char* const MOTOR_KLOUBY[MOTOR_POCET_KLOUBU] = {
    "left_leg", "right_leg", "left_foot", "right_foot", "left_hand", "right_hand", "neck"};

const char* const MOTOR_KLOUBY_CZ[MOTOR_POCET_KLOUBU] = {
    "leva_noha", "prava_noha", "leve_chodidlo", "prave_chodidlo",
    "leva_ruka", "prava_ruka", "hlava"};

std::string MotorNormalizuj(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size();) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) {
            // ASCII: lowercase, spaces become underscores
            unsigned char low = static_cast<unsigned char>(std::tolower(c));
            out += (low == ' ') ? '_' : static_cast<char>(low);
            i++;
            continue;
        }
        // Fold the two-byte UTF-8 Czech letters onto their ASCII base letter.
        char folded = 0;
        if ((c == 0xC3 || c == 0xC4 || c == 0xC5) && i + 1 < raw.size()) {
            unsigned char c2 = static_cast<unsigned char>(raw[i + 1]);
            if (c == 0xC3) {  // á é í ó ú ý (and capitals)
                switch (c2) {
                    case 0x81:
                    case 0xA1:
                        folded = 'a';
                        break;
                    case 0x89:
                    case 0xA9:
                        folded = 'e';
                        break;
                    case 0x8D:
                    case 0xAD:
                        folded = 'i';
                        break;
                    case 0x93:
                    case 0xB3:
                        folded = 'o';
                        break;
                    case 0x9A:
                    case 0xBA:
                        folded = 'u';
                        break;
                    case 0x9D:
                    case 0xBD:
                        folded = 'y';
                        break;
                }
            } else if (c == 0xC4) {  // č ď ě (and capitals)
                switch (c2) {
                    case 0x8C:
                    case 0x8D:
                        folded = 'c';
                        break;
                    case 0x8E:
                    case 0x8F:
                        folded = 'd';
                        break;
                    case 0x9A:
                    case 0x9B:
                        folded = 'e';
                        break;
                }
            } else {  // ň ř š ť ů ž (and capitals)
                switch (c2) {
                    case 0x87:
                    case 0x88:
                        folded = 'n';
                        break;
                    case 0x98:
                    case 0x99:
                        folded = 'r';
                        break;
                    case 0xA0:
                    case 0xA1:
                        folded = 's';
                        break;
                    case 0xA4:
                    case 0xA5:
                        folded = 't';
                        break;
                    case 0xAE:
                    case 0xAF:
                        folded = 'u';
                        break;
                    case 0x9D:
                    case 0x9E:
                        folded = 'z';
                        break;
                }
            }
        }
        if (folded != 0) {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(folded)));
            i += 2;
        } else {
            // Unknown multibyte character: keep it, the lookup below will reject it.
            out += raw[i];
            i++;
        }
    }
    return out;
}

std::string MotorResitKloub(const std::string& raw) {
    // Firmware joint keys are always accepted directly.
    for (int i = 0; i < MOTOR_POCET_KLOUBU; i++) {
        if (raw == MOTOR_KLOUBY[i])
            return MOTOR_KLOUBY[i];
    }
    // Common Czech spellings, all normalized (no diacritics, '_' for spaces).
    struct Alias {
        const char* alias;
        const char* kloub;
    };
    static const Alias ALIASY[] = {
        {"leva_noha", "left_leg"},
        {"leva_nohu", "left_leg"},
        {"prava_noha", "right_leg"},
        {"prava_nohu", "right_leg"},
        {"leve_chodidlo", "left_foot"},
        {"leva_chodidlo", "left_foot"},
        {"prave_chodidlo", "right_foot"},
        {"prava_chodidlo", "right_foot"},
        {"leva_ruka", "left_hand"},
        {"levi_ruka", "left_hand"},
        {"prava_ruka", "right_hand"},
        {"pravi_ruka", "right_hand"},
        {"hlava", "neck"},
        {"krk", "neck"},
        {"nic", "nic"},
        {"nic_se_nehnulo", "nic"},
        {"nic_se_nehybalo", "nic"},
        {"zadny_motor", "nic"},
    };
    std::string norm = MotorNormalizuj(raw);
    for (const auto& alias : ALIASY) {
        if (norm == alias.alias)
            return alias.kloub;
    }
    return "";
}

// ---------- Detection state machine ----------

std::string MotorDetection::Prompt(int connector) const {
    return "Motor " + std::to_string(connector) + " se hýbe. Co to bylo?";
}

std::string MotorDetection::MoznostiText() const {
    std::string text;
    for (int i = 0; i < MOTOR_POCET_KLOUBU; i++) {
        text += std::string(i ? ", " : "") + MOTOR_KLOUBY_CZ[i];
    }
    return text + ", nic";
}

std::string MotorDetection::KrokJson() const {
    // {"pocet":6,"krok":0,"celkem":6,"connector":0,"prompt":"...","moznosti":[...]}
    std::string json =
        "{\"pocet\":" + std::to_string(celkem_) + ",\"krok\":" + std::to_string(krok_) +
        ",\"celkem\":" + std::to_string(celkem_) + ",\"connector\":" + std::to_string(krok_) +
        ",\"prompt\":\"" + Prompt(krok_) + "\",\"moznosti\":[";
    for (int i = 0; i < MOTOR_POCET_KLOUBU; i++) {
        json += std::string(i ? "," : "") + "\"" + MOTOR_KLOUBY_CZ[i] + "\"";
    }
    json += ",\"nic\"]}";
    return json;
}

std::string MotorDetection::ZapojeniJson() const {
    std::string json;
    bool nejaky = false;
    for (int c = 0; c < MOTOR_POCET_KONEKTORU; c++) {
        if (odpovedi_[c].empty())
            continue;
        nejaky = true;
        json += std::string(json.empty() ? "{" : ",") + "\"" + std::to_string(c) + "\":\"" +
                odpovedi_[c] + "\"";
    }
    return nejaky ? json + "}" : "{}";
}

std::string MotorDetection::Start(int celkem) {
    if (celkem < 1 || celkem > MOTOR_POCET_KONEKTORU) {
        return "Error: invalid connector count.";
    }
    celkem_ = celkem;
    krok_ = 0;
    hotovo_ = false;
    for (auto& odpoved : odpovedi_) {
        odpoved.clear();
    }
    aktivni_ = true;
    hybat_ = 0;
    ESP_LOGI(TAG, "Detection started, testing %d connectors", celkem_);
    return KrokJson();
}

std::string MotorDetection::Dalsi(int connector, const std::string& answer) {
    hybat_ = -1;  // cleared each call; the caller only wiggles when told to
    if (!aktivni_ && !hotovo_) {
        return "Error: no detection running, call motor_detect_start first.";
    }
    if (hotovo_) {
        return "Error: detection already finished, call motor_detect_save or start again.";
    }
    // Resolve the answer up front so invalid names fail in every branch.
    std::string canon;
    if (!answer.empty()) {
        canon = MotorResitKloub(answer);
        if (canon.empty()) {
            return "Error: unknown answer '" + answer + "'. Allowed: " + MoznostiText() + ".";
        }
    }
    if (connector <= krok_) {
        // Re-ask (web "Pohnout znovu", also the back-and-retry flow): re-wiggle
        // the requested connector without touching collected answers. The answer
        // field here is a stale or placeholder copy, so it is not stored.
        hybat_ = connector;
        return KrokJson();
    }
    if (connector != krok_ + 1) {
        return "Error: expected the answer for connector " + std::to_string(krok_) +
               " or a re-ask of an earlier connector.";
    }
    if (canon.empty()) {
        return "Error: no answer provided for connector " + std::to_string(krok_) + ".";
    }
    odpovedi_[krok_] = canon;
    ESP_LOGI(TAG, "Connector %d = %s", krok_, canon.c_str());
    krok_++;
    if (krok_ >= celkem_) {
        aktivni_ = false;
        hotovo_ = true;
        // {"hotovo":true,"zapojeni":{"0":"hlava",...},"prompt":"Všechny motory otestovány. Uložit a
        // restartovat?"}
        return "{\"hotovo\":true,\"zapojeni\":" + ZapojeniJson() +
               ",\"prompt\":\"Všechny motory otestovány. Uložit a restartovat?\"}";
    }
    hybat_ = krok_;
    return KrokJson();
}

// Resolves a joint key or Czech alias (e.g. "left_leg", "hlava") to the
// MOTOR_KLOUBY index, or -1 for unknown joints. "nic" is not a joint.
static int MotorIndexKloub(const std::string& raw) {
    std::string canon = MotorResitKloub(raw);
    for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
        if (canon == MOTOR_KLOUBY[j])
            return j;
    }
    return -1;
}

std::string MotorDetection::Ulozit(const std::string& zapojeni_json,
                                   const std::string& assignments_json, int pocet_param,
                                   int max_povoleno) {
    int konektor_na_kloub[MOTOR_POCET_KLOUBU];
    for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
        konektor_na_kloub[j] = -1;
    }
    std::string chyby;

    if (!assignments_json.empty()) {
        // Web wizard payload: {"left_leg":0,"right_leg":-1,...} (joint -> connector).
        cJSON* koren = cJSON_Parse(assignments_json.c_str());
        if (koren == nullptr || !cJSON_IsObject(koren)) {
            if (koren != nullptr)
                cJSON_Delete(koren);
            return "Error: assignments must be a JSON object like "
                   "{\"left_leg\":0,\"right_leg\":-1}.";
        }
        cJSON* pol = nullptr;
        cJSON_ArrayForEach(pol, koren) {
            std::string key = pol->string != nullptr ? pol->string : "";
            int kloub = MotorIndexKloub(key);
            if (kloub < 0) {
                chyby += "unknown joint '" + key + "'; ";
                continue;
            }
            int konektor;
            if (cJSON_IsNumber(pol)) {
                konektor = pol->valueint;
            } else if (cJSON_IsString(pol) && pol->valuestring != nullptr &&
                       *pol->valuestring != '\0') {
                char* konec = nullptr;
                long cislo = strtol(pol->valuestring, &konec, 10);
                if (konec == pol->valuestring || *konec != '\0') {
                    chyby += std::string(MOTOR_KLOUBY[kloub]) + " must be a connector number; ";
                    continue;
                }
                konektor = static_cast<int>(cislo);
            } else {
                chyby += std::string(MOTOR_KLOUBY[kloub]) + " must be a connector number; ";
                continue;
            }
            if (konektor < -1 || konektor >= MOTOR_POCET_KONEKTORU) {
                chyby += std::string(MOTOR_KLOUBY[kloub]) + " connector must be -1 to " +
                         std::to_string(MOTOR_POCET_KONEKTORU - 1) + "; ";
                continue;
            }
            konektor_na_kloub[kloub] = konektor;
        }
        cJSON_Delete(koren);
    } else {
        // {connector -> joint name} payload (explicit argument, otherwise the
        // answers collected during the run).
        std::string zdroj = zapojeni_json.empty() ? ZapojeniJson() : zapojeni_json;
        if (zdroj.empty() || zdroj == "{}") {
            return "Error: no wiring provided, finish motor_detect_next first or pass "
                   "assignments.";
        }
        cJSON* koren = cJSON_Parse(zdroj.c_str());
        if (koren == nullptr || !cJSON_IsObject(koren)) {
            if (koren != nullptr)
                cJSON_Delete(koren);
            return "Error: zapojeni must be a JSON object like {\"0\":\"hlava\",\"1\":\"nic\"}.";
        }
        // Connectors covered by the current run (0..celkem_-1); anything beyond the
        // board's own range cannot hold a servo, so it counts as "nic".
        int rozsah = celkem_ > 0 ? celkem_ : MOTOR_POCET_KONEKTORU;
        for (int c = 0; c < rozsah; c++) {
            std::string klic = std::to_string(c);
            cJSON* pol = cJSON_GetObjectItem(koren, klic.c_str());
            if (pol == nullptr) {
                chyby += "missing answer for connector " + klic + "; ";
                continue;
            }
            if (!cJSON_IsString(pol) || pol->valuestring == nullptr) {
                chyby += "answer for connector " + klic + " must be a string; ";
                continue;
            }
            std::string canon = MotorResitKloub(pol->valuestring);
            if (canon.empty()) {
                chyby += "unknown answer '" + std::string(pol->valuestring) + "' for connector " +
                         klic + "; ";
                continue;
            }
            if (canon == "nic")
                continue;
            int kloub = MotorIndexKloub(canon);
            if (konektor_na_kloub[kloub] >= 0) {
                chyby += "connectors " + std::to_string(konektor_na_kloub[kloub]) + " and " +
                         klic + " both drive " + canon + "; ";
            } else {
                konektor_na_kloub[kloub] = c;
            }
        }
        cJSON_Delete(koren);
    }

    // One connector must not drive two joints.
    if (chyby.empty()) {
        for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
            int c = konektor_na_kloub[j];
            if (c < 0)
                continue;
            for (int k = 0; k < j; k++) {
                if (konektor_na_kloub[k] == c) {
                    chyby += "connector " + std::to_string(c) + " cannot drive both " +
                             MOTOR_KLOUBY[k] + " and " + MOTOR_KLOUBY[j] + "; ";
                    break;
                }
            }
        }
    }
    if (!chyby.empty()) {
        return "Error: " + chyby + "Allowed answers: " + MoznostiText() + ".";
    }

    // Motors in use = highest assigned connector + 1, unless the caller declared
    // a count (0 = no motors at all).
    int pocet = 0;
    for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
        pocet = std::max(pocet, konektor_na_kloub[j] + 1);
    }
    if (pocet_param >= 0) {
        pocet = pocet_param;
    }
    if (pocet > max_povoleno) {
        return "Error: board has only " + std::to_string(max_povoleno) + " connectors.";
    }
    for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
        if (konektor_na_kloub[j] >= pocet) {
            return "Error: " + std::string(MOTOR_KLOUBY[j]) + " uses connector " +
                   std::to_string(konektor_na_kloub[j]) + ", beyond the " + std::to_string(pocet) +
                   " motors declared.";
        }
    }

    {
        Settings settings("drzobot_servo", true);
        settings.SetInt("verze", 2);
        settings.SetInt("pocet", pocet);
        for (int j = 0; j < MOTOR_POCET_KLOUBU; j++) {
            settings.SetInt(MOTOR_KLOUBY[j], konektor_na_kloub[j]);
        }
    }
    ESP_LOGI(TAG, "Detected wiring saved (%d connectors in use), restarting", pocet);
    // Servos can only be re-mapped at startup – restart shortly, after the reply
    // goes out (same pattern as self.drzobot.set_servo_map).
    xTaskCreate(
        [](void*) {
            vTaskDelay(pdMS_TO_TICKS(800));
            auto& app = Application::GetInstance();
            app.Schedule([&app]() { app.Reboot(); });
            vTaskDelete(nullptr);
        },
        "restart_zapojeni", 3072, nullptr, 5, nullptr);
    if (pocet == 0) {
        return "Zapojení uloženo (žádné motory), robot se restartuje.";
    }
    return "Zapojení uloženo (" + std::to_string(pocet) + " motorů), robot se restartuje.";
}
