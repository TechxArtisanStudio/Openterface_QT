#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfoList>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "target/KeyboardLayouts.h"
#include "target/SystemKeyboardLayout.h"

#ifndef OPF_KEYBOARDS_DIR
#define OPF_KEYBOARDS_DIR "config/keyboards"
#endif

namespace {

QString stripModifiersAndPrefix(QString name)
{
    forever {
        if (name.startsWith(QLatin1String("Shift+"))) {
            name = name.mid(6);
        } else if (name.startsWith(QLatin1String("AltGr+"))) {
            name = name.mid(6);
        } else {
            break;
        }
    }
    if (name.startsWith(QLatin1String("Key_"))) {
        name = name.mid(4);
    }
    return name;
}

QJsonObject readJson(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject();
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

} // namespace

class TestKeyboardLayouts : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        KeyboardLayoutConfig::initializeKeyNameToQt(KeyboardLayoutConfig::keyNameToQt);
    }

    void xkbLayoutMapping_data()
    {
        QTest::addColumn<QString>("xkbLayout");
        QTest::addColumn<QString>("xkbVariant");
        QTest::addColumn<QString>("expected");

        QTest::newRow("us") << "us" << "" << "US QWERTY";
        QTest::newRow("gb") << "gb" << "" << "UK QWERTY";
        QTest::newRow("fr") << "fr" << "" << "French AZERTY";
        QTest::newRow("be") << "be" << "" << "Belgian AZERTY";
        QTest::newRow("de") << "de" << "" << "German QWERTZ";
        QTest::newRow("de nodeadkeys") << "de" << "nodeadkeys" << "German QWERTZ";
        QTest::newRow("ch default") << "ch" << "" << "Swiss German QWERTZ";
        QTest::newRow("ch de") << "ch" << "de" << "Swiss German QWERTZ";
        QTest::newRow("ch fr") << "ch" << "fr" << "Swiss French AZERTY";
        QTest::newRow("dk") << "dk" << "" << "Danish QWERTY";
        QTest::newRow("se") << "se" << "" << "Swedish QWERTY";
        QTest::newRow("fi") << "fi" << "" << "Finnish QWERTY";
        QTest::newRow("no") << "no" << "" << "Norwegian QWERTY";
        QTest::newRow("es") << "es" << "" << "Spanish QWERTY";
        QTest::newRow("it") << "it" << "" << "Italian QWERTY";
        QTest::newRow("jp") << "jp" << "" << "Japanese";
        QTest::newRow("unknown") << "pt" << "" << "";
    }

    void xkbLayoutMapping()
    {
        QFETCH(QString, xkbLayout);
        QFETCH(QString, xkbVariant);
        QFETCH(QString, expected);
        QCOMPARE(SystemKeyboardLayout::layoutNameForXkb(xkbLayout, xkbVariant), expected);
    }

    void setxkbmapQueryParsing()
    {
        QCOMPARE(SystemKeyboardLayout::parseSetxkbmapQuery(QStringLiteral(
                     "rules:      evdev\n"
                     "model:      pc105\n"
                     "layout:     ch\n"
                     "options:    compose:ralt\n")),
                 QStringLiteral("Swiss German QWERTZ"));

        QCOMPARE(SystemKeyboardLayout::parseSetxkbmapQuery(QStringLiteral(
                     "rules:      evdev\n"
                     "model:      pc105+inet\n"
                     "layout:     ch\n"
                     "variant:    fr\n")),
                 QStringLiteral("Swiss French AZERTY"));

        // Multiple configured layouts: the first one is active.
        QCOMPARE(SystemKeyboardLayout::parseSetxkbmapQuery(QStringLiteral(
                     "layout:     de,us\n"
                     "variant:    ,nodeadkeys\n")),
                 QStringLiteral("German QWERTZ"));

        QCOMPARE(SystemKeyboardLayout::parseSetxkbmapQuery(QStringLiteral(
                     "layout:     pt\n")),
                 QString());
        QCOMPARE(SystemKeyboardLayout::parseSetxkbmapQuery(QString()), QString());
    }

    void gnomeInputSourcesParsing()
    {
        QCOMPARE(SystemKeyboardLayout::parseGnomeInputSources(QStringLiteral(
                     "[('xkb', 'ch'), ('ibus', 'libpinyin')]\n")),
                 QStringLiteral("Swiss German QWERTZ"));
        QCOMPARE(SystemKeyboardLayout::parseGnomeInputSources(QStringLiteral(
                     "[('xkb', 'de'), ('xkb', 'us')]")),
                 QStringLiteral("German QWERTZ"));
        QCOMPARE(SystemKeyboardLayout::parseGnomeInputSources(QStringLiteral(
                     "[('xkb', 'ch+fr')]")),
                 QStringLiteral("Swiss French AZERTY"));
        QCOMPARE(SystemKeyboardLayout::parseGnomeInputSources(QStringLiteral(
                     "[('ibus', 'libpinyin'), ('xkb', 'us')]")),
                 QStringLiteral("US QWERTY"));
        QCOMPARE(SystemKeyboardLayout::parseGnomeInputSources(QStringLiteral("[]")), QString());
    }

    void allBundledLayoutsParseDeadKeys()
    {
        const QDir dir(QStringLiteral(OPF_KEYBOARDS_DIR));
        QVERIFY2(dir.exists(), qPrintable(dir.absolutePath()));
        const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
        QVERIFY2(files.size() >= 14, "expected all bundled keyboard layout files");

        for (const QFileInfo& fi : files) {
            const QString fileName = fi.fileName();
            const QJsonObject json = readJson(fi.absoluteFilePath());
            QVERIFY2(!json.isEmpty(), qPrintable(fileName));
            const QJsonObject keyMap = json.value(QStringLiteral("key_map")).toObject();
            QVERIFY2(!keyMap.isEmpty(), qPrintable(fileName));

            const KeyboardLayoutConfig config = KeyboardLayoutConfig::fromJsonFile(fi.absoluteFilePath());

            int deadKeyCount = 0;
            for (auto it = keyMap.begin(); it != keyMap.end(); ++it) {
                const QString keyName = it.key();
                // Dead-key entries must be spelled with the "Key_Dead_..." prefix and
                // be understood by the loader; a typo used to drop them silently.
                if (keyName.contains(QLatin1String("Dead_"), Qt::CaseInsensitive)) {
                    QVERIFY2(keyName.startsWith(QLatin1String("Key_Dead_")),
                             qPrintable(fileName + QStringLiteral(": bad dead-key prefix: ") + keyName));
                    const QString stripped = keyName.mid(4);
                    QVERIFY2(KeyboardLayoutConfig::keyNameToQt.contains(stripped),
                             qPrintable(fileName + QStringLiteral(": unregistered dead key: ") + keyName));

                    bool ok = false;
                    const int expectedHid = it.value().toString().mid(2).toInt(&ok, 16);
                    QVERIFY2(ok, qPrintable(fileName + QStringLiteral(": bad HID value for ") + keyName));
                    const int qtKey = KeyboardLayoutConfig::keyNameToQt.value(stripped);
                    QVERIFY2(config.keyMap.contains(qtKey),
                             qPrintable(fileName + QStringLiteral(": dead key not loaded: ") + keyName));
                    QCOMPARE(static_cast<int>(config.keyMap.value(qtKey)), expectedHid);
                    ++deadKeyCount;
                }
            }

            // Dead-key sequences in char_mapping (e.g. ["Key_Dead_Diaeresis", "Shift+Key_A"])
            // must reference registered dead keys too.
            const QJsonObject charMap = json.value(QStringLiteral("char_mapping")).toObject();
            for (auto it = charMap.begin(); it != charMap.end(); ++it) {
                const QJsonValue value = it.value();
                QJsonArray steps;
                if (value.isArray()) {
                    steps = value.toArray();
                } else {
                    steps.append(value);
                }
                for (const QJsonValue& step : steps) {
                    const QString name = stripModifiersAndPrefix(step.toString());
                    if (!name.startsWith(QLatin1String("Dead_"))) {
                        continue;
                    }
                    QVERIFY2(KeyboardLayoutConfig::keyNameToQt.contains(name),
                             qPrintable(fileName + QStringLiteral(": dead key in char_mapping not registered: ")
                                        + step.toString()));
                    QVERIFY2(config.keyMap.contains(KeyboardLayoutConfig::keyNameToQt.value(name)),
                             qPrintable(fileName + QStringLiteral(": dead key in char_mapping not loaded: ")
                                        + step.toString()));
                }
            }

            // Layouts that have dead keys on the host keyboard must expose them.
            if (keyMap.contains(QLatin1String("Key_Dead_Acute"))) {
                QVERIFY2(deadKeyCount > 0, qPrintable(fileName));
            }
        }
    }

    void germanLayoutHasWorkingDeadKeys()
    {
        const QString path = QStringLiteral(OPF_KEYBOARDS_DIR "/qwertz_de.json");
        const KeyboardLayoutConfig de = KeyboardLayoutConfig::fromJsonFile(path);

        // DE XKB: dead_acute/dead_grave on <AE12> (US "=" key, HID 0x2E),
        // dead_circumflex on <TLDE> (HID 0x35), dead_diaeresis on AltGr+ü (HID 0x2F).
        QCOMPARE(int(de.keyMap.value(int(Qt::Key_Dead_Acute), -1)), 0x2E);
        QCOMPARE(int(de.keyMap.value(int(Qt::Key_Dead_Grave), -1)), 0x2E);
        QCOMPARE(int(de.keyMap.value(int(Qt::Key_Dead_Circumflex), -1)), 0x35);
        QCOMPARE(int(de.keyMap.value(int(Qt::Key_Dead_Diaeresis), -1)), 0x2F);
        QVERIFY(de.keyMap.contains(int(Qt::Key_Dead_Doubleacute)));
        QVERIFY(de.keyMap.contains(int(Qt::Key_Dead_Caron)));

        // The old misspelled entry must be gone.
        const QJsonObject json = readJson(path);
        const QJsonObject keyMap = json.value(QStringLiteral("key_map")).toObject();
        QVERIFY(!keyMap.contains(QStringLiteral("key_Dead_Acute")));

    }

    void swissGermanLayoutStillComplete()
    {
        const KeyboardLayoutConfig ch = KeyboardLayoutConfig::fromJsonFile(
            QStringLiteral(OPF_KEYBOARDS_DIR "/qwertz_ch.json"));
        QCOMPARE(int(ch.keyMap.value(int(Qt::Key_Dead_Acute), -1)), 0x2D);
        QCOMPARE(int(ch.keyMap.value(int(Qt::Key_Dead_Circumflex), -1)), 0x2E);
        QCOMPARE(int(ch.keyMap.value(int(Qt::Key_Dead_Grave), -1)), 0x2E);
        QCOMPARE(int(ch.keyMap.value(int(Qt::Key_Dead_Tilde), -1)), 0x2E);
        QCOMPARE(int(ch.keyMap.value(int(Qt::Key_Dead_Diaeresis), -1)), 0x30);

        // Dead-key sequences used by keyboard_send_keys/Send must resolve to loaded keys.
        QVERIFY(!ch.charSequences.isEmpty());
        for (auto it = ch.charSequences.constBegin(); it != ch.charSequences.constEnd(); ++it) {
            const QList<KeyboardInputStep> steps = it.value();
            QVERIFY2(!steps.isEmpty(), qPrintable(QStringLiteral("U+%1: empty sequence").arg(it.key(), 0, 16)));
            for (const KeyboardInputStep& step : steps) {
                QVERIFY2(ch.keyMap.contains(step.keyCode),
                         qPrintable(QStringLiteral("U+%1: step not present in keyMap").arg(it.key(), 0, 16)));
            }
        }
    }
};

QTEST_GUILESS_MAIN(TestKeyboardLayouts)
#include "tst_keyboard_layouts.moc"
