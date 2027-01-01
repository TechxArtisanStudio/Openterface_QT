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

#include "webrtcpage.h"
#include "../globalsetting.h"
#include "fontstyle.h"

#include <QVBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QHBoxLayout>
#include <QPushButton>
#include <QRandomGenerator>
#include <QLoggingCategory>
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_ui_webrtc_page, "opf.ui.webrtc.page")

static const char *kWebRtcBindAny       = "0.0.0.0";
static const char *kWebRtcBindLoopback  = "127.0.0.1";
static const int   kWebRtcBindCustomIdx = 2;

WebRtcPage::WebRtcPage(QWidget *parent)
    : PreferencePageBase(parent)
{
    setupUI();
    initWebRtcSettings();
}

void WebRtcPage::setupUI()
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);

    QLabel *titleLabel = new QLabel(tr("WebRTC Server"));
    titleLabel->setStyleSheet(bigLabelFontSize + " QLabel { font-weight: bold; }");
    mainLayout->addWidget(titleLabel);

    QLabel *descLabel = new QLabel(
        tr("Share the target's screen with any modern browser over WebRTC.\n"
           "Open the URL shown in the connection info in a browser (Chrome, Edge, Firefox) "
           "to view the target and control it with mouse and keyboard."));
    descLabel->setStyleSheet(commentsFontSize);
    descLabel->setWordWrap(true);
    mainLayout->addWidget(descLabel);

    QGroupBox *serverGroup = new QGroupBox(tr("Server Settings"));
    serverGroup->setStyleSheet("QGroupBox { font-weight: bold; }");
    QFormLayout *serverForm = new QFormLayout(serverGroup);

    m_enableCheckBox = new QCheckBox(tr("Start WebRTC server automatically when the application launches"));
    serverForm->addRow(m_enableCheckBox);

    m_portSpin = new QSpinBox();
    m_portSpin->setRange(1, 65535);
    m_portSpin->setToolTip(tr("TCP port for the HTTP signaling/signaling web server (default 8080)."));
    serverForm->addRow(tr("Port:"), m_portSpin);

    m_bindPresetCombo = new QComboBox();
    m_bindPresetCombo->addItem(tr("All interfaces (0.0.0.0)"), kWebRtcBindAny);
    m_bindPresetCombo->addItem(tr("Localhost only (127.0.0.1)"), kWebRtcBindLoopback);
    m_bindPresetCombo->addItem(tr("Custom..."), "custom");
    serverForm->addRow(tr("Bind Address:"), m_bindPresetCombo);

    m_bindCustomLabel = new QLabel(tr("Custom Address:"));
    m_bindCustomEdit = new QLineEdit();
    m_bindCustomEdit->setPlaceholderText("192.168.1.100");
    m_bindCustomEdit->setVisible(false);
    m_bindCustomLabel->setVisible(false);
    serverForm->addRow(m_bindCustomLabel, m_bindCustomEdit);

    QHBoxLayout *tokenLayout = new QHBoxLayout();
    m_tokenEdit = new QLineEdit();
    m_tokenEdit->setPlaceholderText(tr("(empty = generate and keep a random token)"));
    m_tokenEdit->setToolTip(tr("Access token required by the signaling API (append ?token=<token> to the URL). "
                               "Leave empty to generate one automatically; it is then stored in the settings."));
    QPushButton *tokenGenButton = new QPushButton(tr("Generate"));
    connect(tokenGenButton, &QPushButton::clicked, this, [this]() {
        static const QString alphabet = QStringLiteral("ABCDEFGHJKLMNPQRSTUVWXYZ23456789");
        QString token;
        for (int i = 0; i < 8; ++i) {
            token.append(alphabet.at(QRandomGenerator::global()->bounded(alphabet.size())));
        }
        m_tokenEdit->setText(token);
    });
    tokenLayout->addWidget(m_tokenEdit, 1);
    tokenLayout->addWidget(tokenGenButton);
    serverForm->addRow(tr("Access Token:"), tokenLayout);

    m_fpsSpin = new QSpinBox();
    m_fpsSpin->setRange(1, 60);
    m_fpsSpin->setSuffix(" fps");
    serverForm->addRow(tr("Frame Rate:"), m_fpsSpin);

    m_widthSpin = new QSpinBox();
    m_widthSpin->setRange(160, 3840);
    m_widthSpin->setSingleStep(16);
    serverForm->addRow(tr("Video Width:"), m_widthSpin);

    m_heightSpin = new QSpinBox();
    m_heightSpin->setRange(120, 2160);
    m_heightSpin->setSingleStep(8);
    serverForm->addRow(tr("Video Height:"), m_heightSpin);

    m_bitrateSpin = new QSpinBox();
    m_bitrateSpin->setRange(100, 50000);
    m_bitrateSpin->setSingleStep(250);
    m_bitrateSpin->setSuffix(" kbps");
    m_bitrateSpin->setToolTip(tr("Target video bitrate advertised in the SDP (b=AS) and to the encoder."));
    serverForm->addRow(tr("Video Bitrate:"), m_bitrateSpin);

    m_encoderCombo = new QComboBox();
    m_encoderCombo->addItem(tr("Auto (hardware H.264, OpenH264, VP8 fallback)"), "auto");
    m_encoderCombo->addItem(tr("H.264"), "h264");
    m_encoderCombo->addItem(tr("VP8"), "vp8");
    serverForm->addRow(tr("Video Encoder:"), m_encoderCombo);

    m_hwH264CheckBox = new QCheckBox(tr("Prefer Raspberry Pi hardware H.264 encoder (v4l2h264enc)"));
    m_hwH264CheckBox->setToolTip(tr("When enabled and the GStreamer V4L2 H.264 encoder is available, video is encoded in hardware; "
                                    "otherwise OpenH264 (software) or VP8 is used."));
    serverForm->addRow(m_hwH264CheckBox);

    m_stunEdit = new QLineEdit();
    m_stunEdit->setPlaceholderText("stun:stun.l.google.com:19302");
    m_stunEdit->setToolTip(tr("STUN server URL used for ICE candidate gathering (empty disables STUN)."));
    serverForm->addRow(tr("STUN Server:"), m_stunEdit);

    QLabel *hintLabel = new QLabel(tr("Note: browsers must be able to reach this device on the signaling port. "
                                      "The video stream is sent over DTLS-SRTP; mouse/keyboard input arrives over a WebRTC DataChannel."));
    hintLabel->setStyleSheet("color: #666666; font-style: italic;");
    hintLabel->setWordWrap(true);
    serverForm->addRow(hintLabel);

    mainLayout->addWidget(serverGroup);
    mainLayout->addStretch();
    createButtonBar(mainLayout);

    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &WebRtcPage::onBindAddressPresetChanged);
    connect(m_enableCheckBox, &QCheckBox::toggled, this, [this]{ checkDirtyState(); });
    connect(m_portSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindCustomEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_tokenEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_fpsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_widthSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_heightSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_bitrateSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_encoderCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_hwH264CheckBox, &QCheckBox::toggled, this, [this]{ checkDirtyState(); });
    connect(m_stunEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
}

void WebRtcPage::onBindAddressPresetChanged(int index)
{
    const bool custom = (index == kWebRtcBindCustomIdx);
    m_bindCustomEdit->setVisible(custom);
    m_bindCustomLabel->setVisible(custom);
}

void WebRtcPage::initWebRtcSettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    m_enableCheckBox->setChecked(s.getWebRtcEnabled());
    m_portSpin->setValue(s.getWebRtcPort());

    const QString bindAddr = s.getWebRtcBindAddress();
    if (bindAddr == QLatin1String(kWebRtcBindAny)) {
        m_bindPresetCombo->setCurrentIndex(0);
    } else if (bindAddr == QLatin1String(kWebRtcBindLoopback)) {
        m_bindPresetCombo->setCurrentIndex(1);
    } else {
        m_bindPresetCombo->setCurrentIndex(kWebRtcBindCustomIdx);
        m_bindCustomEdit->setText(bindAddr);
    }
    onBindAddressPresetChanged(m_bindPresetCombo->currentIndex());

    m_tokenEdit->setText(s.getWebRtcAccessToken());
    m_fpsSpin->setValue(qBound(1, s.getWebRtcFps(), 60));
    m_widthSpin->setValue(qBound(160, s.getWebRtcWidth(), 3840));
    m_heightSpin->setValue(qBound(120, s.getWebRtcHeight(), 2160));
    m_bitrateSpin->setValue(qBound(100, s.getWebRtcBitrateKbps(), 50000));

    int encIdx = m_encoderCombo->findData(s.getWebRtcEncoder().toLower());
    if (encIdx < 0) encIdx = 0;
    m_encoderCombo->setCurrentIndex(encIdx);
    m_hwH264CheckBox->setChecked(s.getWebRtcHardwareH264());
    m_stunEdit->setText(s.getWebRtcStunServer());

    captureSnapshot();
    clearDirty();
}

void WebRtcPage::applySettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    s.setWebRtcEnabled(m_enableCheckBox->isChecked());
    s.setWebRtcPort(m_portSpin->value());

    QString bindAddr;
    if (m_bindPresetCombo->currentIndex() == kWebRtcBindCustomIdx) {
        bindAddr = m_bindCustomEdit->text().trimmed();
        if (bindAddr.isEmpty()) bindAddr = QLatin1String(kWebRtcBindAny);
    } else {
        bindAddr = m_bindPresetCombo->currentData().toString();
    }
    s.setWebRtcBindAddress(bindAddr);

    s.setWebRtcAccessToken(m_tokenEdit->text());
    s.setWebRtcFps(m_fpsSpin->value());
    s.setWebRtcWidth(m_widthSpin->value());
    s.setWebRtcHeight(m_heightSpin->value());
    s.setWebRtcBitrateKbps(m_bitrateSpin->value());
    s.setWebRtcEncoder(m_encoderCombo->currentData().toString());
    s.setWebRtcHardwareH264(m_hwH264CheckBox->isChecked());
    s.setWebRtcStunServer(m_stunEdit->text());

    qCInfo(log_ui_webrtc_page) << "WebRTC settings saved — enabled:" << m_enableCheckBox->isChecked()
                               << "port:" << m_portSpin->value()
                               << "bind:" << bindAddr
                               << "fps:" << m_fpsSpin->value()
                               << "size:" << m_widthSpin->value() << "x" << m_heightSpin->value()
                               << "bitrateKbps:" << m_bitrateSpin->value()
                               << "encoder:" << m_encoderCombo->currentData().toString()
                               << "hardwareH264:" << m_hwH264CheckBox->isChecked();

    emit webRtcSettingsChanged();
}

void WebRtcPage::captureSnapshot()
{
    m_snap_enableChecked = m_enableCheckBox->isChecked();
    m_snap_port = m_portSpin->value();
    m_snap_bindPresetIndex = m_bindPresetCombo->currentIndex();
    m_snap_bindCustom = m_bindCustomEdit->text();
    m_snap_token = m_tokenEdit->text();
    m_snap_fps = m_fpsSpin->value();
    m_snap_width = m_widthSpin->value();
    m_snap_height = m_heightSpin->value();
    m_snap_bitrate = m_bitrateSpin->value();
    m_snap_encoderIndex = m_encoderCombo->currentIndex();
    m_snap_hwH264 = m_hwH264CheckBox->isChecked();
    m_snap_stun = m_stunEdit->text();
}

void WebRtcPage::revertToSnapshot()
{
    m_enableCheckBox->setChecked(m_snap_enableChecked);
    m_portSpin->setValue(m_snap_port);
    m_bindPresetCombo->setCurrentIndex(m_snap_bindPresetIndex);
    m_bindCustomEdit->setText(m_snap_bindCustom);
    m_tokenEdit->setText(m_snap_token);
    m_fpsSpin->setValue(m_snap_fps);
    m_widthSpin->setValue(m_snap_width);
    m_heightSpin->setValue(m_snap_height);
    m_bitrateSpin->setValue(m_snap_bitrate);
    m_encoderCombo->setCurrentIndex(m_snap_encoderIndex);
    m_hwH264CheckBox->setChecked(m_snap_hwH264);
    m_stunEdit->setText(m_snap_stun);
    onBindAddressPresetChanged(m_snap_bindPresetIndex);
}

bool WebRtcPage::valuesMatchSnapshot() const
{
    return m_enableCheckBox->isChecked() == m_snap_enableChecked
        && m_portSpin->value() == m_snap_port
        && m_bindPresetCombo->currentIndex() == m_snap_bindPresetIndex
        && m_bindCustomEdit->text() == m_snap_bindCustom
        && m_tokenEdit->text() == m_snap_token
        && m_fpsSpin->value() == m_snap_fps
        && m_widthSpin->value() == m_snap_width
        && m_heightSpin->value() == m_snap_height
        && m_bitrateSpin->value() == m_snap_bitrate
        && m_encoderCombo->currentIndex() == m_snap_encoderIndex
        && m_hwH264CheckBox->isChecked() == m_snap_hwH264
        && m_stunEdit->text() == m_snap_stun;
}
