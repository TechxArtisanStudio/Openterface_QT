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

#include "rdProtobuf.h"

namespace rd {

uint64_t readVarint(const QByteArray& data, int pos, int* nextPos, bool* ok)
{
    uint64_t result = 0;
    int shift = 0;
    const int n = data.size();
    const uint8_t* p = reinterpret_cast<const uint8_t*>(data.constData());
    for (int i = 0; i < 10; ++i) {
        if (pos + i >= n) {
            if (ok) *ok = false;
            if (nextPos) *nextPos = pos;
            return 0;
        }
        const uint8_t b = p[pos + i];
        result |= (uint64_t)(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            if (ok) *ok = true;
            if (nextPos) *nextPos = pos + i + 1;
            return result;
        }
        shift += 7;
    }
    if (ok) *ok = false;
    if (nextPos) *nextPos = pos;
    return 0;
}

bool parse(const QByteArray& data, QList<Field>* out, QString* error)
{
    if (!out) return false;
    out->clear();
    int pos = 0;
    const int n = data.size();
    bool ok = true;
    while (pos < n) {
        int next = pos;
        const uint64_t tag = readVarint(data, pos, &next, &ok);
        if (!ok) { if (error) *error = QStringLiteral("truncated varint"); return false; }
        pos = next;
        const int number = (int)(tag >> 3);
        const int wireType = (int)(tag & 7);
        if (number <= 0) {
            if (error) *error = QStringLiteral("invalid protobuf field number %1").arg(number);
            return false;
        }
        Field f;
        f.number = number;
        f.wireType = wireType;
        switch (wireType) {
        case WT_VARINT: {
            const uint64_t v = readVarint(data, pos, &next, &ok);
            if (!ok) { if (error) *error = QStringLiteral("truncated varint"); return false; }
            pos = next;
            f.varint = v;
            break;
        }
        case WT_LEN: {
            const uint64_t len64 = readVarint(data, pos, &next, &ok);
            if (!ok) { if (error) *error = QStringLiteral("truncated length"); return false; }
            pos = next;
            if (len64 > (uint64_t)(n - pos)) {
                if (error) *error = QStringLiteral("invalid protobuf length %1").arg(len64);
                return false;
            }
            const int len = (int)len64;
            f.bytes = data.mid(pos, len);
            f.hasBytes = true;
            pos += len;
            break;
        }
        case WT_FIXED64: {
            if (pos + 8 > n) { if (error) *error = QStringLiteral("truncated fixed64"); return false; }
            f.bytes = data.mid(pos, 8);
            f.hasBytes = true;
            pos += 8;
            break;
        }
        case WT_FIXED32: {
            if (pos + 4 > n) { if (error) *error = QStringLiteral("truncated fixed32"); return false; }
            f.bytes = data.mid(pos, 4);
            f.hasBytes = true;
            pos += 4;
            break;
        }
        default:
            if (error) *error = QStringLiteral("unsupported protobuf wire type %1").arg(wireType);
            return false;
        }
        out->append(f);
    }
    return true;
}

int32_t zigZag32(uint64_t v)
{
    const uint32_t x = (uint32_t)v;
    return (int32_t)((x >> 1) ^ (uint32_t)(-(int32_t)(x & 1u)));
}

uint64_t encodeZigZag32(int32_t v)
{
    const uint32_t u = (uint32_t)v;
    return (uint64_t)((u << 1) ^ (uint32_t)(v >> 31));
}

Writer& Writer::tag(int number, int wireType)
{
    return writeVarint(((uint64_t)number << 3) | (uint64_t)wireType);
}

Writer& Writer::varint(int number, uint64_t value)
{
    tag(number, WT_VARINT);
    return writeVarint(value);
}

Writer& Writer::string(int number, const QString& value)
{
    return bytes(number, value.toUtf8());
}

Writer& Writer::bytes(int number, const QByteArray& value)
{
    tag(number, WT_LEN);
    writeVarint((uint64_t)value.size());
    if (!value.isEmpty()) m_out.append(value);
    return *this;
}

Writer& Writer::message(int number, const Writer& nested)
{
    return bytes(number, nested.data());
}

Writer& Writer::writeVarint(uint64_t v)
{
    char buf[10];
    int n = 0;
    while (v & ~0x7FULL) {
        buf[n++] = (char)((v & 0x7F) | 0x80);
        v >>= 7;
    }
    buf[n++] = (char)v;
    m_out.append(buf, n);
    return *this;
}

} // namespace rd
