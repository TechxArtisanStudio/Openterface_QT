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

#include "vncpage.h"
#include "../globalsetting.h"
#include "fontstyle.h"

#include <QVBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLoggingCategory>
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_ui_vnc_page, "opf.ui.vnc.page")

static const char *kVncBindAny       = "0.0.0.0";
static const char *kVncBindLoopback  = "127.0.0.1";
static const int   kVncBindCustomIdx = 2;

VncPage::VncPage(QWidget *parent)
    : PreferencePageBase(parent)
{
    setupUI();
    initVncSettings();
}

void VncPage::setupUI()
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);

    QLabel *titleLabel = new QLabel(tr("VNC Server"));
    titleLabel->setStyleSheet(bigLabelFontSize + " QLabel { font-weight: bold; }");
    mainLayout->addWidget(titleLabel);

    QLabel *descLabel = new QLabel(
        tr("Share the target's screen over VNC (RFB 3.8).\n"
           "VNC clients can view the target video and control it with their mouse and keyboard."));
    descLabel->setStyleSheet(commentsFontSize);
    descLabel->setWordWrap(true);
    mainLayout->addWidget(descLabel);

    // ---- Server settings ----
    QGroupBox *serverGroup = new QGroupBox(tr("Server Settings"));
    serverGroup->setStyleSheet("QGroupBox { font-weight: bold; }");
    QFormLayout *serverForm = new QFormLayout(serverGroup);

    m_enableCheckBox = new QCheckBox(tr("Start VNC server automatically when the application launches"));
    serverForm->addRow(m_enableCheckBox);

    m_portSpin = new QSpinBox();
    m_portSpin->setRange(1, 65535);
    m_portSpin->setToolTip(tr("TCP port for the VNC server (5900 is the standard VNC port)."));
    serverForm->addRow(tr("Port:"), m_portSpin);

    m_bindPresetCombo = new QComboBox();
    m_bindPresetCombo->addItem(tr("All interfaces (0.0.0.0)"), kVncBindAny);
    m_bindPresetCombo->addItem(tr("Localhost only (127.0.0.1)"), kVncBindLoopback);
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
    m_passwordEdit->setPlaceholderText(tr("(empty = no authentication)"));
    m_passwordEdit->setToolTip(tr("VNC password (max 8 characters are used). Leave empty to disable authentication."));
    serverForm->addRow(tr("Password:"), m_passwordEdit);

    m_fpsSpin = new QSpinBox();
    m_fpsSpin->setRange(1, 60);
    m_fpsSpin->setSuffix(" fps");
    m_fpsSpin->setToolTip(tr("How often the target frame is pushed to connected VNC clients."));
    serverForm->addRow(tr("Frame Rate:"), m_fpsSpin);

    m_encodingCombo = new QComboBox();
    m_encodingCombo->addItem(tr("Auto (best available)"), "auto");
    m_encodingCombo->addItem(tr("Tight / JPEG (hardware encoder)"), "tight");
    m_encodingCombo->addItem(tr("ZRLE (best compression)"), "zrle");
    m_encodingCombo->addItem(tr("Zlib"), "zlib");
    m_encodingCombo->addItem(tr("Hextile"), "hextile");
    m_encodingCombo->addItem(tr("Raw (no compression)"), "raw");
    m_encodingCombo->setToolTip(tr("Preferred encoding; the client must support it, otherwise a fallback is used."));
    serverForm->addRow(tr("Encoding:"), m_encodingCombo);

    QGroupBox *hwGroup = new QGroupBox(tr("Hardware Acceleration (Raspberry Pi)"));
    hwGroup->setStyleSheet("QGroupBox { font-weight: bold; }");
    QFormLayout *hwForm = new QFormLayout(hwGroup);

    m_hwJpegCheckBox = new QCheckBox(tr("Use hardware JPEG encoder for Tight/JPEG updates (/dev/video31)"));
    m_hwJpegCheckBox->setToolTip(tr("Encodes full-frame VNC updates with the bcm2835-codec hardware JPEG block.\n"
                                    "Falls back to software encoding automatically when the device is unavailable."));
    hwForm->addRow(m_hwJpegCheckBox);

    m_jpegQualitySpin = new QSpinBox();
    m_jpegQualitySpin->setRange(1, 95);
    m_jpegQualitySpin->setToolTip(tr("JPEG quality for Tight/JPEG rectangles (higher = better image, larger updates)."));
    hwForm->addRow(tr("JPEG Quality:"), m_jpegQualitySpin);

    m_mjpegDecoderCombo = new QComboBox();
    m_mjpegDecoderCombo->addItem(tr("Auto (probe hardware, fall back to CPU)"), "auto");
    m_mjpegDecoderCombo->addItem(tr("Raspberry Pi hardware (V4L2 M2M /dev/video10)"), "v4l2m2m");
    m_mjpegDecoderCombo->addItem(tr("Software (TurboJPEG / CPU)"), "software");
    m_mjpegDecoderCombo->setToolTip(tr("Decoder for the MJPEG frames captured from the target camera.\n"
                                       "Auto probes the hardware decoder and keeps using it only while it can\n"
                                       "sustain the incoming frame rate (re-checked when the stream resolution changes)."));
    hwForm->addRow(tr("MJPEG Decode:"), m_mjpegDecoderCombo);

    QLabel *hwHintLabel = new QLabel(tr("Note: The hardware JPEG encoder is only used for VNC Tight/JPEG updates "
                                        "when the client supports Tight; otherwise the selected encoding fallback is used. "
                                        "The hardware MJPEG decoder is probed in Auto mode and only used when it keeps up "
                                        "with the incoming frame rate (e.g. 720p uses the Pi decoder, 1080p 4:2:2 falls "
                                        "back to TurboJPEG on the CPU); the probe runs again when the stream resolution changes."));
    hwHintLabel->setStyleSheet("color: #666666; font-style: italic;");
    hwHintLabel->setWordWrap(true);
    hwForm->addRow(hwHintLabel);

    mainLayout->addWidget(serverGroup);
    mainLayout->addWidget(hwGroup);
    mainLayout->addStretch();

    createButtonBar(mainLayout);

    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &VncPage::onBindAddressPresetChanged);
    connect(m_enableCheckBox, &QCheckBox::toggled, this, [this]{ checkDirtyState(); });
    connect(m_portSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_bindCustomEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_passwordEdit, &QLineEdit::textChanged, this, [this]{ checkDirtyState(); });
    connect(m_fpsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_encodingCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
    connect(m_hwJpegCheckBox, &QCheckBox::toggled, this, [this](bool on){
        m_jpegQualitySpin->setEnabled(on);
        checkDirtyState();
    });
    connect(m_jpegQualitySpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]{ checkDirtyState(); });
    connect(m_mjpegDecoderCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]{ checkDirtyState(); });
}

void VncPage::onBindAddressPresetChanged(int index)
{
    const bool custom = (index == kVncBindCustomIdx);
    m_bindCustomEdit->setVisible(custom);
    m_bindCustomLabel->setVisible(custom);
}

void VncPage::initVncSettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    m_enableCheckBox->setChecked(s.getVncEnabled());
    m_portSpin->setValue(s.getVncPort());

    const QString bindAddr = s.getVncBindAddress();
    if (bindAddr == QLatin1String(kVncBindAny)) {
        m_bindPresetCombo->setCurrentIndex(0);
    } else if (bindAddr == QLatin1String(kVncBindLoopback)) {
        m_bindPresetCombo->setCurrentIndex(1);
    } else {
        m_bindPresetCombo->setCurrentIndex(kVncBindCustomIdx);
        m_bindCustomEdit->setText(bindAddr);
    }
    onBindAddressPresetChanged(m_bindPresetCombo->currentIndex());

    m_passwordEdit->setText(s.getVncPassword());
    m_fpsSpin->setValue(qBound(1, s.getVncFps(), 60));

    const QString enc = s.getVncEncoding().toLower();
    int encIdx = m_encodingCombo->findData(enc);
    if (encIdx < 0) encIdx = 0;
    m_encodingCombo->setCurrentIndex(encIdx);

    m_hwJpegCheckBox->setChecked(s.getVncHardwareJpeg());
    m_jpegQualitySpin->setValue(qBound(1, s.getVncJpegQuality(), 95));
    m_jpegQualitySpin->setEnabled(m_hwJpegCheckBox->isChecked());

    int decIdx = m_mjpegDecoderCombo->findData(s.getMjpegDecoder());
    if (decIdx < 0) decIdx = 0;
    m_mjpegDecoderCombo->setCurrentIndex(decIdx);

    captureSnapshot();
    clearDirty();
}

void VncPage::applySettings()
{
    GlobalSetting &s = GlobalSetting::instance();

    s.setVncEnabled(m_enableCheckBox->isChecked());
    s.setVncPort(m_portSpin->value());

    QString bindAddr;
    if (m_bindPresetCombo->currentIndex() == kVncBindCustomIdx) {
        bindAddr = m_bindCustomEdit->text().trimmed();
        if (bindAddr.isEmpty()) bindAddr = QLatin1String(kVncBindAny);
    } else {
        bindAddr = m_bindPresetCombo->currentData().toString();
    }
    s.setVncBindAddress(bindAddr);

    s.setVncPassword(m_passwordEdit->text());
    s.setVncFps(m_fpsSpin->value());
    s.setVncEncoding(m_encodingCombo->currentData().toString());
    s.setVncHardwareJpeg(m_hwJpegCheckBox->isChecked());
    s.setVncJpegQuality(m_jpegQualitySpin->value());
    s.setMjpegDecoder(m_mjpegDecoderCombo->currentData().toString());

    qCInfo(log_ui_vnc_page) << "VNC settings saved — enabled:" << m_enableCheckBox->isChecked()
                            << "port:" << m_portSpin->value()
                            << "bind:" << bindAddr
                            << "fps:" << m_fpsSpin->value()
                            << "encoding:" << m_encodingCombo->currentData().toString()
                            << "hwJpeg:" << m_hwJpegCheckBox->isChecked()
                            << "jpegQuality:" << m_jpegQualitySpin->value()
                            << "mjpegDecoder:" << m_mjpegDecoderCombo->currentData().toString();

    emit vncSettingsChanged();
}

void VncPage::captureSnapshot()
{
    m_snap_enableChecked = m_enableCheckBox->isChecked();
    m_snap_port = m_portSpin->value();
    m_snap_bindPresetIndex = m_bindPresetCombo->currentIndex();
    m_snap_bindCustom = m_bindCustomEdit->text();
    m_snap_password = m_passwordEdit->text();
    m_snap_fps = m_fpsSpin->value();
    m_snap_encodingIndex = m_encodingCombo->currentIndex();
    m_snap_hwJpeg = m_hwJpegCheckBox->isChecked();
    m_snap_jpegQuality = m_jpegQualitySpin->value();
    m_snap_mjpegDecoderIndex = m_mjpegDecoderCombo->currentIndex();
}

void VncPage::revertToSnapshot()
{
    m_enableCheckBox->setChecked(m_snap_enableChecked);
    m_portSpin->setValue(m_snap_port);
    m_bindPresetCombo->setCurrentIndex(m_snap_bindPresetIndex);
    m_bindCustomEdit->setText(m_snap_bindCustom);
    m_passwordEdit->setText(m_snap_password);
    m_fpsSpin->setValue(m_snap_fps);
    m_encodingCombo->setCurrentIndex(m_snap_encodingIndex);
    m_hwJpegCheckBox->setChecked(m_snap_hwJpeg);
    m_jpegQualitySpin->setValue(m_snap_jpegQuality);
    m_jpegQualitySpin->setEnabled(m_snap_hwJpeg);
    m_mjpegDecoderCombo->setCurrentIndex(m_snap_mjpegDecoderIndex);
    onBindAddressPresetChanged(m_snap_bindPresetIndex);
}

bool VncPage::valuesMatchSnapshot() const
{
    return m_enableCheckBox->isChecked() == m_snap_enableChecked
        && m_portSpin->value() == m_snap_port
        && m_bindPresetCombo->currentIndex() == m_snap_bindPresetIndex
        && m_bindCustomEdit->text() == m_snap_bindCustom
        && m_passwordEdit->text() == m_snap_password
        && m_fpsSpin->value() == m_snap_fps
        && m_encodingCombo->currentIndex() == m_snap_encodingIndex
        && m_hwJpegCheckBox->isChecked() == m_snap_hwJpeg
        && m_jpegQualitySpin->value() == m_snap_jpegQuality
        && m_mjpegDecoderCombo->currentIndex() == m_snap_mjpegDecoderIndex;
}
