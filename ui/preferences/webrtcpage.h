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

#ifndef WEBRTCPAGE_H
#define WEBRTCPAGE_H

#include <QWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QLabel>
#include "preferencepagebase.h"

/**
 * Preferences page for the built-in WebRTC server.
 *
 * The server exposes the target screen to any browser supporting WebRTC
 * (H.264/VP8 video + DataChannel for mouse/keyboard input) through a small
 * HTTP signaling endpoint compatible with the Openterface web client.
 */
class WebRtcPage : public PreferencePageBase
{
    Q_OBJECT

public:
    explicit WebRtcPage(QWidget *parent = nullptr);

    void setupUI();
    void initWebRtcSettings();
    void applySettings() override;
    void captureSnapshot() override;
    bool valuesMatchSnapshot() const override;
    void revertToSnapshot() override;

signals:
    void webRtcSettingsChanged();

private slots:
    void onBindAddressPresetChanged(int index);

private:
    QCheckBox *m_enableCheckBox;
    QSpinBox  *m_portSpin;
    QComboBox *m_bindPresetCombo;
    QLineEdit *m_bindCustomEdit;
    QLabel    *m_bindCustomLabel;
    QLineEdit *m_tokenEdit;
    QSpinBox  *m_fpsSpin;
    QSpinBox  *m_widthSpin;
    QSpinBox  *m_heightSpin;
    QSpinBox  *m_bitrateSpin;
    QComboBox *m_encoderCombo;
    QCheckBox *m_hwH264CheckBox;
    QLineEdit *m_stunEdit;

    bool    m_snap_enableChecked;
    int     m_snap_port;
    int     m_snap_bindPresetIndex;
    QString m_snap_bindCustom;
    QString m_snap_token;
    int     m_snap_fps;
    int     m_snap_width;
    int     m_snap_height;
    int     m_snap_bitrate;
    int     m_snap_encoderIndex;
    bool    m_snap_hwH264;
    QString m_snap_stun;
};

#endif // WEBRTCPAGE_H
