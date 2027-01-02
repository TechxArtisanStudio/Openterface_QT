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

#include "rdMessages.h"
#include "rdProtobuf.h"
#include "rdCodecNegotiator.h"
#include "rdCrypto.h"

namespace rd {
namespace msg {

namespace {

void parseSupportedDecoding(const QByteArray& bytes, Incoming* m)
{
    bool vp8 = false;
    bool h264 = false;
    bool h265 = false;
    int prefer = codec::PREF_AUTO;
    QList<Field> fields;
    if (!rd::parse(bytes, &fields)) return;
    for (const Field& sd : fields) {
        if (sd.wireType != WT_VARINT) continue;
        switch (sd.number) {
        case 2: h264 = sd.varint != 0; break;
        case 3: h265 = sd.varint != 0; break;
        case 4: prefer = (int)sd.varint; break;
        case 5: vp8 = sd.varint != 0; break;
        default: break;
        }
    }
    m->hasSupportedDecoding = true;
    m->vp8DecodingSupported = vp8;
    m->h264DecodingSupported = h264;
    m->h265DecodingSupported = h265;
    m->codecPreference = prefer;
}

void parseOptionMessage(const QByteArray& bytes, Incoming* m)
{
    QList<Field> fields;
    if (!rd::parse(bytes, &fields)) return;
    for (const Field& o : fields) {
        if (o.number == 1 && o.wireType == WT_VARINT) {
            m->hasImageQuality = true;
            m->imageQuality = (int)o.varint;
            continue;
        }
        if (o.number != 10 || o.wireType != WT_LEN) continue;
        parseSupportedDecoding(o.bytes, m);
    }
}

} // namespace

bool parse(const QByteArray& data, Incoming* m)
{
    if (!m) return false;
    *m = Incoming();
    m->raw = data;
    QList<Field> fields;
    if (!rd::parse(data, &fields)) return false;
    for (const Field& f : fields) {
        if (f.wireType != WT_LEN || !f.hasBytes) continue;
        switch (f.number) {
        case U_HASH: {
            m->type = U_HASH;
            QList<Field> hs;
            if (!rd::parse(f.bytes, &hs)) return true;
            for (const Field& h : hs) {
                if (h.number == 1) m->salt = h.asString();
                else if (h.number == 2) m->challenge = h.asString();
            }
            break;
        }
        case U_LOGIN_REQUEST: {
            m->type = U_LOGIN_REQUEST;
            QList<Field> lrs;
            if (!rd::parse(f.bytes, &lrs)) return true;
            for (const Field& lr : lrs) {
                switch (lr.number) {
                case 1: m->username = lr.asString(); break;
                case 2: m->password = lr.bytes; break;
                case 5: m->myName = lr.asString(); break;
                case 6:
                    if (lr.wireType == WT_LEN) parseOptionMessage(lr.bytes, m);
                    break;
                case 11: m->version = lr.asString(); break;
                case 13: m->myPlatform = lr.asString(); break;
                default: break;
                }
            }
            break;
        }
        case U_MOUSE_EVENT: {
            m->type = U_MOUSE_EVENT;
            QList<Field> mes;
            if (!rd::parse(f.bytes, &mes)) return true;
            for (const Field& me : mes) {
                switch (me.number) {
                case 1: m->mouseMask = (int)me.varint; break;
                case 2: m->mouseX = zigZag32(me.varint); break;
                case 3: m->mouseY = zigZag32(me.varint); break;
                case 4: m->modifiers.append((int)me.varint); break;
                default: break;
                }
            }
            break;
        }
        case U_KEY_EVENT: {
            m->type = U_KEY_EVENT;
            QList<Field> kes;
            if (!rd::parse(f.bytes, &kes)) return true;
            for (const Field& ke : kes) {
                switch (ke.number) {
                case 1: m->keyDown = ke.varint != 0; break;
                case 2: m->keyPress = ke.varint != 0; break;
                case 3: case 4: case 5: case 6: case 7:
                    m->keyUnionType = ke.number;
                    if (ke.wireType == WT_VARINT) m->keyValue = ke.varint;
                    else if (ke.wireType == WT_LEN) m->keyText = ke.asString();
                    break;
                case 8: m->modifiers.append((int)ke.varint); break;
                case 9: m->keyMode = (int)ke.varint; break;
                default: break;
                }
            }
            break;
        }
        case U_TEST_DELAY: {
            m->type = U_TEST_DELAY;
            QList<Field> tds;
            if (!rd::parse(f.bytes, &tds)) return true;
            for (const Field& td : tds) {
                switch (td.number) {
                case 1: m->testDelayTime = td.varint; break;
                case 2: m->testDelayFromClient = td.varint != 0; break;
                case 3: m->testDelayLast = td.varint; break;
                case 4: m->testDelayTargetBitrate = td.varint; break;
                default: break;
                }
            }
            break;
        }
        case U_MISC: {
            m->type = U_MISC;
            QList<Field> mis;
            if (!rd::parse(f.bytes, &mis)) return true;
            for (const Field& mi : mis) {
                switch (mi.number) {
                case 7: case 9: case 10: case 28: case 34:
                    m->miscUnionType = mi.number;
                    if (mi.wireType == WT_VARINT) {
                        m->miscRefreshVideo = mi.varint != 0;
                    } else if (mi.number == 9) {
                        m->miscCloseReason = mi.asString();
                    } else if (mi.number == 7 && mi.wireType == WT_LEN) {
                        parseOptionMessage(mi.bytes, m);
                    }
                    break;
                default: break;
                }
            }
            break;
        }
        default:
            if (m->type == 0) m->type = f.number;
            break;
        }
    }
    return true;
}

QByteArray encodeHash(const QString& salt, const QString& challenge)
{
    Writer h;
    h.string(1, salt).string(2, challenge);
    Writer w;
    w.message(U_HASH, h);
    return w.toByteArray();
}

QByteArray encodeLoginError(const QString& error)
{
    Writer lr;
    lr.string(1, error);
    Writer w;
    w.message(U_LOGIN_RESPONSE, lr);
    return w.toByteArray();
}

QByteArray encodeMessageBox(const QString& msgtype, const QString& title, const QString& text)
{
    Writer mb;
    mb.string(1, msgtype).string(2, title).string(3, text);
    Writer w;
    w.message(U_MESSAGE_BOX, mb);
    return w.toByteArray();
}

QByteArray encodeLoginSuccess(int width, int height, const QString& hostname,
                              bool supportVp8, bool supportH264, bool supportH265)
{
    Writer display;
    display.varint(1, encodeZigZag32(0))
           .varint(2, encodeZigZag32(0))
           .varint(3, (uint64_t)width)
           .varint(4, (uint64_t)height)
           .string(5, QStringLiteral("Display 1"))
           .boolField(6, true);

    Writer encoding;
    if (supportH264) encoding.boolField(1, true);
    if (supportH265) encoding.boolField(2, true);
    if (supportVp8) encoding.boolField(3, true);

    Writer pi;
    pi.string(1, QStringLiteral("openterface"))
      .string(2, hostname)
      .string(3, QStringLiteral("Windows"))
      .message(4, display)
      .varint(5, 0)
      .boolField(6, false)
      .string(7, QStringLiteral("1.4.6"))
      .message(10, encoding);

    Writer lr;
    lr.message(2, pi);
    Writer w;
    w.message(U_LOGIN_RESPONSE, lr);
    return w.toByteArray();
}

QByteArray encodeVideoFrame(int codecId, const QByteArray& data, bool key, uint64_t ptsMs)
{
    int unionField;
    switch (codecId) {
    case codec::CODEC_H264: unionField = 10; break; // h264s
    case codec::CODEC_H265: unionField = 11; break; // h265s
    case codec::CODEC_VP8: unionField = 12; break;  // vp8s
    default: return QByteArray();
    }
    Writer frame;
    frame.bytes(1, data).boolField(2, key).varint(3, ptsMs);
    Writer frames;
    frames.message(1, frame);
    Writer vf;
    vf.message(unionField, frames).varint(14, 0);
    Writer w;
    w.message(U_VIDEO_FRAME, vf);
    return w.toByteArray();
}

QByteArray encodeTestDelay(uint64_t time, bool fromClient, uint64_t lastDelay, uint64_t targetBitrate)
{
    Writer td;
    td.varint(1, time).boolField(2, fromClient).varint(3, lastDelay).varint(4, targetBitrate);
    Writer w;
    w.message(U_TEST_DELAY, td);
    return w.toByteArray();
}

QByteArray encodeSignedIdMessage(const QString& id, const QByteArray& boxPk, const QByteArray& signSeed)
{
    Writer idPk;
    idPk.string(1, id).bytes(2, boxPk);
    const QByteArray idPkBytes = idPk.toByteArray();
    const QByteArray sig = crypto::ed25519Sign(signSeed, idPkBytes);
    const QByteArray signedMsg = crypto::concat(sig, idPkBytes);
    Writer signedId;
    signedId.bytes(1, signedMsg);
    Writer w;
    w.message(U_SIGNED_ID, signedId);
    return w.toByteArray();
}

QByteArray encodePublicKeyMessage(const QByteArray& asymmetricValue, const QByteArray& symmetricValue)
{
    Writer pk;
    if (!asymmetricValue.isEmpty()) pk.bytes(1, asymmetricValue);
    if (!symmetricValue.isEmpty()) pk.bytes(2, symmetricValue);
    Writer w;
    w.message(U_PUBLIC_KEY, pk);
    return w.toByteArray();
}

} // namespace msg
} // namespace rd
