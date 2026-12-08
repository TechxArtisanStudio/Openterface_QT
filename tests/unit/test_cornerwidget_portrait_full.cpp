#include <QtTest>
#include <QApplication>
#include <QWidget>
#include <QMainWindow>
#include <QMenuBar>
#include "ui/cornerwidget/cornerwidgetmanager.h"

class TestCornerWidgetPortrait : public QObject
{
    Q_OBJECT

private slots:
    void testPortraitModeWidgetBehavior();
    void testLandscapeModeWidgetBehavior();
    void testVeryNarrowPortrait();
    void testFullScreenPortraitMode();
    void testAspectRatioBoundary();
};

void TestCornerWidgetPortrait::testPortraitModeWidgetBehavior()
{
    QMainWindow mainWindow;
    mainWindow.resize(400, 800);
    
    QMenuBar menuBar(&mainWindow);
    mainWindow.setMenuBar(&menuBar);
    
    CornerWidgetManager cornerWidgetManager(&mainWindow);
    cornerWidgetManager.setMenuBar(&menuBar);
    
    // 显示窗口以使 widget 可见
    mainWindow.show();
    
    cornerWidgetManager.updatePosition(400, 800, menuBar.height(), false, true);
    
    QWidget* cornerWidget = cornerWidgetManager.getCornerWidget();
    QVERIFY(cornerWidget != nullptr);
    QVERIFY(!cornerWidget->isVisible());
    
    qDebug() << "Portrait mode widget behavior test - PASS";
}

void TestCornerWidgetPortrait::testLandscapeModeWidgetBehavior()
{
    QMainWindow mainWindow;
    mainWindow.resize(1200, 800);
    
    QMenuBar menuBar(&mainWindow);
    mainWindow.setMenuBar(&menuBar);
    
    CornerWidgetManager cornerWidgetManager(&mainWindow);
    cornerWidgetManager.setMenuBar(&menuBar);
    
    // 显示窗口以使 widget 可见
    mainWindow.show();
    
    cornerWidgetManager.updatePosition(1200, 800, menuBar.height(), false, false);
    
    QWidget* cornerWidget = cornerWidgetManager.getCornerWidget();
    QVERIFY(cornerWidget != nullptr);
    QVERIFY(cornerWidget->isVisible());
    
    qDebug() << "Landscape mode widget behavior test - PASS";
}

void TestCornerWidgetPortrait::testVeryNarrowPortrait()
{
    QMainWindow mainWindow;
    mainWindow.resize(300, 600);
    
    QMenuBar menuBar(&mainWindow);
    mainWindow.setMenuBar(&menuBar);
    
    CornerWidgetManager cornerWidgetManager(&mainWindow);
    cornerWidgetManager.setMenuBar(&menuBar);
    
    // 显示窗口以使 widget 可见
    mainWindow.show();
    
    cornerWidgetManager.updatePosition(300, 600, menuBar.height(), false, true);
    
    QWidget* cornerWidget = cornerWidgetManager.getCornerWidget();
    QVERIFY(cornerWidget != nullptr);
    QVERIFY(!cornerWidget->isVisible());
    
    qDebug() << "Very narrow portrait test - PASS";
}

void TestCornerWidgetPortrait::testFullScreenPortraitMode()
{
    QMainWindow mainWindow;
    mainWindow.resize(400, 800);
    
    QMenuBar menuBar(&mainWindow);
    mainWindow.setMenuBar(&menuBar);
    
    CornerWidgetManager cornerWidgetManager(&mainWindow);
    cornerWidgetManager.setMenuBar(&menuBar);
    
    // 显示窗口以使 widget 可见
    mainWindow.show();
    
    cornerWidgetManager.updatePosition(400, 800, menuBar.height(), true, true);
    
    QWidget* cornerWidget = cornerWidgetManager.getCornerWidget();
    QVERIFY(cornerWidget != nullptr);
    QVERIFY(cornerWidget->isVisible());
    
    qDebug() << "Fullscreen portrait test - PASS";
}

void TestCornerWidgetPortrait::testAspectRatioBoundary()
{
    QMainWindow mainWindow;
    mainWindow.resize(500, 500);
    
    QMenuBar menuBar(&mainWindow);
    mainWindow.setMenuBar(&menuBar);
    
    CornerWidgetManager cornerWidgetManager(&mainWindow);
    cornerWidgetManager.setMenuBar(&menuBar);
    
    // 显示窗口以使 widget 可见
    mainWindow.show();
    
    cornerWidgetManager.updatePosition(500, 500, menuBar.height(), false, false);
    
    QWidget* cornerWidget = cornerWidgetManager.getCornerWidget();
    QVERIFY(cornerWidget->isVisible());
    
    qDebug() << "Aspect ratio boundary test - PASS";
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    TestCornerWidgetPortrait tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_cornerwidget_portrait_full.moc"