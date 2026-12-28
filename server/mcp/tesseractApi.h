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

#ifndef TESSERACT_API_H
#define TESSERACT_API_H

#include <QString>

/**
 * Minimal runtime binding to the Tesseract C API.
 *
 * Tesseract is loaded with dlopen() instead of being linked at build time.
 * Linking it would bind the shipped binary to one libtesseract ABI
 * (libtesseract.so.4 on Ubuntu 22.04, .so.5 on Fedora 43 and Arch), so a
 * package built in the CI container would refuse to start - or lose OCR
 * entirely - on a distribution that ships the other major version. Loading
 * the C API at runtime keeps the binary independent of the distro package:
 * whichever libtesseract is installed is used, and a missing one only
 * disables the OCR tools instead of breaking the application.
 *
 * The declarations below mirror the subset of <tesseract/baseapi.h> that
 * screenAnalyzer.cpp uses, so call sites read the same as before.
 *
 * The shim defines the same C++ symbols as libtesseract itself
 * (tesseract::TessBaseAPI::Init, ...). On ELF platforms symbols exported by
 * the executable take precedence when resolving references inside shared
 * libraries, so whenever libtesseract is loaded into the process - either by
 * us or by another system library (e.g. libavfilter pulling it in) - its own
 * C API wrappers (TessBaseAPIInit3, ...) would resolve their internal calls
 * back to these shim methods, which call those wrappers again and recurse
 * until the stack overflows. Hiding the shim symbols keeps them out of the
 * dynamic symbol table: calls inside this executable still bind at link time,
 * but libtesseract can no longer see (or be interposed by) them.
 */
#if defined(__ELF__) && defined(__GNUC__)
#define OPENTERFACE_TESSERACT_HIDDEN __attribute__((visibility("hidden")))
#else
#define OPENTERFACE_TESSERACT_HIDDEN
#endif

namespace tesseract {

/// Mirrors TessPageSegMode from tesseract's public API (capi.h).
enum PageSegMode {
    PSM_OSD_ONLY = 0,
    PSM_AUTO_OSD = 1,
    PSM_AUTO_ONLY = 2,
    PSM_AUTO = 3,
    PSM_SINGLE_COLUMN = 4,
    PSM_SINGLE_BLOCK_VERT_TEXT = 5,
    PSM_SINGLE_BLOCK = 6,
    PSM_SINGLE_LINE = 7,
    PSM_SINGLE_WORD = 8,
    PSM_CIRCLE_WORD = 9,
    PSM_SINGLE_CHAR = 10,
    PSM_SPARSE_TEXT = 11,
    PSM_SPARSE_TEXT_OSD = 12,
    PSM_RAW_LINE = 13,
    PSM_COUNT = 14
};

/// Mirrors TessPageIteratorLevel from tesseract's public API (capi.h).
enum PageIteratorLevel {
    RIL_BLOCK = 0,
    RIL_PARA = 1,
    RIL_TEXTLINE = 2,
    RIL_WORD = 3,
    RIL_SYMBOL = 4
};

/**
 * Wraps a TessResultIterator. Only the accessors used by screenAnalyzer are
 * exposed; the C API keeps the same handle valid for page and result levels.
 */
class OPENTERFACE_TESSERACT_HIDDEN ResultIterator {
public:
    ~ResultIterator();

    bool IsAtBeginningOf(PageIteratorLevel level) const;
    void BoundingBox(PageIteratorLevel level, int *left, int *top,
                     int *right, int *bottom) const;
    /// Returns a NUL terminated UTF-8 string; release it with
    /// TessBaseAPI::DeleteText, which routes the free back to the library's
    /// own allocator (same contract as TessResultIteratorGetUTF8Text).
    char *GetUTF8Text(PageIteratorLevel level) const;
    float Confidence(PageIteratorLevel level) const;
    bool Next(PageIteratorLevel level);

private:
    explicit ResultIterator(void *handle);
    ResultIterator(const ResultIterator &) = delete;
    ResultIterator &operator=(const ResultIterator &) = delete;

    void *m_handle;
    friend class TessBaseAPI;
};

/**
 * Wraps TessBaseAPI. Every method degrades to a no-op when the library could
 * not be loaded, so callers only have to check isLoaded() once.
 */
class OPENTERFACE_TESSERACT_HIDDEN TessBaseAPI {
public:
    TessBaseAPI();
    ~TessBaseAPI();

    TessBaseAPI(const TessBaseAPI &) = delete;
    TessBaseAPI &operator=(const TessBaseAPI &) = delete;

    /// datapath may be nullptr, in which case the usual tessdata locations and
    /// TESSDATA_PREFIX are probed. Returns 0 on success, non-zero on failure.
    int Init(const char *datapath, const char *language);
    void End();

    void SetImage(const unsigned char *imagedata, int width, int height,
                  int bytes_per_pixel, int bytes_per_line);
    int Recognize(void *monitor);
    ResultIterator *GetIterator();
    /// Caller releases the result with DeleteText().
    char *GetUTF8Text();
    /// Releases a string handed out by GetUTF8Text() or the iterator version.
    /// The buffer is allocated inside libtesseract, so free it there: on Windows
    /// the DLL is MSVC-built while the app is MinGW, and a local delete[] would
    /// corrupt the heap (0xc0000374) instead of returning memory to its owner.
    static void DeleteText(char *text);
    bool SetVariable(const char *name, const char *value);
    void SetPageSegMode(PageSegMode mode);
    PageSegMode GetPageSegMode() const;

    /// False when libtesseract could not be loaded at all.
    bool isLoaded() const;

    /// Name of the shared object that was loaded, for diagnostics.
    static QString libraryName();
    /// Resolved tessdata directory, empty when none was found.
    static QString tessdataPath();

private:
    void *m_handle;
};

} // namespace tesseract

#endif // TESSERACT_API_H
