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

#ifndef VNCPAGE_H
#define VNCPAGE_H

#include <QWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QGroupBox>
#include <QLabel>
#include "preferencepagebase.h"

/**
 * Preferences page for the built-in VNC (RFB) server.
 *
 * Configures: auto-start on launch, port, bind address, password (empty = no
 * authentication), frame rate, encoding preference, and the Raspberry Pi
 * hardware video path (JPEG encoder for VNC Tight/JPEG updates and MJPEG
 * decoder for captured camera frames).  applySettings() stores the values in
 * GlobalSetting and emits vncSettingsChanged() so MainWindow can restart the
 * server with the new configuration.
 */
class VncPage : public PreferencePageBase
{
    Q_OBJECT

public:
    explicit VncPage(QWidget *parent = nullptr);

    void setupUI();
    void initVncSettings();
    void applySettings() override;
    void captureSnapshot() override;
    bool valuesMatchSnapshot() const override;
    void revertToSnapshot() override;

signals:
    void vncSettingsChanged();

private slots:
    void onBindAddressPresetChanged(int index);

private:
    QCheckBox *m_enableCheckBox;
    QSpinBox  *m_portSpin;
    QComboBox *m_bindPresetCombo;
    QLineEdit *m_bindCustomEdit;
    QLabel    *m_bindCustomLabel;
    QLineEdit *m_passwordEdit;
    QSpinBox  *m_fpsSpin;
    QComboBox *m_encodingCombo;
    QCheckBox *m_hwJpegCheckBox;
    QSpinBox  *m_jpegQualitySpin;
    QComboBox *m_mjpegDecoderCombo;

    // Snapshot
    bool    m_snap_enableChecked;
    int     m_snap_port;
    int     m_snap_bindPresetIndex;
    QString m_snap_bindCustom;
    QString m_snap_password;
    int     m_snap_fps;
    int     m_snap_encodingIndex;
    bool    m_snap_hwJpeg;
    int     m_snap_jpegQuality;
    int     m_snap_mjpegDecoderIndex;
};

#endif // VNCPAGE_H
