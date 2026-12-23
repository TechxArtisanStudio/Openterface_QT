#include "SystemKeyboardLayout.h"

#include <QProcess>
#include <QRegularExpression>
#include <QStringList>

#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_system_kb_layout, "opf.host.system.layout")

QString SystemKeyboardLayout::layoutNameForXkb(const QString& layout, const QString& variant)
{
    const QString l = layout.trimmed().toLower();
    const QString v = variant.trimmed().toLower();

    if (l == QLatin1String("us")) return QStringLiteral("US QWERTY");
    if (l == QLatin1String("gb")) return QStringLiteral("UK QWERTY");
    if (l == QLatin1String("fr")) return QStringLiteral("French AZERTY");
    if (l == QLatin1String("be")) return QStringLiteral("Belgian AZERTY");
    if (l == QLatin1String("de")) return QStringLiteral("German QWERTZ");
    if (l == QLatin1String("dk")) return QStringLiteral("Danish QWERTY");
    if (l == QLatin1String("se")) return QStringLiteral("Swedish QWERTY");
    if (l == QLatin1String("fi")) return QStringLiteral("Finnish QWERTY");
    if (l == QLatin1String("no")) return QStringLiteral("Norwegian QWERTY");
    if (l == QLatin1String("es")) return QStringLiteral("Spanish QWERTY");
    if (l == QLatin1String("it")) return QStringLiteral("Italian QWERTY");
    if (l == QLatin1String("jp") || l == QLatin1String("jp106")) return QStringLiteral("Japanese");
    if (l == QLatin1String("ch")) {
        // Swiss French is an explicit XKB variant; everything else (de, default)
        // shares the Swiss German key positions.
        return v == QLatin1String("fr") ? QStringLiteral("Swiss French AZERTY")
                                       : QStringLiteral("Swiss German QWERTZ");
    }
    return QString();
}

QString SystemKeyboardLayout::parseSetxkbmapQuery(const QString& output)
{
    QString layout;
    QString variant;
    const QStringList lines = output.split(QLatin1Char('\n'));
    for (const QString& rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.startsWith(QLatin1String("layout:"))) {
            // Multiple layouts are comma-separated; the first one is active.
            layout = line.mid(7).trimmed().section(QLatin1Char(','), 0, 0);
        } else if (line.startsWith(QLatin1String("variant:"))) {
            variant = line.mid(8).trimmed().section(QLatin1Char(','), 0, 0);
        }
    }
    if (layout.isEmpty()) {
        return QString();
    }
    return layoutNameForXkb(layout, variant);
}

QString SystemKeyboardLayout::parseGnomeInputSources(const QString& output)
{
    // Example: [('xkb', 'ch'), ('ibus', 'libpinyin')]
    static const QRegularExpression re(
        QStringLiteral("\\(\\s*'xkb'\\s*,\\s*'([^']+)'\\s*\\)"));
    const QRegularExpressionMatch match = re.match(output);
    if (!match.hasMatch()) {
        return QString();
    }
    const QString source = match.captured(1);
    const QString layout = source.section(QLatin1Char('+'), 0, 0);
    const QString variant = source.section(QLatin1Char('+'), 1, 1);
    return layoutNameForXkb(layout, variant);
}

static QString runAndRead(const QString& program, const QStringList& args)
{
#ifdef Q_OS_LINUX
    QProcess process;
    process.start(program, args);
    if (!process.waitForStarted(500)) {
        return QString();
    }
    if (!process.waitForFinished(1500)) {
        process.kill();
        process.waitForFinished(200);
        return QString();
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        return QString();
    }
    return QString::fromLocal8Bit(process.readAllStandardOutput());
#else
    Q_UNUSED(program);
    Q_UNUSED(args);
    return QString();
#endif
}

static QString detectLinuxLayoutName()
{
#ifdef Q_OS_LINUX
    // X11 and XWayland (the app runs under Xwayland on GNOME Wayland).
    QString name = SystemKeyboardLayout::parseSetxkbmapQuery(
        runAndRead(QStringLiteral("setxkbmap"), QStringList{QStringLiteral("-query")}));
    if (!name.isEmpty()) {
        return name;
    }
    // Native Wayland (or no setxkbmap): GNOME input sources.
    name = SystemKeyboardLayout::parseGnomeInputSources(
        runAndRead(QStringLiteral("gsettings"),
                   QStringList{QStringLiteral("get"),
                               QStringLiteral("org.gnome.desktop.input-sources"),
                               QStringLiteral("sources")}));
    return name;
#else
    return QString();
#endif
}

QString SystemKeyboardLayout::detectBundledLayoutName(const QStringList& available)
{
    const QString name = detectLinuxLayoutName();
    if (name.isEmpty()) {
        return QString();
    }
    if (!available.isEmpty() && !available.contains(name)) {
        qCInfo(log_system_kb_layout)
            << "Host keyboard layout maps to" << name << "which is not bundled; keeping default";
        return QString();
    }
    qCInfo(log_system_kb_layout) << "Detected host keyboard layout:" << name;
    return name;
}
