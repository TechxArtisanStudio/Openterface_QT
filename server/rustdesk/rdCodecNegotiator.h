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

#ifndef RD_CODEC_NEGOTIATOR_H
#define RD_CODEC_NEGOTIATOR_H

#include <QList>
#include <QString>
#include <QVector>

// RustDesk video codec negotiation and rate-control helpers (port of the
// Android server's RdCodecNegotiator): a codec is usable only when every
// connected client advertises it in SupportedDecoding and the local server can
// encode it. Preference follows the most frequent client preference; Auto (or
// an unsatisfiable preference) picks H.265 > H.264 > VP8.

namespace rd {

namespace codec {

constexpr int CODEC_NONE = 0;
constexpr int CODEC_VP8 = 1;
constexpr int CODEC_H264 = 2;
constexpr int CODEC_H265 = 3;

// SupportedDecoding.PreferCodec values (message.proto)
constexpr int PREF_AUTO = 0;
constexpr int PREF_VP9 = 1;
constexpr int PREF_H264 = 2;
constexpr int PREF_H265 = 3;
constexpr int PREF_VP8 = 4;
constexpr int PREF_AV1 = 5;

// OptionMessage.ImageQuality enum values (message.proto)
constexpr int QUALITY_NOTSET = 0;
constexpr int QUALITY_LOW = 2;
constexpr int QUALITY_BALANCED = 3;
constexpr int QUALITY_BEST = 4;

constexpr int DEFAULT_GOP_SECONDS = 3;
constexpr int MIN_GOP_SECONDS = 1;
constexpr int MAX_GOP_SECONDS = 10;

int clampGop(int seconds);
double qualityRatio(int quality);
int effectiveQuality(int serverQuality, int clientQuality);
int normalizeQuality(int quality);
QString qualityName(int quality);

struct Client {
    bool hasSupportedDecoding = false;
    bool vp8 = true;
    bool h264 = false;
    bool h265 = false;
    int prefer = PREF_AUTO;

    Client() = default;
    Client(bool hasSupported, bool vp8Ok, bool h264Ok, bool h265Ok, int pref)
        : hasSupportedDecoding(hasSupported), vp8(vp8Ok), h264(h264Ok), h265(h265Ok), prefer(pref) {}

    bool supports(int codecId) const
    {
        switch (codecId) {
        case CODEC_VP8: return vp8;
        case CODEC_H264: return h264;
        case CODEC_H265: return h265;
        default: return false;
        }
    }
};

QVector<int> candidates(const QList<Client>& clients, bool serverVp8, bool serverH264, bool serverH265);
QString codecName(int codecId);
int bitrateFor(int codecId, int width, int height, int quality = QUALITY_BALANCED);
// Encoded size capped to maxW x maxH, aligned down to 16x8.
void encodeSize(int srcW, int srcH, int maxW, int maxH, int* outW, int* outH);

} // namespace codec
} // namespace rd

#endif // RD_CODEC_NEGOTIATOR_H
