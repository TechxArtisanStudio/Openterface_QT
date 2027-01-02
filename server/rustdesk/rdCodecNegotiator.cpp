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

#include "rdCodecNegotiator.h"

#include <QMap>
#include <cmath>
#include <algorithm>

namespace rd {
namespace codec {

int clampGop(int seconds)
{
    if (seconds < MIN_GOP_SECONDS) return MIN_GOP_SECONDS;
    if (seconds > MAX_GOP_SECONDS) return MAX_GOP_SECONDS;
    return seconds;
}

double qualityRatio(int quality)
{
    switch (quality) {
    case QUALITY_LOW: return 0.5;
    case QUALITY_BEST: return 1.5;
    case QUALITY_BALANCED:
    default: return 0.67;
    }
}

int normalizeQuality(int quality)
{
    if (quality == QUALITY_LOW || quality == QUALITY_BEST) return quality;
    return QUALITY_BALANCED;
}

int effectiveQuality(int serverQuality, int clientQuality)
{
    if (clientQuality == QUALITY_LOW || clientQuality == QUALITY_BALANCED || clientQuality == QUALITY_BEST) {
        return clientQuality;
    }
    return normalizeQuality(serverQuality);
}

QString qualityName(int quality)
{
    switch (quality) {
    case QUALITY_LOW: return QStringLiteral("Low");
    case QUALITY_BEST: return QStringLiteral("Best");
    default: return QStringLiteral("Balanced");
    }
}

namespace {

void addUnique(QVector<int>& list, int codecId)
{
    if (!list.contains(codecId)) list.append(codecId);
}

int majorityPreference(const QList<Client>& clients)
{
    QMap<int, int> counts;
    QList<int> order;
    for (const Client& c : clients) {
        int p = c.prefer;
        // Codecs this server never encodes fall back to Auto preference.
        if (p == PREF_VP9 || p == PREF_AV1) p = PREF_AUTO;
        if (!counts.contains(p)) order.append(p);
        counts[p] += 1;
    }
    int best = PREF_AUTO;
    int bestCount = -1;
    for (int p : order) {
        if (counts.value(p) > bestCount) {
            best = p;
            bestCount = counts.value(p);
        }
    }
    return best;
}

} // namespace

QVector<int> candidates(const QList<Client>& clients, bool serverVp8, bool serverH264, bool serverH265)
{
    QVector<int> out;
    if (clients.isEmpty()) return out;
    bool commonVp8 = serverVp8;
    bool commonH264 = serverH264;
    bool commonH265 = serverH265;
    for (const Client& c : clients) {
        commonVp8 = commonVp8 && c.vp8;
        commonH264 = commonH264 && c.h264;
        commonH265 = commonH265 && c.h265;
    }

    const int pref = majorityPreference(clients);
    if (pref == PREF_VP8 && commonVp8) addUnique(out, CODEC_VP8);
    else if (pref == PREF_H264 && commonH264) addUnique(out, CODEC_H264);
    else if (pref == PREF_H265 && commonH265) addUnique(out, CODEC_H265);

    // Auto order: H.265 > H.264 > VP8.
    if (commonH265) addUnique(out, CODEC_H265);
    if (commonH264) addUnique(out, CODEC_H264);
    if (commonVp8) addUnique(out, CODEC_VP8);
    return out;
}

QString codecName(int codecId)
{
    switch (codecId) {
    case CODEC_VP8: return QStringLiteral("VP8");
    case CODEC_H264: return QStringLiteral("H.264");
    case CODEC_H265: return QStringLiteral("H.265");
    default: return QStringLiteral("None");
    }
}

int bitrateFor(int codecId, int width, int height, int quality)
{
    double scale = ((double)width * (double)height) / (1920.0 * 1080.0);
    if (scale < 0.25) scale = 0.25;
    if (scale > 1.5) scale = 1.5;
    int base;
    int max;
    switch (codecId) {
    case CODEC_H265:
        base = 2600000;
        max = 8000000;
        break;
    case CODEC_H264:
        base = 2600000;
        max = 9000000;
        break;
    case CODEC_VP8:
    default:
        base = 2600000;
        max = 8000000;
        break;
    }
    const double q = qualityRatio(effectiveQuality(QUALITY_BALANCED, quality)) / qualityRatio(QUALITY_BALANCED);
    int br = (int)std::lround(base * scale * q);
    if (br < 600000) br = 600000;
    if (br > max) br = max;
    return br;
}

void encodeSize(int srcW, int srcH, int maxW, int maxH, int* outW, int* outH)
{
    int w = std::min(srcW, maxW);
    int h = std::min(srcH, maxH);
    w = std::max(16, (w / 16) * 16);
    h = std::max(8, (h / 8) * 8);
    if (outW) *outW = w;
    if (outH) *outH = h;
}

} // namespace codec
} // namespace rd
