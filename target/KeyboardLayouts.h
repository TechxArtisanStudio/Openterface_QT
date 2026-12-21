#ifndef KEYBOARD_LAYOUTS_H
#define KEYBOARD_LAYOUTS_H

#include <QMap>
#include <QList>
#include <QString>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QKeySequence>
#include <QLoggingCategory>

Q_DECLARE_LOGGING_CATEGORY(log_keyboard_layouts)

struct KeyboardInputStep {
    int keyCode;
    int modifiers;
};

struct KeyboardLayoutConfig {
    QString name;
    QMap<int, uint8_t> keyMap;
    QMap<int, int> charMapping;
    QMap<int, QList<KeyboardInputStep>> charSequences;
    QMap<uint32_t, uint8_t> unicodeMap;
    QList<int> needShiftKeys;
    QList<int> needAltGrKeys;
    bool isRightToLeft;
    
    // Constructor with default values
    KeyboardLayoutConfig(
        const QString& layoutName = "",
        bool rtl = false
    ) : name(layoutName), isRightToLeft(rtl) {}

    // Load from JSON file
    static KeyboardLayoutConfig fromJsonFile(const QString& filePath);

    static void initializeKeyNameToQt(QMap<QString, int>& keyNameToQt) {
        keyNameToQt["A"] = Qt::Key_A;
        keyNameToQt["B"] = Qt::Key_B;
        keyNameToQt["C"] = Qt::Key_C;
        keyNameToQt["D"] = Qt::Key_D;
        keyNameToQt["E"] = Qt::Key_E;
        keyNameToQt["F"] = Qt::Key_F;
        keyNameToQt["G"] = Qt::Key_G;
        keyNameToQt["H"] = Qt::Key_H;
        keyNameToQt["I"] = Qt::Key_I;
        keyNameToQt["J"] = Qt::Key_J;
        keyNameToQt["K"] = Qt::Key_K;
        keyNameToQt["L"] = Qt::Key_L;
        keyNameToQt["M"] = Qt::Key_M;
        keyNameToQt["N"] = Qt::Key_N;
        keyNameToQt["O"] = Qt::Key_O;
        keyNameToQt["P"] = Qt::Key_P;
        keyNameToQt["Q"] = Qt::Key_Q;
        keyNameToQt["R"] = Qt::Key_R;
        keyNameToQt["S"] = Qt::Key_S;
        keyNameToQt["T"] = Qt::Key_T;
        keyNameToQt["U"] = Qt::Key_U;
        keyNameToQt["V"] = Qt::Key_V;
        keyNameToQt["W"] = Qt::Key_W;
        keyNameToQt["X"] = Qt::Key_X;
        keyNameToQt["Y"] = Qt::Key_Y;
        keyNameToQt["Z"] = Qt::Key_Z;
        keyNameToQt["0"] = Qt::Key_0;
        keyNameToQt["1"] = Qt::Key_1;
        keyNameToQt["2"] = Qt::Key_2;
        keyNameToQt["3"] = Qt::Key_3;
        keyNameToQt["4"] = Qt::Key_4;
        keyNameToQt["5"] = Qt::Key_5;
        keyNameToQt["6"] = Qt::Key_6;
        keyNameToQt["7"] = Qt::Key_7;
        keyNameToQt["8"] = Qt::Key_8;
        keyNameToQt["9"] = Qt::Key_9;
        keyNameToQt["Space"] = Qt::Key_Space;
        keyNameToQt["Return"] = Qt::Key_Return;
        keyNameToQt["Tab"] = Qt::Key_Tab;
        keyNameToQt["Backspace"] = Qt::Key_Backspace;
        keyNameToQt["Delete"] = Qt::Key_Delete;
        keyNameToQt["Escape"] = Qt::Key_Escape;
        keyNameToQt["Shift"] = Qt::Key_Shift;
        keyNameToQt["Control"] = Qt::Key_Control;
        keyNameToQt["Alt"] = Qt::Key_Alt;
        keyNameToQt["CapsLock"] = Qt::Key_CapsLock;
        keyNameToQt["Minus"] = Qt::Key_Minus;           // -
        keyNameToQt["Equal"] = Qt::Key_Equal;           // =
        keyNameToQt["BracketLeft"] = Qt::Key_BracketLeft;    // [
        keyNameToQt["BracketRight"] = Qt::Key_BracketRight;  // ]
        keyNameToQt["Backslash"] = Qt::Key_Backslash;   //
        keyNameToQt["Semicolon"] = Qt::Key_Semicolon;   // ;
        keyNameToQt["Apostrophe"] = Qt::Key_Apostrophe; // '
        keyNameToQt["QuoteLeft"] = Qt::Key_QuoteLeft;   // `
        keyNameToQt["Comma"] = Qt::Key_Comma;           // ,
        keyNameToQt["Period"] = Qt::Key_Period;         // .
        keyNameToQt["Slash"] = Qt::Key_Slash;           // /
        keyNameToQt["Hash"] = Qt::Key_NumberSign;       // #
        keyNameToQt["Ampersand"] = Qt::Key_Ampersand;   // &
        keyNameToQt["Asterisk"] = Qt::Key_Asterisk;     // *
        keyNameToQt["ParenLeft"] = Qt::Key_ParenLeft;   // (
        keyNameToQt["ParenRight"] = Qt::Key_ParenRight; // )
        keyNameToQt["Exclam"] = Qt::Key_Exclam;         // !
        keyNameToQt["At"] = Qt::Key_At;                 // @
        keyNameToQt["Dollar"] = Qt::Key_Dollar;         // $
        keyNameToQt["Percent"] = Qt::Key_Percent;       // %
        keyNameToQt["AsciiCircum"] = Qt::Key_AsciiCircum; // ^
        keyNameToQt["AsciiTilde"] = Qt::Key_AsciiTilde; // ~
        keyNameToQt["Underscore"] = Qt::Key_Underscore; // _
        keyNameToQt["Plus"] = Qt::Key_Plus;             // +
        keyNameToQt["BraceLeft"] = Qt::Key_BraceLeft;   // {
        keyNameToQt["BraceRight"] = Qt::Key_BraceRight; // }
        keyNameToQt["Bar"] = Qt::Key_Bar;               // |
        keyNameToQt["Colon"] = Qt::Key_Colon;           // :
        keyNameToQt["QuoteDbl"] = Qt::Key_QuoteDbl;     // "
        keyNameToQt["Less"] = Qt::Key_Less;             // <
        keyNameToQt["Greater"] = Qt::Key_Greater;       // >
        keyNameToQt["Question"] = Qt::Key_Question;     // ?
        // UK-specific keys
        keyNameToQt["sterling"] = Qt::Key_sterling;     // £
        keyNameToQt["notsign"] = Qt::Key_notsign;       // ¬
        keyNameToQt["AltGr"] = Qt::Key_AltGr;
        // German-specific keys
        keyNameToQt["Udiaeresis"] = Qt::Key_Udiaeresis; // Ü
        keyNameToQt["Adiaeresis"] = Qt::Key_Adiaeresis; // Ä
        keyNameToQt["Odiaeresis"] = Qt::Key_Odiaeresis; // Ö
        keyNameToQt["ssharp"] = Qt::Key_ssharp;         // ß
        keyNameToQt["Egrave"] = Qt::Key_Egrave;         // È
        keyNameToQt["Eacute"] = Qt::Key_Eacute;         // É
        keyNameToQt["Agrave"] = Qt::Key_Agrave;         // À
        // Function keys
        keyNameToQt["F1"] = Qt::Key_F1;
        keyNameToQt["F2"] = Qt::Key_F2;
        keyNameToQt["F3"] = Qt::Key_F3;
        keyNameToQt["F4"] = Qt::Key_F4;
        keyNameToQt["F5"] = Qt::Key_F5;
        keyNameToQt["F6"] = Qt::Key_F6;
        keyNameToQt["F7"] = Qt::Key_F7;
        keyNameToQt["F8"] = Qt::Key_F8;
        keyNameToQt["F9"] = Qt::Key_F9;
        keyNameToQt["F10"] = Qt::Key_F10;
        keyNameToQt["F11"] = Qt::Key_F11;
        keyNameToQt["F12"] = Qt::Key_F12;
        // Navigation keys
        keyNameToQt["Up"] = Qt::Key_Up;
        keyNameToQt["Down"] = Qt::Key_Down;
        keyNameToQt["Left"] = Qt::Key_Left;
        keyNameToQt["Right"] = Qt::Key_Right;
        keyNameToQt["PageUp"] = Qt::Key_PageUp;
        keyNameToQt["PageDown"] = Qt::Key_PageDown;
        keyNameToQt["Home"] = Qt::Key_Home;
        keyNameToQt["End"] = Qt::Key_End;
        keyNameToQt["Insert"] = Qt::Key_Insert;
        keyNameToQt["Delete"] = Qt::Key_Delete;
        // Japanese-specific keys
        keyNameToQt["Henkan"] = Qt::Key_Henkan;         // 変換
        keyNameToQt["Kana"] = Qt::Key_Kanji;            // かな/カナ
        keyNameToQt["KatakanaHiragana"] = Qt::Key_Katakana; // カタカナ/ひらがな
        keyNameToQt["Muhenkan"] = Qt::Key_Muhenkan;     // 無変換
        keyNameToQt["Yen"] = Qt::Key_yen;               // ¥
        keyNameToQt["ZenkakuHankaku"] = Qt::Key_Zenkaku_Hankaku; // 全角/半角
        keyNameToQt["Kana_Lock"] = Qt::Key_Kana_Lock;           // カナロック
        keyNameToQt["Kana_Shift"] = Qt::Key_Kana_Shift;         // カナシフト
        keyNameToQt["Kanji"] = Qt::Key_Kanji;                   // 漢字
        keyNameToQt["Hiragana"] = Qt::Key_Hiragana;             // ひらがな
        keyNameToQt["Katakana"] = Qt::Key_Katakana;             // カタカナ
        keyNameToQt["Hiragana_Katakana"] = Qt::Key_Hiragana_Katakana; // ひらがな/カタカナ
        keyNameToQt["Zenkaku"] = Qt::Key_Zenkaku;               // 全角
        keyNameToQt["Hankaku"] = Qt::Key_Hankaku;               // 半角
        keyNameToQt["Romaji"] = Qt::Key_Romaji;                 // ローマ字
        keyNameToQt["Touroku"] = Qt::Key_Touroku;               // 登録
        keyNameToQt["Massyo"] = Qt::Key_Massyo;                 // 削除
        keyNameToQt["Mail"] = Qt::Key_LaunchMail;               // メール
        keyNameToQt["Calculator"] = Qt::Key_Calculator;         // 電卓
        // Scandinavian keys
        keyNameToQt["AE"] = Qt::Key_AE;                 // Æ
        keyNameToQt["Aring"] = Qt::Key_Aring;           // Å
        keyNameToQt["Ooblique"] = Qt::Key_Ooblique;     // Ø
        keyNameToQt["section"] = Qt::Key_section;       // §
        keyNameToQt["Section"] = Qt::Key_section;       // §
        keyNameToQt["onehalf"] = Qt::Key_onehalf;       // ½
        // Dead keys (full Qt::Key_Dead_* set, so every XKB dead_* symbol used by
        // European layouts can be expressed in the layout JSON files)
        keyNameToQt["Dead_Grave"] = Qt::Key_Dead_Grave;
        keyNameToQt["Dead_Acute"] = Qt::Key_Dead_Acute;
        keyNameToQt["Dead_Circumflex"] = Qt::Key_Dead_Circumflex;
        keyNameToQt["Dead_Tilde"] = Qt::Key_Dead_Tilde;
        keyNameToQt["Dead_Macron"] = Qt::Key_Dead_Macron;
        keyNameToQt["Dead_Breve"] = Qt::Key_Dead_Breve;
        keyNameToQt["Dead_Abovedot"] = Qt::Key_Dead_Abovedot;
        keyNameToQt["Dead_Diaeresis"] = Qt::Key_Dead_Diaeresis;
        keyNameToQt["Dead_Abovering"] = Qt::Key_Dead_Abovering;
        keyNameToQt["Dead_Doubleacute"] = Qt::Key_Dead_Doubleacute;
        keyNameToQt["Dead_Caron"] = Qt::Key_Dead_Caron;
        keyNameToQt["Dead_Cedilla"] = Qt::Key_Dead_Cedilla;
        keyNameToQt["Dead_Ogonek"] = Qt::Key_Dead_Ogonek;
        keyNameToQt["Dead_Iota"] = Qt::Key_Dead_Iota;
        keyNameToQt["Dead_Voiced_Sound"] = Qt::Key_Dead_Voiced_Sound;
        keyNameToQt["Dead_Semivoiced_Sound"] = Qt::Key_Dead_Semivoiced_Sound;
        keyNameToQt["Dead_Belowdot"] = Qt::Key_Dead_Belowdot;
        keyNameToQt["Dead_Hook"] = Qt::Key_Dead_Hook;
        keyNameToQt["Dead_Horn"] = Qt::Key_Dead_Horn;
        keyNameToQt["Dead_Stroke"] = Qt::Key_Dead_Stroke;
        keyNameToQt["Dead_Abovecomma"] = Qt::Key_Dead_Abovecomma;
        keyNameToQt["Dead_Abovereversedcomma"] = Qt::Key_Dead_Abovereversedcomma;
        keyNameToQt["Dead_Doublegrave"] = Qt::Key_Dead_Doublegrave;
        keyNameToQt["Dead_Belowring"] = Qt::Key_Dead_Belowring;
        keyNameToQt["Dead_Belowmacron"] = Qt::Key_Dead_Belowmacron;
        keyNameToQt["Dead_Belowcircumflex"] = Qt::Key_Dead_Belowcircumflex;
        keyNameToQt["Dead_Belowtilde"] = Qt::Key_Dead_Belowtilde;
        keyNameToQt["Dead_Belowbreve"] = Qt::Key_Dead_Belowbreve;
        keyNameToQt["Dead_Belowdiaeresis"] = Qt::Key_Dead_Belowdiaeresis;
        keyNameToQt["Dead_Invertedbreve"] = Qt::Key_Dead_Invertedbreve;
        keyNameToQt["Dead_Belowcomma"] = Qt::Key_Dead_Belowcomma;
        keyNameToQt["Dead_Currency"] = Qt::Key_Dead_Currency;
        keyNameToQt["Dead_a"] = Qt::Key_Dead_a;
        keyNameToQt["Dead_A"] = Qt::Key_Dead_A;
        keyNameToQt["Dead_e"] = Qt::Key_Dead_e;
        keyNameToQt["Dead_E"] = Qt::Key_Dead_E;
        keyNameToQt["Dead_i"] = Qt::Key_Dead_i;
        keyNameToQt["Dead_I"] = Qt::Key_Dead_I;
        keyNameToQt["Dead_o"] = Qt::Key_Dead_o;
        keyNameToQt["Dead_O"] = Qt::Key_Dead_O;
        keyNameToQt["Dead_u"] = Qt::Key_Dead_u;
        keyNameToQt["Dead_U"] = Qt::Key_Dead_U;
        keyNameToQt["Dead_Small_Schwa"] = Qt::Key_Dead_Small_Schwa;
        keyNameToQt["Dead_Capital_Schwa"] = Qt::Key_Dead_Capital_Schwa;
        keyNameToQt["Dead_Greek"] = Qt::Key_Dead_Greek;
        keyNameToQt["Dead_Lowline"] = Qt::Key_Dead_Lowline;
        keyNameToQt["Dead_Aboveverticalline"] = Qt::Key_Dead_Aboveverticalline;
        keyNameToQt["Dead_Belowverticalline"] = Qt::Key_Dead_Belowverticalline;
        keyNameToQt["Dead_Longsolidusoverlay"] = Qt::Key_Dead_Longsolidusoverlay;
        // Additional special characters
        keyNameToQt["AsciiCircum"] = Qt::Key_AsciiCircum;     // ^
        keyNameToQt["Grave"] = Qt::Key_QuoteLeft;       // `
        keyNameToQt["acute"] = Qt::Key_acute;           // ´
        keyNameToQt["currency"] = Qt::Key_currency;     // ¤
        keyNameToQt["NumberSign"] = Qt::Key_NumberSign; // #
        // altgr keys
        
        keyNameToQt["degree"] = Qt::Key_degree;   // ¨
        keyNameToQt["cent"] = Qt::Key_cent;         // ¢
        keyNameToQt["EuroSign"] = 0x20AC;           // € (no Qt::Key enumerator)
        
	// Spanish keys
	keyNameToQt["Ntilde"] = Qt::Key_Ntilde;         // ñ
	keyNameToQt["Masculine"] = Qt::Key_masculine;    // º
	keyNameToQt["Ccedilla"] = Qt::Key_Ccedilla;     // ç
	keyNameToQt["Exclamdown"] = Qt::Key_exclamdown; // ¡
	keyNameToQt["questiondown"] = Qt::Key_questiondown; // ¿

    }
    
    // Public static member for key name to Qt key mapping (needed by KeyboardLayoutManager)
    static QMap<QString, int> keyNameToQt;
};

class KeyboardLayoutManager {
public:
    static KeyboardLayoutManager& getInstance();
    
    // Load all layouts from config directory
    void loadLayouts(const QString& configDir = "config/keyboards");
    
    // Get a specific layout
    KeyboardLayoutConfig getLayout(const QString& name) const;
    
    // List available layouts
    QStringList getAvailableLayouts() const;
    
    // === Custom Layout Support ===
    
    // Get custom layouts directory path
    static QString getCustomLayoutsDir();
    
    // Create a new custom layout based on an existing layout
    bool createCustomLayout(const QString& baseName, const QString& customName);
    
    // Save a custom layout to file
    bool saveCustomLayout(const KeyboardLayoutConfig& config, const QString& name);
    
    // Merge corrections into a base layout
    KeyboardLayoutConfig mergeCorrections(const KeyboardLayoutConfig& base, 
                                         const QMap<int, uint8_t>& keyMapCorrections,
                                         const QMap<int, int>& charMapCorrections);
    
    // Export layout to JSON string
    QString exportLayoutToJson(const KeyboardLayoutConfig& config) const;
    
    // Import layout from JSON file
    bool importLayoutFromJson(const QString& jsonPath);
    
    // Get list of custom layouts (user-created)
    QStringList getCustomLayouts() const;
    
    // Delete a custom layout
    bool deleteCustomLayout(const QString& name);

private:
    KeyboardLayoutManager() {} // Private constructor for singleton
    QMap<QString, KeyboardLayoutConfig> layouts;
};

#endif // KEYBOARD_LAYOUTS_H
