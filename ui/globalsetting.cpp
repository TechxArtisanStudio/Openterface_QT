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

#include "globalsetting.h"
#include "global.h"
#include "target/KeyboardLayouts.h"
#include "target/SystemKeyboardLayout.h"
#include <QMutex>
#include <QFile>
#include <QDateTime>
#include <QSettings>
#include <QSet>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>

GlobalSetting::GlobalSetting(QObject *parent)
    : QObject(parent),
      m_settings("Techxartisan", "Openterface")
{
}

GlobalSetting& GlobalSetting::instance()
{
    static GlobalSetting instance;
    return instance;
}

void GlobalSetting::loadDefaultPrompts() const
{
    if (m_promptsLoaded) return;
    m_promptsLoaded = true;

    // Try to load from ai/default_prompts.json relative to application directory
    QString promptsPath = QCoreApplication::applicationDirPath() + "/../ai/default_prompts.json";

    // If not found, try relative to source directory (for development)
    if (!QFile::exists(promptsPath)) {
        promptsPath = QDir::currentPath() + "/../ai/default_prompts.json";
    }

    // If still not found, try absolute path (for installed version)
    if (!QFile::exists(promptsPath)) {
        promptsPath = "/usr/share/openterface/ai/default_prompts.json";
    }

    QFile file(promptsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Failed to load default prompts from" << promptsPath;
        return;
    }

    QByteArray jsonData = file.readAll();
    file.close();

    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(jsonData, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning() << "Failed to parse default prompts JSON:" << parseError.errorString();
        return;
    }

    QJsonObject root = doc.object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        m_defaultPrompts[it.key()] = it.value().toString();
    }
}

QString GlobalSetting::getDefaultPrompt(const QString &key) const
{
    loadDefaultPrompts();
    return m_defaultPrompts.value(key, QString());
}

// ---------------------------------------------------------------------------
// Nudge configuration loading
// ---------------------------------------------------------------------------
// Helper: returns the platform-specific user config directory for Openterface.
static QString openterfaceConfigDir()
{
#ifdef Q_OS_WIN
    QString appData = qgetenv("APPDATA");
    if (appData.isEmpty()) appData = QDir::homePath() + "/AppData/Roaming";
    return appData + "/Openterface";
#elif defined(Q_OS_MAC)
    return QDir::homePath() + "/Library/Application Support/Openterface";
#else
    QString xdgConfig = qgetenv("XDG_CONFIG_HOME");
    if (xdgConfig.isEmpty()) xdgConfig = QDir::homePath() + "/.config";
    return xdgConfig + "/Openterface";
#endif
}

void GlobalSetting::loadNudgeConfig() const
{
    if (m_nudgeLoaded) return;
    m_nudgeLoaded = true;

    // Search order: user override → shipped default
    QString nudgePath;

    // 1. User override in config directory
    QString userPath = openterfaceConfigDir() + "/nudge.json";
    if (QFile::exists(userPath)) {
        nudgePath = userPath;
    }

    // 2. Shipped default alongside the application binary
    if (nudgePath.isEmpty()) {
        QString appPath = QCoreApplication::applicationDirPath() + "/../ai/default_nudge.json";
        if (QFile::exists(appPath)) {
            nudgePath = appPath;
        }
    }

    // 3. Development source directory
    if (nudgePath.isEmpty()) {
        QString devPath = QDir::currentPath() + "/../ai/default_nudge.json";
        if (QFile::exists(devPath)) {
            nudgePath = devPath;
        }
    }

    // 4. Installed system path
    if (nudgePath.isEmpty()) {
        QString sysPath = "/usr/share/openterface/ai/default_nudge.json";
        if (QFile::exists(sysPath)) {
            nudgePath = sysPath;
        }
    }

    if (nudgePath.isEmpty()) {
        qWarning() << "No nudge config found (tried user override and shipped default)";
        return;
    }

    QFile file(nudgePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Failed to open nudge config:" << nudgePath;
        return;
    }

    QByteArray jsonData = file.readAll();
    file.close();

    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(jsonData, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning() << "Failed to parse nudge config JSON:" << parseError.errorString();
        return;
    }

    QJsonObject root = doc.object();

    // continuationPatterns
    if (root.contains("continuationPatterns") && root["continuationPatterns"].isArray()) {
        QJsonArray arr = root["continuationPatterns"].toArray();
        for (const auto &v : arr) {
            m_nudgeContinuationPatterns.append(v.toString().toLower());
        }
    }

    // completionPatterns
    if (root.contains("completionPatterns") && root["completionPatterns"].isArray()) {
        QJsonArray arr = root["completionPatterns"].toArray();
        for (const auto &v : arr) {
            m_nudgeCompletionPatterns.append(v.toString().toLower());
        }
    }

    // nudgeMessages
    if (root.contains("nudgeMessages") && root["nudgeMessages"].isObject()) {
        QJsonObject msgs = root["nudgeMessages"].toObject();
        for (auto it = msgs.begin(); it != msgs.end(); ++it) {
            m_nudgeMessages[it.key()] = it.value().toString();
        }
    }

    // maxXmlNudges
    if (root.contains("maxXmlNudges") && root["maxXmlNudges"].isDouble()) {
        m_nudgeMaxXmlNudges = root["maxXmlNudges"].toInt();
    }

    qDebug() << "Loaded nudge config from" << nudgePath
             << "— continuationPatterns:" << m_nudgeContinuationPatterns.size()
             << "completionPatterns:" << m_nudgeCompletionPatterns.size()
             << "nudgeMessages:" << m_nudgeMessages.keys()
             << "maxXmlNudges:" << m_nudgeMaxXmlNudges;
}

QStringList GlobalSetting::getNudgeContinuationPatterns() const
{
    loadNudgeConfig();
    return m_nudgeContinuationPatterns;
}

QStringList GlobalSetting::getNudgeCompletionPatterns() const
{
    loadNudgeConfig();
    return m_nudgeCompletionPatterns;
}

QString GlobalSetting::getNudgeMessage(const QString &key) const
{
    loadNudgeConfig();
    return m_nudgeMessages.value(key, QString());
}

int GlobalSetting::getNudgeMaxXmlNudges() const
{
    loadNudgeConfig();
    return m_nudgeMaxXmlNudges;
}

void GlobalSetting::setFilterSettings(bool Chipinfo, bool keyboardPress, bool mideaKeyboard, bool mouseMoveABS, bool mouseMoveREL, bool HID)
{
    m_settings.setValue("filter/Chipinfo", Chipinfo);
    m_settings.setValue("filter/keyboardPress", keyboardPress);
    m_settings.setValue("filter/mideaKeyboard", mideaKeyboard);
    m_settings.setValue("filter/mouseMoveABS", mouseMoveABS);
    m_settings.setValue("filter/mouseMoveREL", mouseMoveREL);
    m_settings.setValue("filter/HID", HID);
}

void GlobalSetting::getFilterSettings(bool &Chipinfo, bool &keyboardPress, bool &mideaKeyboard, bool &mouseMoveABS, bool &mouseMoveREL, bool &HID)
{
    Chipinfo = m_settings.value("filter/Chipinfo", true).toBool();
    keyboardPress = m_settings.value("filter/keyboardPress", true).toBool();
    mideaKeyboard = m_settings.value("filter/mideaKeyboard", true).toBool();
    mouseMoveABS = m_settings.value("filter/mouseMoveABS", true).toBool();
    mouseMoveREL = m_settings.value("filter/mouseMoveREL", true).toBool();
    HID = m_settings.value("filter/HID", true).toBool();
}

void GlobalSetting::saveCategoryStates(const QMap<QString, QPair<bool, QString>>& states)
{
    for (auto it = states.constBegin(); it != states.constEnd(); ++it) {
        const QString& category = it.key();
        bool enabled = it.value().first;
        QString level = it.value().second;
        m_settings.setValue(QString("log/category/%1/enabled").arg(category), enabled);
        m_settings.setValue(QString("log/category/%1/level").arg(category), level);
    }
}

QMap<QString, QPair<bool, QString>> GlobalSetting::loadCategoryStates() const
{
    QMap<QString, QPair<bool, QString>> states;
    // Find all unique category names from keys like "log/category/<cat>/enabled"
    QSet<QString> categories;
    for (const QString& key : m_settings.allKeys()) {
        if (key.startsWith("log/category/") && key.endsWith("/enabled")) {
            QString cat = key.mid(QString("log/category/").size(),
                                  key.size() - QString("log/category/").size() - QString("/enabled").size());
            categories.insert(cat);
        }
    }
    for (const QString& category : categories) {
        bool enabled = m_settings.value(QString("log/category/%1/enabled").arg(category), true).toBool();
        QString level = m_settings.value(QString("log/category/%1/level").arg(category), "Info").toString();
        states.insert(category, qMakePair(enabled, level));
    }
    return states;
}

void GlobalSetting::setAILogEnabled(bool enabled)
{
    m_settings.setValue("log/ai", enabled);
}

bool GlobalSetting::getAILogEnabled() const
{
    return m_settings.value("log/ai", false).toBool();
}

void GlobalSetting::loadLogSettings()
{
    auto states = loadCategoryStates();
    if (states.isEmpty()) {
        return;
    }

    QStringList rules;
    for (auto it = states.constBegin(); it != states.constEnd(); ++it) {
        const QString& category = it.key();
        bool enabled = it.value().first;
        QString level = it.value().second;

        if (!enabled) {
            rules << QString("%1=false").arg(category);
        } else {
            QString levelLower = level.toLower().trimmed();
            if (levelLower == "off") {
                rules << QString("%1=false").arg(category);
            } else {
                rules << QString("%1.%2=true").arg(category, levelLower);
            }
        }
    }
    if (!rules.isEmpty()) {
        QLoggingCategory::setFilterRules(rules.join('\n'));
    }
}

void GlobalSetting::setLogStoreSettings(bool storeLog, QString logFilePath){
    m_settings.setValue("log/storeLog", storeLog);
    m_settings.setValue("log/logFilePath", logFilePath);
}

void GlobalSetting::setVideoSettings(int width, int height, int fps){
    m_settings.setValue("video/width", width);
    m_settings.setValue("video/height", height);
    m_settings.setValue("video/fps", fps);
}

void GlobalSetting::loadVideoSettings(){
    GlobalVar::instance().setCaptureWidth(m_settings.value("video/width", 1920).toInt());
    GlobalVar::instance().setCaptureHeight(m_settings.value("video/height", 1080).toInt());
    GlobalVar::instance().setCaptureFps(m_settings.value("video/fps", 30).toInt());
}

void GlobalSetting::setMediaBackend(const QString &backend) {
    m_settings.setValue("video/mediaBackend", backend);
}

QString GlobalSetting::getMediaBackend() const {
#ifdef Q_OS_WIN
    return m_settings.value("video/mediaBackend", "ffmpeg").toString();
#elif defined(Q_PROCESSOR_ARM)
    return m_settings.value("video/mediaBackend", "gstreamer").toString();
#else
    return m_settings.value("video/mediaBackend", "ffmpeg").toString();
#endif
}

void GlobalSetting::setHardwareAcceleration(const QString &hwAccel) {
    m_settings.setValue("video/hardwareAcceleration", hwAccel);
    m_settings.sync();  // Ensure the setting is written immediately
}

QString GlobalSetting::getHardwareAcceleration() const {
    // "none" is the value the FFmpeg backend and the preferences page use for
    // CPU decoding. Older defaults and the Media Foundation backend use
    // "CPU"/"cpu", which the FFmpeg backend would otherwise treat as "auto".
    const QString hwAccel = m_settings.value("video/hardwareAcceleration", "none").toString();
    if (hwAccel.compare("cpu", Qt::CaseInsensitive) == 0) {
        return QStringLiteral("none");
    }
    return hwAccel;
}

void GlobalSetting::setCaptureMode(const QString &mode) {
    const QString normalized = mode.trimmed().toLower();
    m_settings.setValue("video/captureMode",
                        normalized == QLatin1String("signal") ? "signal" : "auto");
    m_settings.sync();  // Ensure the setting is written immediately
}

QString GlobalSetting::getCaptureMode() const {
    const QString mode = m_settings.value("video/captureMode", "auto").toString().toLower();
    return mode == QLatin1String("signal") ? "signal" : "auto";
}

bool GlobalSetting::isSignalCaptureMode() const {
    return getCaptureMode() == QLatin1String("signal");
}

void GlobalSetting::setScalingQuality(const QString &quality) {
    m_settings.setValue("video/scalingQuality", quality);
    m_settings.sync();
}

QString GlobalSetting::getScalingQuality() const {
    return m_settings.value("video/scalingQuality", "balanced").toString();
}

void GlobalSetting::setAdaptiveStreamEnabled(bool enabled) {
    m_settings.setValue("video/adaptiveStreamEnabled", enabled);
    m_settings.sync();
}

bool GlobalSetting::getAdaptiveStreamEnabled() const {
    return m_settings.value("video/adaptiveStreamEnabled", true).toBool();
}

void GlobalSetting::setGStreamerPipelineTemplate(const QString &pipelineTemplate) {
    m_settings.setValue("video/gstreamerPipelineTemplate", pipelineTemplate);
}

QString GlobalSetting::getGStreamerPipelineTemplate() const {
    // Default GStreamer pipeline template with placeholders, tee, and valve for recording support
    QString defaultTemplate = "v4l2src device=%DEVICE% do-timestamp=true ! "
                             "image/jpeg,width=%WIDTH%,height=%HEIGHT%,framerate=%FRAMERATE%/1 ! "
                             "jpegdec ! "
                             "videoconvert ! "
                             "identity sync=true ! "
                             "tee name=t allow-not-linked=true "
                             "t. ! queue max-size-buffers=2 leaky=downstream ! xvimagesink name=videosink sync=true "
                             "t. ! valve name=recording-valve drop=true ! queue name=recording-queue ! identity name=recording-ready";
    return m_settings.value("video/gstreamerPipelineTemplate", defaultTemplate).toString();
}

void GlobalSetting::setGStreamerSinkPriority(const QStringList &priorityList) {
    m_settings.setValue("video/gstreamerSinkPriority", priorityList);
}

QStringList GlobalSetting::getGStreamerSinkPriority() const {
    return m_settings.value("video/gstreamerSinkPriority", QStringList() << "qt6videosink" << "qtvideosink" << "qtsink" << "xvimagesink" << "ximagesink" << "autovideosink").toStringList();
}

void GlobalSetting::setCameraDeviceSetting(QString deviceDescription){
    m_settings.setValue("camera/device", deviceDescription);
}

void GlobalSetting::setVID(QString vid){
    m_settings.setValue("serial/vid", vid);
}

void GlobalSetting::setPID(QString pid){
    m_settings.setValue("serial/pid", pid);
}

void GlobalSetting::setSerialNumber(QString serialNumber){
    m_settings.setValue("serial/serialnumber", serialNumber);
}

void GlobalSetting::setUSBEnabelFlag(QString enableflag){
    m_settings.setValue("serial/enableflag", enableflag);
}

void GlobalSetting::setCustomStringDescriptor(QString customStringDisctriptor){
    m_settings.setValue("serial/customStringDescriptor", customStringDisctriptor);
}

void GlobalSetting::setCustomPIDDescriptor(QString customPIDDescriptor){
    m_settings.setValue("serial/customPIDDescriptor",customPIDDescriptor);
}

void GlobalSetting::setCustomVIDDescriptor(QString customVIDDescriptor){
    m_settings.setValue("serial/customVIDDescriptor", customVIDDescriptor);
}

void GlobalSetting::setKeyboardLayout(QString keyboardLayout){
    m_settings.setValue("keyboard/keyboardLayout", keyboardLayout);
    // Only a layout the user picked explicitly is pinned; otherwise the app keeps
    // following the host desktop layout on every start.
    m_settings.setValue("keyboard/keyboardLayoutUserSelected", true);
}

void GlobalSetting::getKeyboardLayout(QString &keyboardLayout){
    const QString saved = m_settings.value("keyboard/keyboardLayout").toString();
    const bool userSelected = m_settings.value("keyboard/keyboardLayoutUserSelected", false).toBool();
    // A saved layout wins once the user has chosen one (or if it is not the plain
    // US default that older versions persisted automatically on first launch).
    if (!saved.isEmpty() && (userSelected || saved != QLatin1String("US QWERTY"))) {
        keyboardLayout = saved;
        return;
    }
    // No explicit choice yet: follow the host desktop layout instead of defaulting
    // to US QWERTY, which silently drops keys on non-US keyboards (issue #700).
    const QString detected = SystemKeyboardLayout::detectBundledLayoutName(
        KeyboardLayoutManager::getInstance().getAvailableLayouts());
    keyboardLayout = detected.isEmpty() ? QStringLiteral("US QWERTY") : detected;
}

void GlobalSetting::setHideKeyboardInput(bool hide){
    m_settings.setValue("keyboard/hideInput", hide);
}

bool GlobalSetting::getHideKeyboardInput() const {
    return m_settings.value("keyboard/hideInput", false).toBool();
}

void GlobalSetting::setSystemKeyBlockerEnabled(bool enabled) {
    m_settings.setValue("keyboard/systemKeyBlocker", enabled);
}

bool GlobalSetting::getSystemKeyBlockerEnabled() const {
    return m_settings.value("keyboard/systemKeyBlocker", false).toBool();
}

void GlobalSetting::setShortcutsEnabled(bool enabled) {
    m_settings.setValue("keyboard/shortcutsEnabled", enabled);
}

bool GlobalSetting::getShortcutsEnabled() const {
    return m_settings.value("keyboard/shortcutsEnabled", true).toBool();
}

void GlobalSetting::setMouseAutoHideEnable(bool enable){
    m_settings.setValue("mouse/autoHide", enable);
}

bool GlobalSetting::getMouseAutoHideEnable(){
    return m_settings.value("mouse/autoHide", true).toBool();
}

void GlobalSetting::setLangeuage(QString language){
    m_settings.setValue("language/language", language);
}

void GlobalSetting::getLanguage(QString &language){
    language = m_settings.value("language/language", "en").toString(); 
}

void GlobalSetting::setOperatingMode(int mode) {
    m_settings.setValue("hardware/operatingMode", mode);
}

int GlobalSetting::getOperatingMode() const {
    return m_settings.value("hardware/operatingMode", 2).toInt();
}

void GlobalSetting::setScreenSaverInhibited(bool inhibit) {
    m_settings.setValue("ScreenSaver/Inhibited", inhibit);
}

bool GlobalSetting::getScreenSaverInhibited() const {
    return m_settings.value("ScreenSaver/Inhibited", false).toBool();
}

void GlobalSetting::setScreenRatio(double ratio) {
    m_settings.setValue("screen/ratio", ratio);
}

double GlobalSetting::getScreenRatio() const {
    return m_settings.value("screen/ratio", 1.7778).toDouble();
}

void GlobalSetting::setFloatingWindowEnabled(bool enabled) {
    m_settings.setValue("floatingWindow/show", enabled);
}

bool GlobalSetting::getFloatingWindowEnabled() const {
    return m_settings.value("floatingWindow/show", false).toBool();
}

void GlobalSetting::setFloatingWindowOpacity(double opacity) {
    m_settings.setValue("floatingWindow/opacity", opacity);
}

double GlobalSetting::getFloatingWindowOpacity() const {
    return m_settings.value("floatingWindow/opacity", 0.85).toDouble();
}

// Persist the time (seconds since epoch) when update was last checked.
void GlobalSetting::setUpdateLastChecked(qint64 secsSinceEpoch)
{
    m_settings.setValue("update/lastChecked", secsSinceEpoch);
    m_settings.sync();
}

qint64 GlobalSetting::getUpdateLastChecked() const
{
    return m_settings.value("update/lastChecked", 0).toLongLong();
}

// Persist the user's "never remind" choice for updates.
void GlobalSetting::setUpdateNeverRemind(bool never)
{
    m_settings.setValue("update/neverRemind", never);
    m_settings.sync();
}

bool GlobalSetting::getUpdateNeverRemind() const
{
    return m_settings.value("update/neverRemind", false).toBool();
}

// Port chain management for Openterface devices
//
// The selected unit is per PROCESS. Several instances may run against several
// units at once, and they all share one settings file; reading the selection
// back from it would hand each instance whatever the last writer chose. So the
// live value is held in memory, and the persisted one is only the default a
// process starts from when it has not selected anything yet.
void GlobalSetting::setOpenterfacePortChain(const QString& portChain) {
    {
        QMutexLocker lock(&m_portChainMutex);
        m_portChain = portChain;
        m_portChainSetInProcess = true;
    }
    m_settings.setValue("openterface/portChain", portChain);
    m_settings.sync(); // persist as the startup default
}

QString GlobalSetting::getOpenterfacePortChain() const {
    {
        QMutexLocker lock(&m_portChainMutex);
        if (m_portChainSetInProcess)
            return m_portChain;
    }
    return m_settings.value("openterface/portChain", "").toString();
}

QString GlobalSetting::getProcessPortChain() const
{
    QMutexLocker lock(&m_portChainMutex);
    return m_portChainSetInProcess ? m_portChain : QString();
}

void GlobalSetting::clearOpenterfacePortChain() {
    {
        QMutexLocker lock(&m_portChainMutex);
        m_portChain.clear();
        m_portChainSetInProcess = true;   // cleared here: do not fall back to disk
    }
    m_settings.remove("openterface/portChain");
    m_settings.sync();
}

// Serial port baudrate management
void GlobalSetting::setSerialPortBaudrate(int baudrate) {
    m_settings.setValue("serial/baudrate", baudrate);
    m_settings.sync(); // Ensure immediate write to storage
}

int GlobalSetting::getSerialPortBaudrate() const {
    return m_settings.value("serial/baudrate", -1).toInt(); // -1 means no stored baudrate
}

void GlobalSetting::clearSerialPortBaudrate() {
    m_settings.remove("serial/baudrate");
    m_settings.sync();
}

// ARM architecture baudrate performance prompt
void GlobalSetting::setArmBaudratePromptDisabled(bool disabled) {
    m_settings.setValue("serial/armBaudratePromptDisabled", disabled);
    m_settings.sync();
}

bool GlobalSetting::getArmBaudratePromptDisabled() const {
    return m_settings.value("serial/armBaudratePromptDisabled", false).toBool();
}

void GlobalSetting::resetArmBaudratePrompt() {
    m_settings.remove("serial/armBaudratePromptDisabled");
    m_settings.sync();
}

/*
* Convert QString to ByteArray
*/
QByteArray GlobalSetting::convertStringToByteArray(QString str) {
    QStringList hexParts = str.split(" ", Qt::SkipEmptyParts);

    QString hexString = hexParts.join("");
    
    bool ok;
    int64_t value = hexString.toInt(&ok, 16);
    if (!ok) {
        // Handle the error, e.g., by returning an empty QByteArray or throwing an exception
        return QByteArray();
    }

    QByteArray result;
    int hexLength = str.length();

    switch (hexLength) {
        case 1:
        case 2:
            result.append(static_cast<char>(value & 0xFF));
            break;
        case 3:
        case 4:
            result.append(static_cast<char>((value >> 8) & 0xFF));
            result.append(static_cast<char>(value & 0xFF));
            break;
        case 5:
        case 6:
            result.append(static_cast<char>((value >> 16) & 0xFF)); 
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF)); 
            break;
        case 7:
        case 8:
            result.append(static_cast<char>((value >> 24) & 0xFF)); 
            result.append(static_cast<char>((value >> 16) & 0xFF)); 
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF)); 
            break;
        case 9:
        case 10:
            result.append(static_cast<char>((value >> 32) & 0xFF)); 
            result.append(static_cast<char>((value >> 24) & 0xFF)); 
            result.append(static_cast<char>((value >> 16) & 0xFF));
            result.append(static_cast<char>((value >> 8) & 0xFF));
            result.append(static_cast<char>(value & 0xFF));
            break;
        case 11:
        case 12:
            result.append(static_cast<char>((value >> 40) & 0xFF)); 
            result.append(static_cast<char>((value >> 32) & 0xFF)); 
            result.append(static_cast<char>((value >> 24) & 0xFF)); 
            result.append(static_cast<char>((value >> 16) & 0xFF)); 
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF));
            break;
        case 13:
        case 14:
            result.append(static_cast<char>((value >> 48) & 0xFF));
            result.append(static_cast<char>((value >> 40) & 0xFF));
            result.append(static_cast<char>((value >> 32) & 0xFF));
            result.append(static_cast<char>((value >> 24) & 0xFF));
            result.append(static_cast<char>((value >> 16) & 0xFF));
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF)); 
            break;
        case 15:
        case 16:
            result.append(static_cast<char>((value >> 56) & 0xFF));
            result.append(static_cast<char>((value >> 48) & 0xFF));
            result.append(static_cast<char>((value >> 40) & 0xFF));
            result.append(static_cast<char>((value >> 32) & 0xFF));
            result.append(static_cast<char>((value >> 24) & 0xFF));
            result.append(static_cast<char>((value >> 16) & 0xFF));
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF));
            break;
        default:
            result.append(static_cast<char>((value >> 56) & 0xFF));
            result.append(static_cast<char>((value >> 48) & 0xFF));
            result.append(static_cast<char>((value >> 40) & 0xFF));
            result.append(static_cast<char>((value >> 32) & 0xFF));
            result.append(static_cast<char>((value >> 24) & 0xFF));
            result.append(static_cast<char>((value >> 16) & 0xFF));
            result.append(static_cast<char>((value >> 8) & 0xFF)); 
            result.append(static_cast<char>(value & 0xFF)); 
            break;
    }
    return result;
}

// Video recording settings
void GlobalSetting::setRecordingVideoCodec(const QString& codec)
{
    m_settings.setValue("recording/videoCodec", codec);
}

QString GlobalSetting::getRecordingVideoCodec() const
{
    return m_settings.value("recording/videoCodec", "mjpeg").toString();
}

void GlobalSetting::setRecordingVideoBitrate(int bitrate)
{
    m_settings.setValue("recording/videoBitrate", bitrate);
}

int GlobalSetting::getRecordingVideoBitrate() const
{
    return m_settings.value("recording/videoBitrate", 2000000).toInt();
}

void GlobalSetting::setRecordingPixelFormat(const QString& format)
{
    m_settings.setValue("recording/pixelFormat", format);
}

QString GlobalSetting::getRecordingPixelFormat() const
{
    return m_settings.value("recording/pixelFormat", "yuv420p").toString();
}

void GlobalSetting::setRecordingKeyframeInterval(int interval)
{
    m_settings.setValue("recording/keyframeInterval", interval);
}

int GlobalSetting::getRecordingKeyframeInterval() const
{
    return m_settings.value("recording/keyframeInterval", 30).toInt();
}

void GlobalSetting::setRecordingAudioCodec(const QString& codec)
{
    m_settings.setValue("recording/audioCodec", codec);
}

QString GlobalSetting::getRecordingAudioCodec() const
{
    return m_settings.value("recording/audioCodec", "aac").toString();
}

void GlobalSetting::setRecordingAudioBitrate(int bitrate)
{
    m_settings.setValue("recording/audioBitrate", bitrate);
}

int GlobalSetting::getRecordingAudioBitrate() const
{
    return m_settings.value("recording/audioBitrate", 128000).toInt();
}

void GlobalSetting::setRecordingAudioSampleRate(int sampleRate)
{
    m_settings.setValue("recording/audioSampleRate", sampleRate);
}

int GlobalSetting::getRecordingAudioSampleRate() const
{
    return m_settings.value("recording/audioSampleRate", 44100).toInt();
}

void GlobalSetting::setRecordingOutputFormat(const QString& format)
{
    m_settings.setValue("recording/outputFormat", format);
}

QString GlobalSetting::getRecordingOutputFormat() const
{
    return m_settings.value("recording/outputFormat", "avi").toString();
}

void GlobalSetting::setRecordingOutputPath(const QString& path)
{
    m_settings.setValue("recording/outputPath", path);
}

QString GlobalSetting::getRecordingOutputPath() const
{
    return m_settings.value("recording/outputPath", "").toString();
}

void GlobalSetting::setAudioMuted(bool muted)
{
    m_settings.setValue("audio/muted", muted);
}

bool GlobalSetting::getAudioMuted() const
{
    return m_settings.value("audio/muted", false).toBool();  // Default: not muted (audio enabled)
}

void GlobalSetting::setAudioVolume(int volume)
{
    m_settings.setValue("audio/volume", qBound(0, volume, 100));
}

int GlobalSetting::getAudioVolume() const
{
    return m_settings.value("audio/volume", 80).toInt();  // Default: 80%
}

// Video rendering quality settings implementation
void GlobalSetting::setVideoAntialiasing(bool enabled)
{
    m_settings.setValue("video/antialiasing", enabled);
}

bool GlobalSetting::getVideoAntialiasing() const
{
    return m_settings.value("video/antialiasing", true).toBool();
}

void GlobalSetting::setVideoTextAntialiasing(bool enabled)
{
    m_settings.setValue("video/textAntialiasing", enabled);
}

bool GlobalSetting::getVideoTextAntialiasing() const
{
    return m_settings.value("video/textAntialiasing", true).toBool();
}

void GlobalSetting::setVideoSmoothTransform(bool enabled)
{
    m_settings.setValue("video/smoothTransform", enabled);
}

bool GlobalSetting::getVideoSmoothTransform() const
{
    return m_settings.value("video/smoothTransform", true).toBool();
}

// Custom key import path settings
void GlobalSetting::setLastCustomKeyImportPath(const QString& path)
{
    m_settings.setValue("customkeys/lastImportPath", path);
}

QString GlobalSetting::getLastCustomKeyImportPath() const
{
    return m_settings.value("customkeys/lastImportPath", QString()).toString();
}

// ===========================================================================
// MCP Server settings
// ===========================================================================

void GlobalSetting::setMcpEnabled(bool enabled) {
    m_settings.setValue("mcp/enabled", enabled);
}

bool GlobalSetting::getMcpEnabled() const {
    return m_settings.value("mcp/enabled", false).toBool();
}

void GlobalSetting::setMcpTransport(const QString& transport) {
    m_settings.setValue("mcp/transport", transport);
}

QString GlobalSetting::getMcpTransport() const {
    return m_settings.value("mcp/transport", "stdio").toString();
}

void GlobalSetting::setMcpSsePort(int port) {
    m_settings.setValue("mcp/ssePort", port);
}

int GlobalSetting::getMcpSsePort() const {
    return m_settings.value("mcp/ssePort", 8080).toInt();
}

void GlobalSetting::setMcpSseBindAddress(const QString& address) {
    m_settings.setValue("mcp/sseBindAddress", address);
}

QString GlobalSetting::getMcpSseBindAddress() const {
    return m_settings.value("mcp/sseBindAddress", "0.0.0.0").toString();
}

void GlobalSetting::setMcpSsePathSse(const QString& path) {
    m_settings.setValue("mcp/ssePathSse", path);
}

QString GlobalSetting::getMcpSsePathSse() const {
    return m_settings.value("mcp/ssePathSse", "/sse").toString();
}

void GlobalSetting::setMcpSsePathMessages(const QString& path) {
    m_settings.setValue("mcp/ssePathMessages", path);
}

QString GlobalSetting::getMcpSsePathMessages() const {
    return m_settings.value("mcp/ssePathMessages", "/messages").toString();
}

void GlobalSetting::setMcpSseKeepaliveInterval(int ms) {
    m_settings.setValue("mcp/sseKeepaliveInterval", ms);
}

int GlobalSetting::getMcpSseKeepaliveInterval() const {
    return m_settings.value("mcp/sseKeepaliveInterval", 15000).toInt();
}

void GlobalSetting::setMcpSseSessionTimeout(int ms) {
    m_settings.setValue("mcp/sseSessionTimeout", ms);
}

int GlobalSetting::getMcpSseSessionTimeout() const {
    return m_settings.value("mcp/sseSessionTimeout", 1800000).toInt();
}

void GlobalSetting::setMcpSseCleanupInterval(int ms) {
    m_settings.setValue("mcp/sseCleanupInterval", ms);
}

int GlobalSetting::getMcpSseCleanupInterval() const {
    return m_settings.value("mcp/sseCleanupInterval", 60000).toInt();
}

void GlobalSetting::setMcpSseMaxSessions(int max) {
    m_settings.setValue("mcp/sseMaxSessions", max);
}

int GlobalSetting::getMcpSseMaxSessions() const {
    return m_settings.value("mcp/sseMaxSessions", 16).toInt();
}

void GlobalSetting::setMcpScreenToMarkdown(bool enabled) {
    m_settings.setValue("mcp/screenToMarkdown", enabled);
}

bool GlobalSetting::getMcpScreenToMarkdown() const {
    return m_settings.value("mcp/screenToMarkdown", false).toBool();
}

// ============================================================================
// VNC Server Settings
// ============================================================================

void GlobalSetting::setVncEnabled(bool enabled) {
    m_settings.setValue("vnc/enabled", enabled);
}

bool GlobalSetting::getVncEnabled() const {
    return m_settings.value("vnc/enabled", false).toBool();
}

void GlobalSetting::setVncPort(int port) {
    m_settings.setValue("vnc/port", port);
}

int GlobalSetting::getVncPort() const {
    return m_settings.value("vnc/port", 5900).toInt();
}

void GlobalSetting::setVncPassword(const QString& password) {
    m_settings.setValue("vnc/password", password);
}

QString GlobalSetting::getVncPassword() const {
    return m_settings.value("vnc/password", QString()).toString();
}

void GlobalSetting::setVncBindAddress(const QString& address) {
    m_settings.setValue("vnc/bindAddress", address);
}

QString GlobalSetting::getVncBindAddress() const {
    return m_settings.value("vnc/bindAddress", QStringLiteral("0.0.0.0")).toString();
}

void GlobalSetting::setVncFps(int fps) {
    m_settings.setValue("vnc/fps", fps);
}

int GlobalSetting::getVncFps() const {
    return m_settings.value("vnc/fps", 20).toInt();
}

void GlobalSetting::setVncEncoding(const QString& encoding) {
    m_settings.setValue("vnc/encoding", encoding);
}

QString GlobalSetting::getVncEncoding() const {
    return m_settings.value("vnc/encoding", QStringLiteral("auto")).toString();
}

void GlobalSetting::setVncHardwareJpeg(bool enabled) {
    m_settings.setValue("vnc/hardwareJpeg", enabled);
}

bool GlobalSetting::getVncHardwareJpeg() const {
    return m_settings.value("vnc/hardwareJpeg", true).toBool();
}

void GlobalSetting::setVncJpegQuality(int quality) {
    m_settings.setValue("vnc/jpegQuality", qBound(1, quality, 95));
}

int GlobalSetting::getVncJpegQuality() const {
    return m_settings.value("vnc/jpegQuality", 75).toInt();
}

// ============================================================================
// WebRTC Server Settings
// ============================================================================

void GlobalSetting::setWebRtcEnabled(bool enabled) {
    m_settings.setValue("webrtc/enabled", enabled);
}

bool GlobalSetting::getWebRtcEnabled() const {
    return m_settings.value("webrtc/enabled", false).toBool();
}

void GlobalSetting::setWebRtcPort(int port) {
    m_settings.setValue("webrtc/port", port);
}

int GlobalSetting::getWebRtcPort() const {
    return m_settings.value("webrtc/port", 8090).toInt();
}

void GlobalSetting::setWebRtcBindAddress(const QString& address) {
    m_settings.setValue("webrtc/bindAddress", address);
}

QString GlobalSetting::getWebRtcBindAddress() const {
    return m_settings.value("webrtc/bindAddress", QStringLiteral("0.0.0.0")).toString();
}

void GlobalSetting::setWebRtcAccessToken(const QString& token) {
    // Persisted so the browser URL stays valid across restarts (same as the
    // Android app's SharedPreferences-backed token).
    m_settings.setValue("webrtc/accessToken", token.trimmed());
}

QString GlobalSetting::getWebRtcAccessToken() const {
    return m_settings.value("webrtc/accessToken", QString()).toString();
}

void GlobalSetting::setWebRtcFps(int fps) {
    m_settings.setValue("webrtc/fps", qBound(1, fps, 60));
}

int GlobalSetting::getWebRtcFps() const {
    return m_settings.value("webrtc/fps", 25).toInt();
}

void GlobalSetting::setWebRtcWidth(int width) {
    m_settings.setValue("webrtc/width", qBound(160, width, 3840));
}

int GlobalSetting::getWebRtcWidth() const {
    return m_settings.value("webrtc/width", 1280).toInt();
}

void GlobalSetting::setWebRtcHeight(int height) {
    m_settings.setValue("webrtc/height", qBound(120, height, 2160));
}

int GlobalSetting::getWebRtcHeight() const {
    return m_settings.value("webrtc/height", 720).toInt();
}

void GlobalSetting::setWebRtcBitrateKbps(int kbps) {
    m_settings.setValue("webrtc/bitrateKbps", qBound(100, kbps, 50000));
}

int GlobalSetting::getWebRtcBitrateKbps() const {
    return m_settings.value("webrtc/bitrateKbps", 4000).toInt();
}

void GlobalSetting::setWebRtcEncoder(const QString& encoder) {
    const QString e = encoder.trimmed().toLower();
    m_settings.setValue("webrtc/encoder",
                        (e == QLatin1String("vp8") || e == QLatin1String("h264"))
                            ? e : QStringLiteral("auto"));
}

QString GlobalSetting::getWebRtcEncoder() const {
    return m_settings.value("webrtc/encoder", QStringLiteral("auto")).toString();
}

void GlobalSetting::setWebRtcHardwareH264(bool enabled) {
    m_settings.setValue("webrtc/hardwareH264", enabled);
}

bool GlobalSetting::getWebRtcHardwareH264() const {
    return m_settings.value("webrtc/hardwareH264", true).toBool();
}

void GlobalSetting::setWebRtcStunServer(const QString& server) {
    m_settings.setValue("webrtc/stunServer", server.trimmed());
}

QString GlobalSetting::getWebRtcStunServer() const {
    return m_settings.value("webrtc/stunServer",
                            QStringLiteral("stun:stun.l.google.com:19302")).toString();
}

// ============================================================================
// RustDesk Server Settings
// ============================================================================

void GlobalSetting::setRustDeskEnabled(bool enabled) {
    m_settings.setValue("rustdesk/enabled", enabled);
}

bool GlobalSetting::getRustDeskEnabled() const {
    return m_settings.value("rustdesk/enabled", false).toBool();
}

void GlobalSetting::setRustDeskPort(int port) {
    m_settings.setValue("rustdesk/port", port);
}

int GlobalSetting::getRustDeskPort() const {
    return m_settings.value("rustdesk/port", 21118).toInt();
}

void GlobalSetting::setRustDeskBindAddress(const QString& address) {
    m_settings.setValue("rustdesk/bindAddress", address);
}

QString GlobalSetting::getRustDeskBindAddress() const {
    return m_settings.value("rustdesk/bindAddress", QStringLiteral("0.0.0.0")).toString();
}

void GlobalSetting::setRustDeskPassword(const QString& password) {
    m_settings.setValue("rustdesk/password", password);
}

QString GlobalSetting::getRustDeskPassword() const {
    return m_settings.value("rustdesk/password", QString()).toString();
}

void GlobalSetting::setRustDeskFps(int fps) {
    m_settings.setValue("rustdesk/fps", qBound(1, fps, 60));
}

int GlobalSetting::getRustDeskFps() const {
    return m_settings.value("rustdesk/fps", 20).toInt();
}

void GlobalSetting::setRustDeskGopSeconds(int seconds) {
    m_settings.setValue("rustdesk/gopSeconds", qBound(1, seconds, 10));
}

int GlobalSetting::getRustDeskGopSeconds() const {
    return m_settings.value("rustdesk/gopSeconds", 3).toInt();
}

void GlobalSetting::setRustDeskQuality(const QString& quality) {
    const QString q = quality.trimmed().toLower();
    m_settings.setValue("rustdesk/quality",
                        (q == QLatin1String("low") || q == QLatin1String("best"))
                            ? q : QStringLiteral("balanced"));
}

QString GlobalSetting::getRustDeskQuality() const {
    return m_settings.value("rustdesk/quality", QStringLiteral("balanced")).toString();
}

void GlobalSetting::setRustDeskCodec(const QString& codec) {
    const QString c = codec.trimmed().toLower();
    m_settings.setValue("rustdesk/codec",
                        (c == QLatin1String("h264") || c == QLatin1String("vp8") || c == QLatin1String("h265"))
                            ? c : QStringLiteral("auto"));
}

QString GlobalSetting::getRustDeskCodec() const {
    return m_settings.value("rustdesk/codec", QStringLiteral("auto")).toString();
}

void GlobalSetting::setRustDeskHardwareH264(bool enabled) {
    m_settings.setValue("rustdesk/hardwareH264", enabled);
}

bool GlobalSetting::getRustDeskHardwareH264() const {
    return m_settings.value("rustdesk/hardwareH264", true).toBool();
}

void GlobalSetting::setRustDeskRelayEnabled(bool enabled) {
    m_settings.setValue("rustdesk/relayEnabled", enabled);
}

bool GlobalSetting::getRustDeskRelayEnabled() const {
    return m_settings.value("rustdesk/relayEnabled", false).toBool();
}

void GlobalSetting::setRustDeskIdServer(const QString& server) {
    m_settings.setValue("rustdesk/idServer", server.trimmed());
}

QString GlobalSetting::getRustDeskIdServer() const {
    return m_settings.value("rustdesk/idServer", QString()).toString();
}

void GlobalSetting::setRustDeskRelayServer(const QString& server) {
    m_settings.setValue("rustdesk/relayServer", server.trimmed());
}

QString GlobalSetting::getRustDeskRelayServer() const {
    return m_settings.value("rustdesk/relayServer", QString()).toString();
}

void GlobalSetting::setRustDeskKey(const QString& key) {
    m_settings.setValue("rustdesk/key", key.trimmed());
}

QString GlobalSetting::getRustDeskKey() const {
    return m_settings.value("rustdesk/key", QString()).toString();
}

void GlobalSetting::setRustDeskDeviceId(const QString& id) {
    m_settings.setValue("rustdesk/deviceId", id.trimmed());
}

QString GlobalSetting::getRustDeskDeviceId() const {
    return m_settings.value("rustdesk/deviceId", QString()).toString();
}

void GlobalSetting::setRustDeskUuidHex(const QString& uuid) {
    m_settings.setValue("rustdesk/uuidHex", uuid.trimmed());
}

QString GlobalSetting::getRustDeskUuidHex() const {
    return m_settings.value("rustdesk/uuidHex", QString()).toString();
}

void GlobalSetting::setRustDeskSignSeedHex(const QString& seed) {
    m_settings.setValue("rustdesk/signSeedHex", seed.trimmed());
}

QString GlobalSetting::getRustDeskSignSeedHex() const {
    return m_settings.value("rustdesk/signSeedHex", QString()).toString();
}

void GlobalSetting::setMjpegDecoder(const QString& mode) {
    const QString m = mode.trimmed().toLower();
    m_settings.setValue("video/mjpegDecoder",
                        (m == QLatin1String("v4l2m2m") || m == QLatin1String("hardware"))
                            ? QStringLiteral("v4l2m2m")
                            : (m == QLatin1String("software") ? QStringLiteral("software")
                                                             : QStringLiteral("auto")));
}

QString GlobalSetting::getMjpegDecoder() const {
    return m_settings.value("video/mjpegDecoder", QStringLiteral("auto")).toString();
}

// ============================================================================
// AI Chat Settings
// ============================================================================

void GlobalSetting::setChatApiBaseURL(const QString &url) {
    m_settings.setValue("chat/apiBaseURL", url);
}

QString GlobalSetting::getChatApiBaseURL() const {
    return m_settings.value("chat/apiBaseURL", "https://api.openai.com/v1").toString();
}

void GlobalSetting::setChatApiKey(const QString &key) {
    m_settings.setValue("chat/apiKey", key);
}

QString GlobalSetting::getChatApiKey() const {
    // Also check environment variable as fallback
    QString key = m_settings.value("chat/apiKey", "").toString();
    if (key.isEmpty()) {
        key = QString::fromUtf8(qgetenv("OPENAI_API_KEY"));
    }
    return key;
}

void GlobalSetting::setChatModel(const QString &model) {
    m_settings.setValue("chat/model", model);
}

QString GlobalSetting::getChatModel() const {
    return m_settings.value("chat/model", "gpt-4o-mini").toString();
}

void GlobalSetting::setChatTargetSystem(const QString &system) {
    const QString current = m_settings.value("chat/targetSystem", "linux").toString();
    if (current != system) {
        m_settings.setValue("chat/targetSystem", system);
        emit chatTargetSystemChanged(system);
    }
}

QString GlobalSetting::getChatTargetSystem() const {
    return m_settings.value("chat/targetSystem", "linux").toString();
}

void GlobalSetting::setChatAgentMaxIterations(int max) {
    m_settings.setValue("chat/agentMaxIterations", qBound(1, max, 30));
}

int GlobalSetting::getChatAgentMaxIterations() const {
    return qBound(1, m_settings.value("chat/agentMaxIterations", 10).toInt(), 30);
}

void GlobalSetting::setChatAgenticModeEnabled(bool enabled) {
    m_settings.setValue("chat/agenticMode", enabled);
}

bool GlobalSetting::getChatAgenticModeEnabled() const {
    return m_settings.value("chat/agenticMode", false).toBool();
}

void GlobalSetting::setChatPlannerModeEnabled(bool enabled) {
    m_settings.setValue("chat/plannerMode", enabled);
}

bool GlobalSetting::getChatPlannerModeEnabled() const {
    return m_settings.value("chat/plannerMode", false).toBool();
}

void GlobalSetting::setChatGuideModeEnabled(bool enabled) {
    m_settings.setValue("chat/guideMode", enabled);
}

bool GlobalSetting::getChatGuideModeEnabled() const {
    return m_settings.value("chat/guideMode", false).toBool();
}

void GlobalSetting::setChatSystemPrompt(const QString &prompt) {
    m_settings.setValue("chat/systemPrompt", prompt);
}

QString GlobalSetting::getChatSystemPrompt() const {
    return m_settings.value("chat/systemPrompt", getDefaultPrompt("systemPrompt")).toString();
}

void GlobalSetting::setChatPlannerPrompt(const QString &prompt) {
    m_settings.setValue("chat/plannerPrompt", prompt);
}

QString GlobalSetting::getChatPlannerPrompt() const {
    return m_settings.value("chat/plannerPrompt", getDefaultPrompt("plannerPrompt")).toString();
}

void GlobalSetting::setChatScreenTaskPrompt(const QString &prompt) {
    m_settings.setValue("chat/screenTaskPrompt", prompt);
}

QString GlobalSetting::getChatScreenTaskPrompt() const {
    return m_settings.value("chat/screenTaskPrompt", getDefaultPrompt("screenTaskPrompt")).toString();
}

void GlobalSetting::setChatTypingTaskPrompt(const QString &prompt) {
    m_settings.setValue("chat/typingTaskPrompt", prompt);
}

QString GlobalSetting::getChatTypingTaskPrompt() const {
    return m_settings.value("chat/typingTaskPrompt", getDefaultPrompt("typingTaskPrompt")).toString();
}

void GlobalSetting::setChatGuidePrompt(const QString &prompt) {
    m_settings.setValue("chat/guidePrompt", prompt);
}

QString GlobalSetting::getChatGuidePrompt() const {
    return m_settings.value("chat/guidePrompt", getDefaultPrompt("guidePrompt")).toString();
}

void GlobalSetting::setChatWindowVisible(bool visible) {
    m_settings.setValue("chat/windowVisible", visible);
}

bool GlobalSetting::getChatWindowVisible() const {
    return m_settings.value("chat/windowVisible", false).toBool();
}

void GlobalSetting::setChatWindowWidth(int width) {
    m_settings.setValue("chat/windowWidth", qBound(320, width, 800));
}

int GlobalSetting::getChatWindowWidth() const {
    return qBound(320, m_settings.value("chat/windowWidth", 420).toInt(), 800);
}

void GlobalSetting::setChatDockSide(const QString &side) {
    m_settings.setValue("chat/dockSide", side);
}

QString GlobalSetting::getChatDockSide() const {
    return m_settings.value("chat/dockSide", "right").toString();
}

void GlobalSetting::setChatTypingDelayMs(int ms) {
    m_settings.setValue("chat/typingDelayMs", qBound(0, ms, 1000));
}

int GlobalSetting::getChatTypingDelayMs() const {
    return qBound(0, m_settings.value("chat/typingDelayMs", 20).toInt(), 1000);
}

void GlobalSetting::setChatBatchSize(int size) {
    m_settings.setValue("chat/batchSize", qBound(1, size, 50));
}

int GlobalSetting::getChatBatchSize() const {
    return qBound(1, m_settings.value("chat/batchSize", 5).toInt(), 50);
}

void GlobalSetting::setChatMouseToKeyboardDelayMs(int ms) {
    m_settings.setValue("chat/mouseToKeyboardDelayMs", qBound(0, ms, 5000));
}

int GlobalSetting::getChatMouseToKeyboardDelayMs() const {
    return qBound(0, m_settings.value("chat/mouseToKeyboardDelayMs", 800).toInt(), 5000);
}

void GlobalSetting::setChatPostKeyboardSettleMs(int ms) {
    m_settings.setValue("chat/postKeyboardSettleMs", qBound(0, ms, 5000));
}

int GlobalSetting::getChatPostKeyboardSettleMs() const {
    return qBound(0, m_settings.value("chat/postKeyboardSettleMs", 400).toInt(), 5000);
}

void GlobalSetting::setChatPreCaptureDelayMs(int ms) {
    m_settings.setValue("chat/preCaptureDelayMs", qBound(0, ms, 5000));
}

int GlobalSetting::getChatPreCaptureDelayMs() const {
    return qBound(0, m_settings.value("chat/preCaptureDelayMs", 400).toInt(), 5000);
}

void GlobalSetting::setChatInitialTypingDelayMs(int ms) {
    m_settings.setValue("chat/initialTypingDelayMs", qBound(0, ms, 5000));
}

int GlobalSetting::getChatInitialTypingDelayMs() const {
    return qBound(0, m_settings.value("chat/initialTypingDelayMs", 500).toInt(), 5000);
}

// AI Chat tool enable/disable settings
void GlobalSetting::setChatToolEnabled(const QString &tool, bool enabled) {
    m_settings.setValue(QString("chat/tools/%1").arg(tool), enabled);
}

bool GlobalSetting::getChatToolEnabled(const QString &tool) const {
    // Default to enabled for all tools
    return m_settings.value(QString("chat/tools/%1").arg(tool), true).toBool();
}

QMap<QString, bool> GlobalSetting::getChatAllToolsEnabled() const {
    QMap<QString, bool> tools;
    // Get all known tools and their enabled state
    QStringList toolNames = {
        "capture_screen", "screen_to_markdown", "screen_diff", "navigate_to_menu_item",
        "move_mouse", "left_click", "right_click", "double_click", "left_drag",
        "type_text", "press_key", "repeat_key",
        "start_recording", "stop_recording",
        "run_bash", "set_target_system",
        "detect_cursor", "web_search", "web_fetch",
        "run_command_and_wait", "reboot_to_bios",
        "schedule_task", "list_scheduled_tasks", "cancel_scheduled_task"
    };
    for (const QString &tool : toolNames) {
        tools[tool] = getChatToolEnabled(tool);
    }
    return tools;
}

void GlobalSetting::setChatAllToolsEnabled(const QMap<QString, bool> &tools) {
    for (auto it = tools.begin(); it != tools.end(); ++it) {
        setChatToolEnabled(it.key(), it.value());
    }
}

// ============================================================================
// AI Chat Web Search Provider Settings
// ============================================================================

void GlobalSetting::setChatWebSearchProviders(const QStringList &providerIds) {
    m_settings.setValue("chat/webSearchProviders", providerIds);
}

QStringList GlobalSetting::getChatWebSearchProviders() const {
    // Default order: Exa (best quality, free anonymous MCP), Parallel (free anonymous MCP),
    // then DuckDuckGo and Wikipedia as fallbacks
    QStringList defaults = {"exa", "parallel", "duckduckgo", "wikipedia"};
    return m_settings.value("chat/webSearchProviders", defaults).toStringList();
}

void GlobalSetting::setChatExaApiKey(const QString &key) {
    m_settings.setValue("chat/exaApiKey", key);
}

QString GlobalSetting::getChatExaApiKey() const {
    // Also check environment variable as fallback
    QString key = m_settings.value("chat/exaApiKey", "").toString();
    if (key.isEmpty()) {
        key = QString::fromUtf8(qgetenv("EXA_API_KEY"));
    }
    return key;
}

void GlobalSetting::setChatParallelApiKey(const QString &key) {
    m_settings.setValue("chat/parallelApiKey", key);
}

QString GlobalSetting::getChatParallelApiKey() const {
    // Also check environment variable as fallback
    QString key = m_settings.value("chat/parallelApiKey", "").toString();
    if (key.isEmpty()) {
        key = QString::fromUtf8(qgetenv("PARALLEL_API_KEY"));
    }
    return key;
}
