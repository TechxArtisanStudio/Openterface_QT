#ifndef SYSTEMKEYBOARDLAYOUT_H
#define SYSTEMKEYBOARDLAYOUT_H

#include <QString>
#include <QStringList>

/*
 * Detects the host desktop's keyboard layout and maps it to one of the bundled
 * Openterface keyboard layouts.
 *
 * The app used to start in "US QWERTY" regardless of the host configuration: on
 * a Swiss German or German desktop, ä/ö/ü were silently dropped and z/y swapped
 * until the user manually picked the matching layout. See issue #700.
 */
class SystemKeyboardLayout {
public:
    // Maps an XKB layout name (+ optional variant) to the bundled layout display
    // name, or an empty string when no bundled layout matches.
    static QString layoutNameForXkb(const QString& layout, const QString& variant = QString());

    // Detects the host layout. Returns the bundled layout name, or an empty string
    // when detection fails or the layout is not bundled. When `available` is not
    // empty the returned name is guaranteed to be one of its entries.
    static QString detectBundledLayoutName(const QStringList& available = QStringList());

    // Parsers exposed for unit tests.
    static QString parseSetxkbmapQuery(const QString& output);
    static QString parseGnomeInputSources(const QString& output);
};

#endif // SYSTEMKEYBOARDLAYOUT_H
