/*
* ========================================================================== *
*                                                                            *
*    This file is part of the Openterface Mini KVM App QT version            *
*                                                                            *
*    Copyright (C) 2024   <info@openterface.com>                             *
*                                                                            *
*    This program is free software: you can redistribute it and/or modify    *
*    it under the terms of the GNU General Public License as published by    *
*    the Free Software Foundation version 3.                                 *
*                                                                            *
*    This program is distributed in the hope that it will be useful, but     *
*    WITHOUT ANY WARRANTY; without even the implied warranty of              *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU        *
*    General Public License for more details.                                *
*                                                                            *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                            *
* ========================================================================== *
*/

#include "tesseractApi.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStringList>

namespace tesseract {
namespace {

// --- Tesseract C API signatures (see tesseract/capi.h) ---------------------
using CreateFn = void *(*)();
using HandleFn = void (*)(void *);
using Init3Fn = int (*)(void *, const char *, const char *);
using SetImageFn = void (*)(void *, const unsigned char *, int, int, int, int);
using RecognizeFn = int (*)(void *, void *);
using GetIteratorFn = void *(*)(void *);
using GetTextFn = char *(*)(void *);
using DeleteTextFn = void (*)(char *);
using SetVariableFn = bool (*)(void *, const char *, const char *);
using SetPsmFn = void (*)(void *, int);
using GetPsmFn = int (*)(void *);

using IsAtBeginningOfFn = bool (*)(const void *, int);
using BoundingBoxFn = bool (*)(const void *, int, int *, int *, int *, int *, int *);
using NextFn = bool (*)(void *, int);
using ResultTextFn = char *(*)(const void *, int);
using ConfidenceFn = float (*)(const void *, int);
using DeleteIteratorFn = void (*)(void *);

/**
 * Holds the loaded library and every symbol the wrapper needs. Resolved once
 * on first use; a partially resolved table disables the feature instead of
 * crashing later on a null pointer.
 */
struct Backend {
    QLibrary lib;
    bool ok = false;

    CreateFn create = nullptr;
    HandleFn del = nullptr;
    HandleFn end = nullptr;
    Init3Fn init3 = nullptr;
    SetImageFn setImage = nullptr;
    RecognizeFn recognize = nullptr;
    GetIteratorFn getIterator = nullptr;
    GetTextFn getText = nullptr;
    DeleteTextFn deleteText = nullptr;
    SetVariableFn setVariable = nullptr;
    SetPsmFn setPsm = nullptr;
    GetPsmFn getPsm = nullptr;

    IsAtBeginningOfFn isAtBeginningOf = nullptr;
    BoundingBoxFn boundingBox = nullptr;
    NextFn next = nullptr;
    ResultTextFn resultText = nullptr;
    ConfidenceFn confidence = nullptr;
    DeleteIteratorFn deleteIterator = nullptr;

    Backend() { load(); }

    template <typename T>
    bool grab(const char *symbol, T *slot)
    {
        *slot = reinterpret_cast<T>(lib.resolve(symbol));
        return *slot != nullptr;
    }

    void load()
    {
        // Try the major versions seen in the wild first, newest to oldest, so
        // a distro upgrade does not silently fall back to an older ABI.
        QStringList candidates = {
#ifdef Q_OS_WIN
            QStringLiteral("tesseract5"), QStringLiteral("tesseract4"),
            QStringLiteral("tesseract"),
#elif defined(Q_OS_MACOS)
            QStringLiteral("libtesseract.5.dylib"), QStringLiteral("libtesseract.4.dylib"),
            QStringLiteral("libtesseract.dylib"),
#else
            QStringLiteral("libtesseract.so.5"), QStringLiteral("libtesseract.so.4"),
            QStringLiteral("libtesseract.so.3"), QStringLiteral("libtesseract.so"),
#endif
        };

#ifdef Q_OS_WIN
        // The Windows installer keeps libtesseract5X.dll inside its own folder
        // and does not add it to PATH, so the bare names above almost never
        // resolve. Look next to the executable and in the default install
        // locations, newest name first.
        QStringList winDirs = {QCoreApplication::applicationDirPath()};
        for (const char *var : {"ProgramFiles", "ProgramW6432", "ProgramFiles(x86)"}) {
            const QByteArray value = qgetenv(var);
            if (!value.isEmpty())
                winDirs << QString::fromLocal8Bit(value) + QStringLiteral("/Tesseract-OCR");
        }
        for (const QString &dir : winDirs) {
            const QStringList found = QDir(dir).entryList(
                {QStringLiteral("libtesseract*.dll"), QStringLiteral("tesseract*.dll")},
                QDir::Files, QDir::Name | QDir::Reversed);
            for (const QString &name : found)
                candidates << QDir(dir).absoluteFilePath(name);
        }
#else
        // Distributions disagree on the suffix: Fedora 43 ships
        // libtesseract.so.5.5, Debian/Ubuntu libtesseract.so.5. Scan the usual
        // library directories so a version we did not predict still loads.
        const QStringList libDirs = {
            QStringLiteral("/usr/lib64"), QStringLiteral("/usr/lib"),
            QStringLiteral("/usr/lib/x86_64-linux-gnu"),
            QStringLiteral("/lib64"), QStringLiteral("/lib"),
            QStringLiteral("/usr/local/lib"),
        };
        for (const QString &dir : libDirs) {
            const QStringList found = QDir(dir).entryList(
                {QStringLiteral("libtesseract.*")},
                QDir::Files | QDir::System | QDir::NoDotAndDotDot,
                QDir::Name | QDir::Reversed);
            for (const QString &name : found)
                candidates << dir + QLatin1Char('/') + name;
        }
#endif

        for (const QString &candidate : candidates) {
            lib.setFileName(candidate);
            if (!lib.load())
                continue;

            bool complete = grab("TessBaseAPICreate", &create)
                            && grab("TessBaseAPIDelete", &del)
                            && grab("TessBaseAPIEnd", &end)
                            && grab("TessBaseAPIInit3", &init3)
                            && grab("TessBaseAPISetImage", &setImage)
                            && grab("TessBaseAPIRecognize", &recognize)
                            && grab("TessBaseAPIGetIterator", &getIterator)
                            && grab("TessBaseAPIGetUTF8Text", &getText)
                            && grab("TessDeleteText", &deleteText)
                            && grab("TessBaseAPISetVariable", &setVariable)
                            && grab("TessBaseAPISetPageSegMode", &setPsm)
                            && grab("TessBaseAPIGetPageSegMode", &getPsm)
                            && grab("TessPageIteratorIsAtBeginningOf", &isAtBeginningOf)
                            && grab("TessPageIteratorBoundingBox", &boundingBox)
                            && grab("TessPageIteratorNext", &next)
                            && grab("TessResultIteratorGetUTF8Text", &resultText)
                            && grab("TessResultIteratorConfidence", &confidence)
                            && grab("TessResultIteratorDelete", &deleteIterator);

            if (complete) {
                ok = true;
                qInfo("tesseract: loaded %s", qPrintable(lib.fileName()));
                return;
            }

            qWarning("tesseract: %s is missing symbols, ignoring it",
                     qPrintable(lib.fileName()));
            lib.unload();
        }

        qInfo("tesseract: libtesseract not found, OCR disabled");
    }
};

Backend &backend()
{
    static Backend instance;
    return instance;
}

/** True when dir contains the given language's traineddata. */
bool hasLanguage(const QString &dir, const QString &language)
{
    return QFileInfo::exists(dir + QLatin1Char('/') + language + QStringLiteral(".traineddata"));
}

} // namespace

QString TessBaseAPI::libraryName()
{
    Backend &b = backend();
    return b.ok ? b.lib.fileName() : QString();
}

QString TessBaseAPI::tessdataPath()
{
    QStringList candidates;
    const QByteArray env = qgetenv("TESSDATA_PREFIX");
    if (!env.isEmpty()) {
        const QString prefix = QString::fromLocal8Bit(env);
        candidates << prefix << prefix + QStringLiteral("/tessdata");
    }
#ifdef Q_OS_WIN
    // Windows: the installer keeps the language files in its own tessdata
    // folder, which is neither on PATH nor next to our executable. Try our own
    // folder first (a portable bundle can ship tessdata), then the folder that
    // belongs to the DLL we actually loaded, then the default install paths.
    candidates << QCoreApplication::applicationDirPath() + QStringLiteral("/tessdata");
    const QString loadedLib = libraryName();
    if (!loadedLib.isEmpty())
        candidates << QFileInfo(loadedLib).absolutePath() + QStringLiteral("/tessdata");
    for (const char *var : {"ProgramFiles", "ProgramW6432", "ProgramFiles(x86)"}) {
        const QByteArray value = qgetenv(var);
        if (!value.isEmpty())
            candidates << QString::fromLocal8Bit(value)
                              + QStringLiteral("/Tesseract-OCR/tessdata");
    }
#else
    candidates << QStringLiteral("/usr/share/tesseract-ocr/5/tessdata")
               << QStringLiteral("/usr/share/tesseract-ocr/4.00/tessdata")
               << QStringLiteral("/usr/share/tesseract/tessdata")
               << QStringLiteral("/usr/share/tessdata")
               << QStringLiteral("/usr/local/share/tessdata");
#endif

    for (const QString &candidate : candidates) {
        if (hasLanguage(candidate, QStringLiteral("eng")))
            return candidate;
    }
    for (const QString &candidate : candidates) {
        QDir dir(candidate);
        if (dir.exists() && !dir.entryList({QStringLiteral("*.traineddata")}, QDir::Files).isEmpty())
            return candidate;
    }
    return QString();
}

// --- ResultIterator --------------------------------------------------------

ResultIterator::ResultIterator(void *handle)
    : m_handle(handle)
{
}

ResultIterator::~ResultIterator()
{
    Backend &b = backend();
    if (m_handle && b.ok && b.deleteIterator)
        b.deleteIterator(m_handle);
    m_handle = nullptr;
}

bool ResultIterator::IsAtBeginningOf(PageIteratorLevel level) const
{
    Backend &b = backend();
    return m_handle && b.ok && b.isAtBeginningOf
               ? b.isAtBeginningOf(m_handle, static_cast<int>(level))
               : false;
}

void ResultIterator::BoundingBox(PageIteratorLevel level, int *left, int *top,
                                 int *right, int *bottom) const
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.boundingBox) {
        if (left) *left = 0;
        if (top) *top = 0;
        if (right) *right = 0;
        if (bottom) *bottom = 0;
        return;
    }
    int atFinal = 0;
    b.boundingBox(m_handle, static_cast<int>(level), left, top, right, bottom, &atFinal);
}

char *ResultIterator::GetUTF8Text(PageIteratorLevel level) const
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.resultText)
        return nullptr;
    return b.resultText(m_handle, static_cast<int>(level));
}

float ResultIterator::Confidence(PageIteratorLevel level) const
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.confidence)
        return 0.0f;
    return b.confidence(m_handle, static_cast<int>(level));
}

bool ResultIterator::Next(PageIteratorLevel level)
{
    Backend &b = backend();
    return m_handle && b.ok && b.next ? b.next(m_handle, static_cast<int>(level)) : false;
}

// --- TessBaseAPI -----------------------------------------------------------

TessBaseAPI::TessBaseAPI()
    : m_handle(nullptr)
{
    Backend &b = backend();
    if (b.ok && b.create)
        m_handle = b.create();
}

TessBaseAPI::~TessBaseAPI()
{
    if (!m_handle)
        return;
    Backend &b = backend();
    if (b.ok && b.end)
        b.end(m_handle);
    if (b.ok && b.del)
        b.del(m_handle);
    m_handle = nullptr;
}

int TessBaseAPI::Init(const char *datapath, const char *language)
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.init3)
        return -1;

    const QString resolved = datapath ? QString::fromLocal8Bit(datapath) : tessdataPath();
    if (!resolved.isEmpty()) {
        const int rc = b.init3(m_handle, resolved.toLocal8Bit().constData(), language);
        if (rc == 0)
            return 0;
        qWarning("tesseract: init failed with datapath %s, retrying with defaults",
                 qPrintable(resolved));
    }
    return b.init3(m_handle, nullptr, language);
}

void TessBaseAPI::End()
{
    Backend &b = backend();
    if (m_handle && b.ok && b.end)
        b.end(m_handle);
}

void TessBaseAPI::SetImage(const unsigned char *imagedata, int width, int height,
                           int bytes_per_pixel, int bytes_per_line)
{
    Backend &b = backend();
    if (m_handle && b.ok && b.setImage)
        b.setImage(m_handle, imagedata, width, height, bytes_per_pixel, bytes_per_line);
}

int TessBaseAPI::Recognize(void *monitor)
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.recognize)
        return -1;
    return b.recognize(m_handle, monitor);
}

ResultIterator *TessBaseAPI::GetIterator()
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.getIterator)
        return nullptr;
    void *handle = b.getIterator(m_handle);
    return handle ? new ResultIterator(handle) : nullptr;
}

char *TessBaseAPI::GetUTF8Text()
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.getText)
        return nullptr;
    return b.getText(m_handle);
}

void TessBaseAPI::DeleteText(char *text)
{
    if (!text)
        return;
    Backend &b = backend();
    if (b.ok && b.deleteText)
        b.deleteText(text);
    // Without the symbol the string is deliberately leaked: releasing it with
    // the application's own delete[] would corrupt the heap when the library
    // uses a different C++ runtime (the Windows case).
}

bool TessBaseAPI::SetVariable(const char *name, const char *value)
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.setVariable)
        return false;
    return b.setVariable(m_handle, name, value);
}

void TessBaseAPI::SetPageSegMode(PageSegMode mode)
{
    Backend &b = backend();
    if (m_handle && b.ok && b.setPsm)
        b.setPsm(m_handle, static_cast<int>(mode));
}

PageSegMode TessBaseAPI::GetPageSegMode() const
{
    Backend &b = backend();
    if (!m_handle || !b.ok || !b.getPsm)
        return PSM_SINGLE_BLOCK;
    return static_cast<PageSegMode>(b.getPsm(m_handle));
}

bool TessBaseAPI::isLoaded() const
{
    return backend().ok;
}

} // namespace tesseract
