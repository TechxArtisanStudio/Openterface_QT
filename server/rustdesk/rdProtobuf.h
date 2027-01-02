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

#ifndef RD_PROTOBUF_H
#define RD_PROTOBUF_H

#include <QByteArray>
#include <QList>
#include <QString>
#include <cstdint>

namespace rd {

// Minimal protobuf wire codec for the subset of RustDesk's message.proto used
// by the RustDesk-compatible server. Field numbers match
// rustdesk/libs/base/protos/message.proto and rendezvous.proto.

enum WireType {
    WT_VARINT = 0,
    WT_FIXED64 = 1,
    WT_LEN = 2,
    WT_FIXED32 = 5
};

struct Field {
    int number = 0;
    int wireType = 0;
    uint64_t varint = 0;
    QByteArray bytes;
    bool hasBytes = false;

    QString asString() const { return hasBytes ? QString::fromUtf8(bytes) : QString(); }
};

// Parse all top-level fields of a protobuf message.
bool parse(const QByteArray& data, QList<Field>* out, QString* error = nullptr);

// ZigZag decode for sint32 fields (MouseEvent.x / MouseEvent.y).
int32_t zigZag32(uint64_t v);

// ZigZag encode for sint32 fields.
uint64_t encodeZigZag32(int32_t v);

uint64_t readVarint(const QByteArray& data, int pos, int* nextPos, bool* ok);

class Writer {
public:
    explicit Writer(int reserve = 256) { m_out.reserve(reserve); }

    Writer& tag(int number, int wireType);
    Writer& varint(int number, uint64_t value);
    Writer& boolField(int number, bool value) { return varint(number, value ? 1 : 0); }
    Writer& string(int number, const QString& value);
    Writer& bytes(int number, const QByteArray& value);
    Writer& message(int number, const Writer& nested);
    Writer& writeVarint(uint64_t v);

    const QByteArray& data() const { return m_out; }
    QByteArray toByteArray() const { return m_out; }

private:
    QByteArray m_out;
};

} // namespace rd

#endif // RD_PROTOBUF_H
