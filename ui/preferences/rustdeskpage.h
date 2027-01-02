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

#ifndef RUSTDESKPAGE_H
#define RUSTDESKPAGE_H

#include <QWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QLabel>
#include "preferencepagebase.h"

/**
 * Preferences page for the built-in RustDesk-compatible server.
 *
 * Supports direct-IP access (port 21118) and optional relay registration with
 * an hbbs (ID server) / hbbr (relay server) pair. Authentication follows the
 * official model: optional permanent password plus a 6-digit one-time password
 * generated on every server start.
 */
class RustDeskPage : public PreferencePageBase
{
    Q_OBJECT

public:
    explicit RustDeskPage(QWidget *parent = nullptr);

    void setupUI();
    void initRustDeskSettings();
    void applySettings() override;
    void captureSnapshot() override;
    bool valuesMatchSnapshot() const override;
    void revertToSnapshot() override;

signals:
    void rustDeskSettingsChanged();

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
    QSpinBox  *m_gopSpin;
    QComboBox *m_qualityCombo;
    QComboBox *m_codecCombo;
    QCheckBox *m_hwH264CheckBox;
    QCheckBox *m_relayCheckBox;
    QLineEdit *m_idServerEdit;
    QLineEdit *m_relayServerEdit;
    QLineEdit *m_keyEdit;
    QLineEdit *m_deviceIdEdit;

    bool    m_snap_enableChecked;
    int     m_snap_port;
    int     m_snap_bindPresetIndex;
    QString m_snap_bindCustom;
    QString m_snap_password;
    int     m_snap_fps;
    int     m_snap_gop;
    int     m_snap_qualityIndex;
    int     m_snap_codecIndex;
    bool    m_snap_hwH264;
    bool    m_snap_relay;
    QString m_snap_idServer;
    QString m_snap_relayServer;
    QString m_snap_key;
    QString m_snap_deviceId;
};

#endif // RUSTDESKPAGE_H
