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

#include "rustdeskpage.h"
#include "../globalsetting.h"
#include "fontstyle.h"

#include <QVBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLoggingCategory>
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_ui_rustdesk_page, "opf.ui.rustdesk.page")

static const char *kRdBindAny       = "0.0.0.0";
static const char *kRdBindLoopback  = "127.0.0.1";
static const int   kRdBindCustomIdx = 2;

RustDeskPage::RustDeskPage(QWidget *parent)
    : PreferencePageBase(parent)
{
    setupUI();
    initRustDeskSettings();
}

void RustDeskPage::setupUI()
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);

    QLabel *titleLabel = new QLabel(tr("RustDesk Server"));
    titleLabel->setStyleSheet(bigLabelFontSize + " QLabel { font-weight: bold; }");
    mainLayout->addWidget(titleLabel);

    QLabel *descLabel = new QLabel(
        tr("Share the target's screen and control it with RustDesk-compatible clients.\n"
           "Clients can connect directly by IP:port, or through an ID/relay server (hbbs/hbbr)."));
    descLabel->setStyleSheet(commentsFontSize);
    descLabel->setWordWrap(true);
    mainLayout->addWidget(descLabel);

    QGroupBox *serverGroup = new QGroupBox(tr("Server Settings"));
    serverGroup->setStyleSheet("QGroupBox { font-weight: bold; }");
    QFormLayout *serverForm = new QFormLayout(serverGroup);

    m_enableCheckBox = new QCheckBox(tr("Start RustDesk server automatically when the application launches"));
    serverForm->addRow(m_enableCheckBox);

    m_portSpin = new QSpinBox();
    m_portSpin->setRange(1, 65535);
    m_portSpin->setToolTip(tr("TCP port for direct-IP connections (RustDesk uses 21118 for direct IP access)."));
    serverForm->addRow(tr("Port:"), m_portSpin);

    m_bindPresetCombo = new QComboBox();
    m_bindPresetCombo->addItem(tr("All interfaces (0.0.0.0)"), kRdBindAny);
    m_bindPresetCombo->addItem(tr("Localhost only (127.0.0.1)"), kRdBindLoopback);
    m_bindPresetCombo->addItem(tr("Custom..."), "custom");
    serverForm->addRow(tr("Bind Address:"), m_bindPresetCombo);

    m_bindCustomLabel = new QLabel(tr("Custom Address:"));
    m_bindCustomEdit = new QLineEdit();
    m_bindCustomEdit->setPlaceholderText("192.168.1.100");
    m_bindCustomEdit->setVisible(false);
    m_bindCustomLabel->setVisible(false);
    serverForm->addRow(m_bindCustomLabel, m_bindCustomEdit);

    m_passwordEdit = new QLineEdit();
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_passwordEdit->setPlaceholderText(tr("(empty = one-time password only)"));
    m_passwordEdit->setToolTip(tr("Permanent password. Leave empty to allow access with the rotating 6-digit one-time password only."));
    serverForm->addRow(tr("Permanent Password:"), m_passwordEdit);

    m_fpsSpin = new QSpinBox();
    m_fpsSpin->setRange(1, 60);
    m_fpsSpin->setSuffix(" fps");
    serverForm->addRow(tr("Frame Rate:"), m_fpsSpin);

    m_gopSpin = new QSpinBox();
    m_gopSpin->setRange(1, 10);
    m_gopSpin->setSuffix(" s");
    m_gopSpin->setToolTip(tr("Keyframe interval in seconds."));
    serverForm->addRow(tr("Keyframe Interval:"), m_gopSpin);

    m_qualityCombo = new QComboBox();
    m_qualityCombo->addItem(tr("Low"), "low");
    m_qualityCombo->addItem(tr("Balanced"), "balanced");
    m_qualityCombo->addItem(tr("Best"), "best");
    serverForm->addRow(tr("Image Quality:"), m_qualityCombo);

    m_codecCombo = new QComboBox();
    m_codecCombo->addItem(tr("Auto (H.265 / H.264 / VP8)"), "auto");
    m_codecCombo->addItem(tr("H.264"), "h264");
    m_codecCombo->addItem(tr("H.265"), "h265");
    m_codecCombo->addItem(tr("VP8"), "vp8");
    serverForm->addRow(tr("Video Codec:"), m_codecCombo);

    m_hwH264CheckBox = new QCheckBox(tr("Prefer Raspberry Pi hardware H.264 encoder (v4l2h264enc)"));
    m_hwH264CheckBox->setToolTip(tr("When enabled and the GStreamer V4L2 H.264 encoder is available, H.264 video is encoded in hardware; "
                                    "otherwise OpenH264 (software) is used."));
    serverForm->addRow(m_hwH264CheckBox);

    QGroupBox *relayGroup = new QGroupBox(tr("Relay / ID Server (hbbs + hbbr)"));
    relayGroup->setStyleSheet("QGroupBox { font-weight: bold; }");
    QFormLayout *relayForm = new QFormLayout(relayGroup);

    m_relayCheckBox = new QCheckBox(tr("Register with an ID server so clients can connect by ID (relay mode)"));
    relayForm->addRow(m_relayCheckBox);

    m_idServerEdit = new QLineEdit();
    m_idServerEdit->setPlaceholderText("host or host:21116");
    m_idServerEdit->setToolTip(tr("hbbs address (UDP/TCP port 21116 by default)."));
    relayForm->addRow(tr("ID Server:"), m_idServerEdit);

    m_relayServerEdit = new QLineEdit();
    m_relayServerEdit->setPlaceholderText(tr("(empty = derived from ID server, port 21117)"));
    m_relayServerEdit->setToolTip(tr("hbbr address used for relaying media when direct connection is not possible."));
    relayForm->addRow(tr("Relay Server:"), m_relayServerEdit);

    m_keyEdit = new QLineEdit();
    m_keyEdit->setPlaceholderText(tr("(optional) public key of the ID/relay server"));
    relayForm->addRow(tr("Server Key:"), m_keyEdit);

    m_deviceIdEdit = new QLineEdit();
    m_deviceIdEdit->setPlaceholderText(tr("(auto-generated 9-digit ID)"));
    m_deviceIdEdit->setToolTip(tr("Device ID shown in RustDesk clients. Leave empty to keep the generated ID."));
    relayForm->addRow(tr("Device ID:"), m_deviceIdEdit);

    QLabel *hintLabel = new QLabel(tr("Note: the 6-digit one-time password is shown by the server status (MCP server_status / connection info) "
                                      "and rotates after every successful login that uses it."));
    hintLabel->setStyleSheet("color: #666666; font-style: italic;");
    hintLabel->setWordWrap(true);
    relayForm->addRow(hintLabel);

    mainLayout->addWidget(serverGroup);
    mainLayout->addWidget(relayGroup);
    mainLayout->addStretch();
    createButtonBar(mainLayout);

    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &RustDeskPage::onBindAddressPresetChanged);
    connect(m_enableCheckBox, &QCheckBox::toggled, this, [this]{ checkDirtyState(); });
    connect(m_portSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindCustomEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_passwordEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_fpsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_gopSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_qualityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_codecCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_hwH264CheckBox, &QCheckBox::toggled, this, [this]{ checkDirtyState(); });
    connect(m_relayCheckBox, &QCheckBox::toggled, this, [this](bool){ checkDirtyState(); });
    connect(m_idServerEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_relayServerEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_keyEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_deviceIdEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
}

void RustDeskPage::onBindAddressPresetChanged(int index)
{
    const bool custom = (index == kRdBindCustomIdx);
    m_bindCustomEdit->setVisible(custom);
    m_bindCustomLabel->setVisible(custom);
}

void RustDeskPage::initRustDeskSettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    m_enableCheckBox->setChecked(s.getRustDeskEnabled());
    m_portSpin->setValue(s.getRustDeskPort());

    const QString bindAddr = s.getRustDeskBindAddress();
    if (bindAddr == QLatin1String(kRdBindAny)) {
        m_bindPresetCombo->setCurrentIndex(0);
    } else if (bindAddr == QLatin1String(kRdBindLoopback)) {
        m_bindPresetCombo->setCurrentIndex(1);
    } else {
        m_bindPresetCombo->setCurrentIndex(kRdBindCustomIdx);
        m_bindCustomEdit->setText(bindAddr);
    }
    onBindAddressPresetChanged(m_bindPresetCombo->currentIndex());

    m_passwordEdit->setText(s.getRustDeskPassword());
    m_fpsSpin->setValue(qBound(1, s.getRustDeskFps(), 60));
    m_gopSpin->setValue(qBound(1, s.getRustDeskGopSeconds(), 10));

    int qIdx = m_qualityCombo->findData(s.getRustDeskQuality().toLower());
    if (qIdx < 0) qIdx = 1;
    m_qualityCombo->setCurrentIndex(qIdx);

    int cIdx = m_codecCombo->findData(s.getRustDeskCodec().toLower());
    if (cIdx < 0) cIdx = 0;
    m_codecCombo->setCurrentIndex(cIdx);

    m_hwH264CheckBox->setChecked(s.getRustDeskHardwareH264());

    m_relayCheckBox->setChecked(s.getRustDeskRelayEnabled());
    m_idServerEdit->setText(s.getRustDeskIdServer());
    m_relayServerEdit->setText(s.getRustDeskRelayServer());
    m_keyEdit->setText(s.getRustDeskKey());
    m_deviceIdEdit->setText(s.getRustDeskDeviceId());

    captureSnapshot();
    clearDirty();
}

void RustDeskPage::applySettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    s.setRustDeskEnabled(m_enableCheckBox->isChecked());
    s.setRustDeskPort(m_portSpin->value());

    QString bindAddr;
    if (m_bindPresetCombo->currentIndex() == kRdBindCustomIdx) {
        bindAddr = m_bindCustomEdit->text().trimmed();
        if (bindAddr.isEmpty()) bindAddr = QLatin1String(kRdBindAny);
    } else {
        bindAddr = m_bindPresetCombo->currentData().toString();
    }
    s.setRustDeskBindAddress(bindAddr);

    s.setRustDeskPassword(m_passwordEdit->text());
    s.setRustDeskFps(m_fpsSpin->value());
    s.setRustDeskGopSeconds(m_gopSpin->value());
    s.setRustDeskQuality(m_qualityCombo->currentData().toString());
    s.setRustDeskCodec(m_codecCombo->currentData().toString());
    s.setRustDeskHardwareH264(m_hwH264CheckBox->isChecked());
    s.setRustDeskRelayEnabled(m_relayCheckBox->isChecked());
    s.setRustDeskIdServer(m_idServerEdit->text());
    s.setRustDeskRelayServer(m_relayServerEdit->text());
    s.setRustDeskKey(m_keyEdit->text());
    s.setRustDeskDeviceId(m_deviceIdEdit->text());

    qCInfo(log_ui_rustdesk_page) << "RustDesk settings saved — enabled:" << m_enableCheckBox->isChecked()
                                 << "port:" << m_portSpin->value()
                                 << "bind:" << bindAddr
                                 << "fps:" << m_fpsSpin->value()
                                 << "gop:" << m_gopSpin->value()
                                 << "quality:" << m_qualityCombo->currentData().toString()
                                 << "codec:" << m_codecCombo->currentData().toString()
                                 << "hardwareH264:" << m_hwH264CheckBox->isChecked()
                                 << "relay:" << m_relayCheckBox->isChecked()
                                 << "idServer:" << m_idServerEdit->text();

    emit rustDeskSettingsChanged();
}

void RustDeskPage::captureSnapshot()
{
    m_snap_enableChecked = m_enableCheckBox->isChecked();
    m_snap_port = m_portSpin->value();
    m_snap_bindPresetIndex = m_bindPresetCombo->currentIndex();
    m_snap_bindCustom = m_bindCustomEdit->text();
    m_snap_password = m_passwordEdit->text();
    m_snap_fps = m_fpsSpin->value();
    m_snap_gop = m_gopSpin->value();
    m_snap_qualityIndex = m_qualityCombo->currentIndex();
    m_snap_codecIndex = m_codecCombo->currentIndex();
    m_snap_hwH264 = m_hwH264CheckBox->isChecked();
    m_snap_relay = m_relayCheckBox->isChecked();
    m_snap_idServer = m_idServerEdit->text();
    m_snap_relayServer = m_relayServerEdit->text();
    m_snap_key = m_keyEdit->text();
    m_snap_deviceId = m_deviceIdEdit->text();
}

void RustDeskPage::revertToSnapshot()
{
    m_enableCheckBox->setChecked(m_snap_enableChecked);
    m_portSpin->setValue(m_snap_port);
    m_bindPresetCombo->setCurrentIndex(m_snap_bindPresetIndex);
    m_bindCustomEdit->setText(m_snap_bindCustom);
    m_passwordEdit->setText(m_snap_password);
    m_fpsSpin->setValue(m_snap_fps);
    m_gopSpin->setValue(m_snap_gop);
    m_qualityCombo->setCurrentIndex(m_snap_qualityIndex);
    m_codecCombo->setCurrentIndex(m_snap_codecIndex);
    m_hwH264CheckBox->setChecked(m_snap_hwH264);
    m_relayCheckBox->setChecked(m_snap_relay);
    m_idServerEdit->setText(m_snap_idServer);
    m_relayServerEdit->setText(m_snap_relayServer);
    m_keyEdit->setText(m_snap_key);
    m_deviceIdEdit->setText(m_snap_deviceId);
    onBindAddressPresetChanged(m_snap_bindPresetIndex);
}

bool RustDeskPage::valuesMatchSnapshot() const
{
    return m_enableCheckBox->isChecked() == m_snap_enableChecked
        && m_portSpin->value() == m_snap_port
        && m_bindPresetCombo->currentIndex() == m_snap_bindPresetIndex
        && m_bindCustomEdit->text() == m_snap_bindCustom
        && m_passwordEdit->text() == m_snap_password
        && m_fpsSpin->value() == m_snap_fps
        && m_gopSpin->value() == m_snap_gop
        && m_qualityCombo->currentIndex() == m_snap_qualityIndex
        && m_codecCombo->currentIndex() == m_snap_codecIndex
        && m_hwH264CheckBox->isChecked() == m_snap_hwH264
        && m_relayCheckBox->isChecked() == m_snap_relay
        && m_idServerEdit->text() == m_snap_idServer
        && m_relayServerEdit->text() == m_snap_relayServer
        && m_keyEdit->text() == m_snap_key
        && m_deviceIdEdit->text() == m_snap_deviceId;
}
