#ifndef QT_PLATFORM_BACKEND_H
#define QT_PLATFORM_BACKEND_H

#include <functional>
#include <memory>

#include <QString>

#include "openterface/native_common.h"
#include "openterface/platform_backend.h"

class IHidIo;
class ISerialIo;

/** Factory used by the HID backend when creating a context. */
using QtHidIoFactory = std::function<std::unique_ptr<IHidIo>(const QString &path)>;
/** Factory used by the serial backend when creating a context. */
using QtSerialIoFactory = std::function<std::unique_ptr<ISerialIo>(const QString &path, int baudRate)>;

/** Replace the I/O implementation (tests inject mocks; pass nullptr to restore default). */
void qt_core_set_hid_io_factory(QtHidIoFactory factory);
void qt_core_set_serial_io_factory(QtSerialIoFactory factory);

const op_platform_hid_backend_t *qt_hid_backend();
const op_platform_serial_backend_t *qt_serial_backend();

/**
 * Register Qt platform backends with Openterface_Core.
 * Safe to call more than once; the backends struct lives for the process lifetime.
 */
op_status_t qt_core_register_backends();

#endif // QT_PLATFORM_BACKEND_H
