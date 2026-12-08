#include <QtTest>
#include <QWidget>
#include "ui/cornerwidget/cornerwidgetmanager.h"

class TestSimpleCornerWidget : public QObject
{
    Q_OBJECT

private slots:
    void testWidgetCreation()
    {
        QWidget parent;
        CornerWidgetManager manager(&parent);
        
        QWidget* cornerWidget = manager.getCornerWidget();
        QVERIFY(cornerWidget != nullptr);
        
        qDebug() << "Widget created successfully";
    }
    
    void testWidgetVisibility()
    {
        QWidget parent;
        CornerWidgetManager manager(&parent);
        
        QWidget* cornerWidget = manager.getCornerWidget();
        
        // 默认情况下，widget 应该可见
        QVERIFY(cornerWidget->isVisible());
        
        qDebug() << "Default visibility: " << cornerWidget->isVisible();
    }
    
    void testPortraitMode()
    {
        QWidget parent;
        parent.show(); // 显示父窗口
        
        CornerWidgetManager manager(&parent);
        manager.updatePosition(400, 800, 30, false, true); // 竖屏模式
        
        QWidget* cornerWidget = manager.getCornerWidget();
        
        // 竖屏模式下，水平 widget 应该隐藏
        QVERIFY(!cornerWidget->isVisible());
        
        qDebug() << "Portrait mode visibility: " << cornerWidget->isVisible();
    }
    
    void testLandscapeMode()
    {
        QWidget parent;
        parent.show();
        
        CornerWidgetManager manager(&parent);
        manager.updatePosition(1200, 800, 30, false, false); // 横屏模式
        
        QWidget* cornerWidget = manager.getCornerWidget();
        
        // 横屏模式下，widget 应该可见
        QVERIFY(cornerWidget->isVisible());
        
        qDebug() << "Landscape mode visibility: " << cornerWidget->isVisible();
    }
};

QTEST_MAIN(TestSimpleCornerWidget)
#include "test_simple_corner_widget.moc"
