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

#ifndef STATUSWIDGET_H
#define STATUSWIDGET_H

#include <QWidget>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTimer>
#include <QPixmap>
#include <QPalette>
#include <QPushButton>

// A QLabel that elides its text to the available width and reports zero
// minimum width.  Status messages can be long (client connection details,
// server state, ...); a plain QLabel would propagate the full text width as
// the main window's minimum width and push the window off small screens.
class ElidedLabel : public QLabel {
public:
    explicit ElidedLabel(QWidget *parent = nullptr);

    void setFullText(const QString &text);
    QString fullText() const { return m_fullText; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void updateElidedText();

    QString m_fullText;
};

class StatusWidget : public QWidget {
    Q_OBJECT

public:
    explicit StatusWidget(QWidget *parent = nullptr);
    ~StatusWidget();

    void setInputResolution(const int &width, const int &height, const float &fps, const float &pixelClk);
    void setCaptureResolution(const int &width, const int &height, const float &fps);
    void setFps(const double &fps, const QString &backend = QString());
    void setKeyboardIndicators(const QString &indicators);
    void setConnectedPort(const QString &port, const int &baudrate);
    void setStatusUpdate(const QString &status);
    void setTargetUsbConnected(const bool isConnected);
    void setKeyStates(bool numLock, bool capsLock, bool scrollLock);
    void setRecordingTime(const QString &time);
    void showRecordingTime(bool show);
    int getCaptureWidth() const;
    int getCaptureHeight() const;
    void checkAndWarnResolutionMismatch(const int &preferredWidth, const int &preferredHeight, const float &preferredFps);

protected:
    void changeEvent(QEvent *event) override;

private slots:
    void updateCpuUsage();
    void refreshAllIcons();
    void onNumLockClicked();
    void onCapsLockClicked();
    void onScrollLockClicked();

public slots:
    void setBaudrate(int baudrate);

private:
    ElidedLabel *statusLabel;
    QLabel *cpuUsageLabel;
    QLabel *fpsLabel;
    QLabel *keyboardIndicatorsLabel;
    QPushButton *numLockBtn;
    QPushButton *capsLockBtn;
    QPushButton *scrollLockBtn;
    QWidget *keyStatesContainer;
    QLabel *resolutionLabel;
    QLabel *inputResolutionLabel;
    QLabel *connectedPortLabel;
    QLabel *recordingTimeLabel;
    QTimer *cpuTimer;
    int m_captureWidth;
    int m_captureHeight;
    float m_captureFramerate;
    
    // SVG icon pixmaps
    QPixmap keyboardIcon;
    QPixmap monitorIcon;
    QPixmap plugIcon;
    
    int m_cpuCoreCount = 1;

    // Variables to track the last port and baudrate to avoid duplicate updates
    QString m_lastPort;
    int m_lastBaudrate = -1;

    double getCpuUsage();
    QPixmap createIconTextLabel(const QString &svgPath, const QString &text, const QColor &textColor = QColor(), const QColor &iconColor = QColor());
    QColor getIconColorForCurrentTheme() const;
};

#endif // STATUSWIDGET_H
