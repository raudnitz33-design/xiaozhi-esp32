#ifndef __DRZOBOT_MOTOR_CONFIG_H__
#define __DRZOBOT_MOTOR_CONFIG_H__

#include <string>

// ===== Motor wiring detection (board connectors -> joints) =====
// The robot cannot sense its own wiring, so a web wizard wiggles one board
// connector after another and asks the user what moved ("Motor 0 se hýbe. Co to
// bylo?"). This module keeps the detection state between MCP tool calls and
// stores the discovered wiring to NVS (namespace "drzobot_servo", format version
// 2), which DrzobotController::NactiPrirazeni() loads on the next boot.

constexpr int MOTOR_POCET_KONEKTORU = 6;  // servo connectors on the board
constexpr int MOTOR_POCET_KLOUBU = 7;     // joints incl. neck (neck shares a connector)

// Firmware joint keys in stable order. Must stay in sync with KLOUBY[] in
// drzobot_controller.cc — both write/read NVS namespace "drzobot_servo".
extern const char* const MOTOR_KLOUBY[MOTOR_POCET_KLOUBU];

// Canonical Czech answer the user can give for each joint (index matches
// MOTOR_KLOUBY), as offered by the wizard.
extern const char* const MOTOR_KLOUBY_CZ[MOTOR_POCET_KLOUBU];

// Lowercases, folds Czech diacritics and joins words with '_',
// so any spelling of an answer arrives in one comparable form
// ("Levá noha" -> "leva_noha").
std::string MotorNormalizuj(const std::string& raw);

// Maps a user answer (Czech name or firmware joint key) to a firmware joint key.
// "nic" (nothing moved) is valid and returned as-is. Returns "" for unknown answers.
std::string MotorResitKloub(const std::string& raw);

class MotorDetection {
public:
    // Begins a new pass over `celkem` connectors (1..MOTOR_POCET_KONEKTORU) and
    // returns the JSON for step 0, or an "Error: ..." string.
    std::string Start(int celkem);

    // Advance the wizard. `connector` is the connector to move NEXT and `answer`
    // is the user's answer about the PREVIOUS step (firmware joint key, Czech
    // name, or "nic"); this matches the web wizard, which also "re-asks" a
    // connector by passing the same index again (the answer is ignored then).
    // When the final answer arrives (connector == celkem + 1), the run is marked
    // done and the JSON carries hotovo=true plus the collected zapojeni.
    std::string Dalsi(int connector, const std::string& answer);

    // Validates and stores the detected wiring to NVS and schedules a robot
    // restart. Two payload shapes are accepted:
    //   assignments_json: {"left_leg":0,"right_leg":-1,...}  (joint -> connector, web)
    //   zapojeni_json:    {"0":"hlava","1":"nic",...}        (connector -> joint, model)
    // An empty payload falls back to the answers collected in the current run.
    // pocet (0..max_povoleno, -1 = derive from the wiring) declares how many
    // connectors are in use. Returns a success message or "Error: ...".
    std::string Ulozit(const std::string& zapojeni_json, const std::string& assignments_json,
                       int pocet, int max_povoleno);

    bool Aktivni() const { return aktivni_; }
    bool Hotovo() const { return hotovo_; }
    int Krok() const { return krok_; }
    int Celkem() const { return celkem_; }
    // Connector to wiggle after the last Start/Dalsi call (-1 = none).
    int Hybat() const { return hybat_; }

    // JSON object of collected answers {"0":"hlava","1":"nic",...}; "{}" when
    // nothing has been collected yet.
    std::string ZapojeniJson() const;

private:
    // JSON of the step the user is currently being asked about.
    std::string KrokJson() const;
    // Czech prompt for one connector: "Motor 0 se hýbe. Co to bylo?"
    std::string Prompt(int connector) const;
    // Comma-separated canonical answers, for error messages.
    std::string MoznostiText() const;

    int celkem_ = 0;                               // number of connectors being tested this run
    int krok_ = 0;                                 // connector the user is currently asked about
    int hybat_ = -1;                               // connector to wiggle next (-1 = none)
    bool aktivni_ = false;                         // a run is in progress
    bool hotovo_ = false;                          // every connector answered, waiting for save
    std::string odpovedi_[MOTOR_POCET_KONEKTORU];  // canonical answer per connector
};

#endif  // __DRZOBOT_MOTOR_CONFIG_H__
