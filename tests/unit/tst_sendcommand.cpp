#include <QtTest>
#include <QStringList>
#include <QVector>

#include "scripts/SendCommandBuilder.h"

using namespace SendCommand;

namespace {

// Expected US-layout key strokes for the characters used by the tests.
QPair<quint8, quint8> expectedUsChar(QChar ch)
{
    const ushort code = ch.unicode();
    if (code >= 'a' && code <= 'z') {
        return {quint8(0x04 + (code - 'a')), quint8(0x00)};
    }
    if (code >= 'A' && code <= 'Z') {
        return {quint8(0x04 + (code - 'A')), quint8(kModifierShift)};
    }
    switch (code) {
    case '-': return {quint8(0x2D), quint8(0x00)};
    case '!': return {quint8(0x1E), quint8(kModifierShift)};
    case '@': return {quint8(0x1F), quint8(kModifierShift)};
    case '#': return {quint8(0x20), quint8(kModifierShift)};
    case '^': return {quint8(0x23), quint8(kModifierShift)};
    case '+': return {quint8(0x2E), quint8(kModifierShift)};
    default: return {quint8(0x00), quint8(0x00)};
    }
}

} // namespace

class TestSendCommand : public QObject
{
    Q_OBJECT

private slots:
    void emptyStringProducesNoActions()
    {
        QVERIFY(buildActions(QString()).isEmpty());
    }

    // Regression test for the reported bug: sending a password through a
    // macro dropped the trailing '!' because it was consumed as the Alt
    // modifier prefix with no following key to modify.
    void trailingExclamationInPasswordIsTyped()
    {
        const QString password = QStringLiteral("blocked-villa-heap-tori!");
        const QVector<Action> actions = buildActions(password);

        QCOMPARE(actions.size(), password.size());
        for (int i = 0; i < actions.size(); ++i) {
            const QPair<quint8, quint8> expected = expectedUsChar(password.at(i));
            const Action& action = actions.at(i);
            QCOMPARE(action.type, Action::Type::KeyStroke);
            QVERIFY2(action.hidKey == expected.first && action.modifiers == expected.second,
                     qPrintable(QStringLiteral("Unexpected stroke for '%1' at index %2: hid=0x%3 mods=0x%4")
                                    .arg(password.at(i))
                                    .arg(i)
                                    .arg(action.hidKey, 2, 16, QChar('0'))
                                    .arg(action.modifiers, 2, 16, QChar('0'))));
        }

        // Explicitly assert the last stroke is Shift+1 ('!') instead of Alt.
        const Action& last = actions.last();
        QCOMPARE(last.hidKey, quint8(0x1E));
        QCOMPARE(last.modifiers, quint8(kModifierShift));
        QVERIFY((last.modifiers & kModifierAlt) == 0);
    }

    void trailingExclamationFollowsActiveLayout()
    {
        QStringList mappedChars;
        const LayoutMapper mapper = [&mappedChars](QChar ch) -> QVector<Stroke> {
            mappedChars << QString(ch);
            if (ch == 'z') return QVector<Stroke>{{0x1D, 0x00}};
            if (ch == '!') return QVector<Stroke>{{0x1E, kModifierShift}};
            return {};
        };

        const QVector<Action> actions = buildActions(QStringLiteral("z!"), mapper);
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.at(0).hidKey, quint8(0x1D));
        QCOMPARE(actions.at(0).modifiers, quint8(0x00));
        QCOMPARE(actions.at(1).hidKey, quint8(0x1E));
        QCOMPARE(actions.at(1).modifiers, quint8(kModifierShift));
        QCOMPARE(mappedChars, QStringList({QStringLiteral("z"), QStringLiteral("!")}));
    }

    void danglingPrefixRunAtEndIsTypedLiterally()
    {
        QCOMPARE(buildActions(QStringLiteral("!")).size(), 1);

        const QVector<Action> onlyBang = buildActions(QStringLiteral("!"));
        QCOMPARE(onlyBang.at(0).hidKey, quint8(0x1E));
        QCOMPARE(onlyBang.at(0).modifiers, quint8(kModifierShift));

        // Multiple dangling prefixes: each character must be typed literally.
        const QVector<Action> multiple = buildActions(QStringLiteral("abc^!"));
        QCOMPARE(multiple.size(), 5);
        QCOMPARE(multiple.at(0).hidKey, quint8(0x04));  // a
        QCOMPARE(multiple.at(1).hidKey, quint8(0x05));  // b
        QCOMPARE(multiple.at(2).hidKey, quint8(0x06));  // c
        QCOMPARE(multiple.at(3).hidKey, quint8(0x23));  // ^ = Shift+6
        QCOMPARE(multiple.at(3).modifiers, quint8(kModifierShift));
        QCOMPARE(multiple.at(4).hidKey, quint8(0x1E));  // ! = Shift+1
        QCOMPARE(multiple.at(4).modifiers, quint8(kModifierShift));

        const QVector<Action> plus = buildActions(QStringLiteral("a+"));
        QCOMPARE(plus.size(), 2);
        QCOMPARE(plus.at(1).hidKey, quint8(0x2E));      // + = Shift+=
        QCOMPARE(plus.at(1).modifiers, quint8(kModifierShift));

        const QVector<Action> hash = buildActions(QStringLiteral("a#"));
        QCOMPARE(hash.size(), 2);
        QCOMPARE(hash.at(1).hidKey, quint8(0x20));      // # = Shift+3
        QCOMPARE(hash.at(1).modifiers, quint8(kModifierShift));

        const QVector<Action> caret = buildActions(QStringLiteral("a^"));
        QCOMPARE(caret.size(), 2);
        QCOMPARE(caret.at(1).hidKey, quint8(0x23));     // ^ = Shift+6
        QCOMPARE(caret.at(1).modifiers, quint8(kModifierShift));
    }

    void modifierPrefixesStillApplyToFollowingKey()
    {
        const QVector<Action> ctrlC = buildActions(QStringLiteral("^c"));
        QCOMPARE(ctrlC.size(), 1);
        QCOMPARE(ctrlC.at(0).hidKey, quint8(0x06));
        QCOMPARE(ctrlC.at(0).modifiers, quint8(kModifierCtrl));

        const QVector<Action> ctrlShiftC = buildActions(QStringLiteral("^+c"));
        QCOMPARE(ctrlShiftC.size(), 1);
        QCOMPARE(ctrlShiftC.at(0).hidKey, quint8(0x06));
        QCOMPARE(ctrlShiftC.at(0).modifiers, quint8(kModifierCtrl | kModifierShift));

        const QVector<Action> altB = buildActions(QStringLiteral("a!b"));
        QCOMPARE(altB.size(), 2);
        QCOMPARE(altB.at(1).hidKey, quint8(0x05));
        QCOMPARE(altB.at(1).modifiers, quint8(kModifierAlt));

        const QVector<Action> altF4 = buildActions(QStringLiteral("!{F4}"));
        QCOMPARE(altF4.size(), 1);
        QCOMPARE(altF4.at(0).hidKey, quint8(0x3D));
        QCOMPARE(altF4.at(0).modifiers, quint8(kModifierAlt));

        const QVector<Action> shiftA = buildActions(QStringLiteral("+a"));
        QCOMPARE(shiftA.size(), 1);
        QCOMPARE(shiftA.at(0).hidKey, quint8(0x04));
        QCOMPARE(shiftA.at(0).modifiers, quint8(kModifierShift));
    }

    void backtickEscapedModifierSymbolsAreLiteral()
    {
        const QVector<Action> bang = buildActions(QStringLiteral("`!"));
        QCOMPARE(bang.size(), 1);
        QCOMPARE(bang.at(0).hidKey, quint8(0x1E));
        QCOMPARE(bang.at(0).modifiers, quint8(kModifierShift));

        const QVector<Action> caret = buildActions(QStringLiteral("`^"));
        QCOMPARE(caret.size(), 1);
        QCOMPARE(caret.at(0).hidKey, quint8(0x23));
        QCOMPARE(caret.at(0).modifiers, quint8(kModifierShift));

        const QVector<Action> newline = buildActions(QStringLiteral("`n"));
        QCOMPARE(newline.size(), 1);
        QCOMPARE(newline.at(0).hidKey, quint8(0x28));
        QCOMPARE(newline.at(0).modifiers, quint8(0x00));
    }

    void braceKeysAndClicks()
    {
        const QVector<Action> tab = buildActions(QStringLiteral("{Tab}"));
        QCOMPARE(tab.size(), 1);
        QCOMPARE(tab.at(0).hidKey, quint8(0x2B));
        QCOMPARE(tab.at(0).modifiers, quint8(0x00));

        const QVector<Action> unknown = buildActions(QStringLiteral("{NotAKey}"));
        QVERIFY(unknown.isEmpty());

        const QVector<Action> click = buildActions(QStringLiteral("{Click 120, 240}"));
        QCOMPARE(click.size(), 1);
        QCOMPARE(click.at(0).type, Action::Type::Click);
        QCOMPARE(click.at(0).clickX, 120);
        QCOMPARE(click.at(0).clickY, 240);
    }

    void layoutMapperAppliesToLiteralCharacters()
    {
        const LayoutMapper mapper = [](QChar ch) -> QVector<Stroke> {
            if (ch == 'z') return QVector<Stroke>{{0x1C, 0x00}};
            if (ch == '@') return QVector<Stroke>{{0x14, 0x40}};  // e.g. AltGr+Q
            return {};
        };

        const QVector<Action> actions = buildActions(QStringLiteral("^z@"), mapper);
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.at(0).hidKey, quint8(0x1C));
        QCOMPARE(actions.at(0).modifiers, quint8(kModifierCtrl));
        QCOMPARE(actions.at(1).hidKey, quint8(0x14));
        QCOMPARE(actions.at(1).modifiers, quint8(0x40));
    }
};

QTEST_GUILESS_MAIN(TestSendCommand)
#include "tst_sendcommand.moc"
