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

#include "videopane.h"
#include "host/HostManager.h"
#include "inputhandler.h"
#include "../global.h"
#include "globalsetting.h"
#include "../SysKeyBlocker/SystemKeyBlocker.h"

#include <QtWidgets>
#include <QtMultimedia>
#include <QtMultimediaWidgets>
#include <QDebug>
#include <QTimer>
#include <QPropertyAnimation>
#include <QGraphicsOpacityEffect>
#include <cmath>

#ifdef Q_OS_LINUX
#include <X11/Xlib.h>
// Undefine X11 macros that conflict with Qt enum names
#undef KeyPress
#undef KeyRelease
#endif

#include "log/opflogging.h"
OPF_LOGGING_CATEGORY(log_ui_video, "opf.ui.video")

VideoPane::VideoPane(QWidget *parent) : QGraphicsView(parent),
    m_inputHandler(new InputHandler(this, this)),
    escTimer(new QTimer(this)),
    m_isCameraSwitching(false),
    m_scene(new QGraphicsScene(this)),
    m_videoItem(nullptr),
    m_pixmapItem(nullptr),
    m_aspectRatioMode(Qt::KeepAspectRatio),
    m_scaleFactor(1.0),
    m_originalVideoSize(QSize(GlobalVar::instance().getWinWidth(), GlobalVar::instance().getWinHeight())),
    m_maintainAspectRatio(true),
    m_directGStreamerMode(false),
    m_overlayWidget(nullptr),
    m_lastGStreamerUpdateTime(0),
    m_directFFmpegMode(false),
    m_lastViewportSize(QSize()),
    m_frameIsViewportSized(false),
    m_activeContentRect(0.0, 0.0, 1.0, 1.0),
    m_activeContentFrameSize(),
    m_activeContentInputSize(),
    m_activeContentDecided(false),
    m_activeContentCheckCounter(0),
    m_zoomHintLabel(nullptr),
    m_zoomHintShown(false),
    m_zoomHintTimer(nullptr)
{
    qDebug(log_ui_video) << "VideoPane init...";
    
    // Set up the graphics scene
    setupScene();
    
    // Create and initialize the video item
    m_videoItem = new QGraphicsVideoItem();
    m_scene->addItem(m_videoItem);
    m_videoItem->setZValue(0); // Below pixmap item
    
    // Initialize coordinate offset correction values
    m_zoomOffsetCorrectionX = 5;
    m_zoomOffsetCorrectionY = 5;
    
    // Configure the graphics view
    setScene(m_scene);
    setDragMode(QGraphicsView::NoDrag);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    
    // ============ OPTIMIZED RENDERING FOR VIDEO STREAMING ============
    // Load rendering quality settings from user preferences
    // These settings control video display quality and can be configured in Settings > Video
    bool enableAntialiasing = GlobalSetting::instance().getVideoAntialiasing();
    bool enableTextAntialiasing = GlobalSetting::instance().getVideoTextAntialiasing();
    bool enableSmoothTransform = GlobalSetting::instance().getVideoSmoothTransform();
    
    setRenderHint(QPainter::Antialiasing, enableAntialiasing);
    setRenderHint(QPainter::SmoothPixmapTransform, enableSmoothTransform);
    setRenderHint(QPainter::TextAntialiasing, enableTextAntialiasing);
    
    qDebug(log_ui_video) << "VideoPane rendering settings:"
                         << "Antialiasing =" << enableAntialiasing
                         << "TextAntialiasing =" << enableTextAntialiasing
                         << "SmoothTransform =" << enableSmoothTransform;
    
    // record default quality state
    m_highQualityRendering = enableAntialiasing && enableTextAntialiasing;

    // IMPORTANT: Do NOT use DontAdjustForAntialiasing as it degrades quality
    // We keep antialiasing adjustments enabled for better text rendering
    setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, false);
    
    // CRITICAL FIX: Use MinimalViewportUpdate for better video streaming performance
    // FullViewportUpdate can cause update batching that leads to freezing
    setViewportUpdateMode(QGraphicsView::MinimalViewportUpdate);
    
    // CRITICAL FIX: Disable cache for video streaming to prevent stale frames
    // CacheBackground can hold old frames and prevent updates
    setCacheMode(QGraphicsView::CacheNone);

    // Use center alignment so video content is always centered in the viewport.
    // When the scene rect is smaller than the viewport, AlignCenter places the
    // scene content in the center of the view — eliminating black bars on the
    // right/bottom when the video aspect ratio doesn't match the window aspect ratio.
    setAlignment(Qt::AlignCenter);

    this->setMouseTracking(true);
    // QGraphicsView delivers mouse events to its viewport child, not to the
    // view itself. Tracking must be enabled on the viewport, otherwise Qt only
    // sends MouseMove while a button is held and hover movement never reaches
    // InputHandler (clicks keep working, absolute cursor tracking does not).
    viewport()->setMouseTracking(true);
    this->installEventFilter(m_inputHandler);
    this->setFocusPolicy(Qt::StrongFocus);
    relativeModeEnable = false;
    // Set up the timer
    connect(escTimer, &QTimer::timeout, this, &VideoPane::showHostMouse);
    
    // Initialize zoom hint label
    m_zoomHintLabel = new QLabel(this);
    m_zoomHintLabel->setText(tr("Shift + Arrow Keys to move viewport"));
    m_zoomHintLabel->setStyleSheet(
        "QLabel { "
        "background-color: rgba(0, 0, 0, 180); "
        "color: white; "
        "padding: 10px 15px; "
        "border-radius: 5px; "
        "font-size: 14px; "
        "font-weight: bold; "
        "}"
    );
    m_zoomHintLabel->setAlignment(Qt::AlignCenter);
    m_zoomHintLabel->adjustSize();
    m_zoomHintLabel->move(10, 10); // Position at top-left corner
    m_zoomHintLabel->hide(); // Hidden by default
    m_zoomHintLabel->raise(); // Ensure it's on top
    
    // Initialize timer for fade out
    m_zoomHintTimer = new QTimer(this);
    m_zoomHintTimer->setSingleShot(true);
    connect(m_zoomHintTimer, &QTimer::timeout, this, &VideoPane::startZoomHintFadeOut);
}

VideoPane::~VideoPane()
{
    
    // 1. FIRST: Clean up overlay widget before anything else (to prevent event filter crashes)
    if (m_overlayWidget) {
        qCDebug(log_ui_video) << "VideoPane: Cleaning up overlay widget in destructor";
        m_overlayWidget->hide();
        // Do NOT call deleteLater here - it's already been called from stopCamera()
        // Just clear the pointer to prevent dangling reference
        m_overlayWidget = nullptr;
    }
    
    // 2. Remove event filter and stop input handler to prevent event processing
    if (m_inputHandler) {
        removeEventFilter(m_inputHandler);
        m_inputHandler->deleteLater(); // Use deleteLater for safer cleanup
        m_inputHandler = nullptr;
    }
    
    // 3. Stop timers
    if (escTimer) {
        escTimer->stop();
        escTimer->deleteLater();
        escTimer = nullptr;
    }
    
    if (m_zoomHintTimer) {
        m_zoomHintTimer->stop();
        m_zoomHintTimer->deleteLater();
        m_zoomHintTimer = nullptr;
    }
    
    if (m_zoomHintLabel) {
        m_zoomHintLabel->deleteLater();
        m_zoomHintLabel = nullptr;
    }
    
    // 4. Specific signal disconnection to prevent callbacks during destruction
    // Note: Do NOT use wildcard disconnect() as it causes crashes during app shutdown
    // when trying to disconnect from destroyed signals on partially-destroyed objects
    
    // 5. Clean up graphics items in correct order
    if (m_scene) {
        // Remove items from scene before deleting them
        if (m_videoItem) {
            m_scene->removeItem(m_videoItem);
            m_videoItem->deleteLater(); // Use deleteLater for graphics items
            m_videoItem = nullptr;
        }
        if (m_pixmapItem) {
            m_scene->removeItem(m_pixmapItem);
            m_pixmapItem = nullptr;
        }
        
        // Clear and delete scene
        m_scene->clear();
        m_scene->deleteLater();
        m_scene = nullptr;
    }

}

/*
    * This function is called when the focus is on the video pane and the user presses the Tab key.
    * This function is overridden to prevent the focus from moving to the next widget.
*/
bool VideoPane::focusNextPrevChild(bool /*next*/) {
    return false;
}

void VideoPane::setRenderQuality(bool highQuality)
{
    if (m_highQualityRendering == highQuality)
        return;
    m_highQualityRendering = highQuality;

    // toggle antialiasing hints for both general shapes and text
    setRenderHint(QPainter::Antialiasing, highQuality);
    setRenderHint(QPainter::TextAntialiasing, highQuality);
    setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, !highQuality);

    // changing quality may require a full repaint
    viewport()->update();
    qCDebug(log_ui_video) << "VideoPane: render quality set to" << (highQuality ? "high" : "low");
}

void VideoPane::moveMouseToCenter()
{
    // Temporarily disable the mouse event handling
    this->relativeModeEnable = false;

    // Move the mouse to the center of the window
    QCursor::setPos(this->mapToGlobal(QPoint(this->width() / 2, this->height() / 2)));
    lastX= this->width() / 2;
    lastY= this->height() / 2;

    this->relativeModeEnable = true;
}

void VideoPane::showHostMouse() {
    QCursor arrowCursor(Qt::ArrowCursor);
    this->setCursor(arrowCursor);
    this->relativeModeEnable = false;
}

void VideoPane::hideHostMouse() {
    // Hide the cursor
    QCursor blankCursor(Qt::BlankCursor);
    this->setCursor(blankCursor);
    this->relativeModeEnable = true;
}

void VideoPane::startEscTimer()
{
    escTimer->start(500); // 0.5 seconds
}

void VideoPane::stopEscTimer()
{
    escTimer->stop();
}

void VideoPane::onCameraDeviceSwitching(const QString& /*fromDevice*/, const QString& /*toDevice*/)
{
    // qCDebug(log_ui_video) << "VideoPane: Camera switching from" << fromDevice << "to" << toDevice;
    
    // Capture the current frame before switching
    captureCurrentFrame();
    
    // Set switching mode to display the last frame
    m_isCameraSwitching = true;
    
    // Force a repaint to show the captured frame
    update();
}

void VideoPane::onCameraDeviceSwitchComplete(const QString& device)
{
    qCDebug(log_ui_video) << "VideoPane: Camera switch complete to" << device;
    
    // Clear switching mode to resume normal video display
    m_isCameraSwitching = false;
    
    // Clear the captured frame
    m_lastFrame = QPixmap();
    
    // Handle visibility based on current mode
    if (m_directFFmpegMode) {
        // In FFmpeg mode, keep pixmap item visible and hide Qt video item
        if (m_videoItem) {
            m_videoItem->setVisible(false);
        }
        
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(true);
        }
    } else {
        // In normal Qt mode, show video item and hide pixmap item
        if (m_videoItem) {
            m_videoItem->setVisible(true);
        }
        
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(false);
        }
    }
    
    // Force a repaint to resume normal video display
    update();
    
}

void VideoPane::captureCurrentFrame()
{
    // Try multiple methods to capture the current frame
    if (this->isVisible() && this->size().isValid()) {
        // Method 1: Grab the graphics view content
        m_lastFrame = this->grab();
        
        // Method 2: If grab() failed or returned null, try to render the scene
        if (m_lastFrame.isNull() || m_lastFrame.size().isEmpty()) {
            m_lastFrame = QPixmap(this->size());
            m_lastFrame.fill(Qt::black); // Fill with black as fallback
            QPainter painter(&m_lastFrame);
            if (m_scene) {
                m_scene->render(&painter, this->rect(), this->rect());
            } else {
                this->render(&painter);
            }
        }
        
        qCDebug(log_ui_video) << "VideoPane: Captured frame" << m_lastFrame.size() << "for preservation during camera switch";
    } else {
        // Create a black fallback frame
        m_lastFrame = QPixmap(this->size().isEmpty() ? QSize(640, 480) : this->size());
        m_lastFrame.fill(Qt::black);
        qCDebug(log_ui_video) << "VideoPane: Created fallback black frame for camera switch";
    }
}

void VideoPane::paintEvent(QPaintEvent *event)
{
    if (m_remoteClientMode) {
        // Remote client takeover: paint the peer's frame ourselves, fitted and
        // centered in the viewport. The local camera scene items are bypassed.
        QPainter painter(viewport());
        painter.fillRect(viewport()->rect(), Qt::black);
        if (!m_remoteFrame.isNull()) {
            painter.setRenderHint(QPainter::SmoothPixmapTransform, m_highQualityRendering);
            painter.drawImage(remoteFrameTargetRect(), m_remoteFrame);
        }
        return;
    }

    // PERFORMANCE: Reduce redundant visibility checks and updates
    if (m_isCameraSwitching && !m_lastFrame.isNull()) {
        // During camera switching, show preserved frame using pixmap item
        if (!m_pixmapItem) {
            m_pixmapItem = m_scene->addPixmap(m_lastFrame);
            m_pixmapItem->setZValue(1); // Above video item
            m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                         : Qt::FastTransformation);
        } else {
            m_pixmapItem->setPixmap(m_lastFrame);
            m_pixmapItem->setVisible(true);
            m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                         : Qt::FastTransformation);
        }
        
        if (m_videoItem) {
            m_videoItem->setVisible(false);
        }
        
        qCDebug(log_ui_video) << "VideoPane: Displaying preserved frame during camera switch";
    } else if (m_directFFmpegMode) {
        // In FFmpeg mode, ensure pixmap item is visible and video item is hidden
        // PERFORMANCE: Only change visibility if actually needed
        if (m_pixmapItem && !m_pixmapItem->isVisible()) {
            m_pixmapItem->setVisible(true);
        }
        if (m_videoItem && m_videoItem->isVisible()) {
            m_videoItem->setVisible(false);
        }
        // PERFORMANCE: Remove excessive debug logging from paintEvent
        // qCDebug(log_ui_video) << "VideoPane: paintEvent - FFmpeg mode, pixmap visible:" 
        //                       << (m_pixmapItem ? m_pixmapItem->isVisible() : false);
    } else {
        // Normal video display mode
        // PERFORMANCE: Only change visibility if actually needed
        if (m_pixmapItem && m_pixmapItem->isVisible()) {
            m_pixmapItem->setVisible(false);
        }
        if (m_videoItem && !m_videoItem->isVisible()) {
            m_videoItem->setVisible(true);
        }
    }
    
    // Call the base class paintEvent
    QGraphicsView::paintEvent(event);
}

// QVideoWidget compatibility methods
void VideoPane::setAspectRatioMode(Qt::AspectRatioMode mode)
{
    m_aspectRatioMode = mode;
    m_maintainAspectRatio = (mode != Qt::IgnoreAspectRatio);
    updateVideoItemTransform();
}

Qt::AspectRatioMode VideoPane::aspectRatioMode() const
{
    return m_aspectRatioMode;
}

// QGraphicsView enhancement methods
void VideoPane::setVideoItem(QGraphicsVideoItem* videoItem)
{
    if (m_videoItem) {
        m_scene->removeItem(m_videoItem);
    }
    
    m_videoItem = videoItem;
    if (m_videoItem) {
        m_scene->addItem(m_videoItem);
        m_videoItem->setZValue(0); // Below pixmap item
        updateVideoItemTransform();
        updateScrollBarsAndSceneRect();
    }
}

QGraphicsVideoItem* VideoPane::videoItem() const
{
    return m_videoItem;
}

void VideoPane::resetZoom()
{
    m_scaleFactor = 1.0;
    resetTransform(); // Reset view transform
    updateVideoItemTransform();
    updateScrollBarsAndSceneRect();
    
    // Log zoom reset
    qCDebug(log_ui_video) << "Zoom reset: current zoom=" << m_scaleFactor
                         << "transform=" << transform();
}

void VideoPane::centerOn(const QPointF &pos)
{
    // Center the view on a specific scene point
    QGraphicsView::centerOn(pos);
    
    // Log centering for debugging
    static int centerCounter = 0;
    if (++centerCounter % 10 == 1) {
        qCDebug(log_ui_video) << "Centering view on:" << pos
                             << "scroll bars:" << QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    }
}

void VideoPane::zoomIn(double factor)
{
    // Check if this is the first zoom in (transitioning from 1.0 to > 1.0)
    bool wasNotZoomed = (m_scaleFactor <= 1.0);
    
    // Store the center point of the viewport before zooming
    QPointF centerPoint = mapToScene(viewport()->rect().center());
    
    // Apply zoom
    m_scaleFactor *= factor;
    scale(factor, factor);
    updateVideoItemTransform();
    updateScrollBarsAndSceneRect();
    
    // Center back on the same scene point to maintain focus during zoom
    centerOn(centerPoint);
    
    // Show hint if this is the first zoom in and hint hasn't been shown yet
    if (wasNotZoomed && m_scaleFactor > 1.0 && !m_zoomHintShown) {
        showZoomHint();
    }
    
    // Log zoom information
    qCDebug(log_ui_video) << "Zoom in: factor=" << factor << "current zoom=" << m_scaleFactor
                        << "view transform=" << transform() 
                        << "viewport size=" << viewport()->size()
                        << "centered on=" << centerPoint;
}

void VideoPane::zoomOut(double factor)
{
    // Store the center point of the viewport before zooming
    QPointF centerPoint = mapToScene(viewport()->rect().center());
    
    // Apply zoom
    m_scaleFactor *= factor;
    scale(factor, factor);
    updateVideoItemTransform();
    updateScrollBarsAndSceneRect();
    
    // Center back on the same scene point to maintain focus during zoom
    centerOn(centerPoint);
    
    // Log zoom information
    qCDebug(log_ui_video) << "Zoom out: factor=" << factor << "current zoom=" << m_scaleFactor
                        << "view transform=" << transform()
                        << "viewport size=" << viewport()->size()
                        << "centered on=" << centerPoint;
}

void VideoPane::fitToWindow()
{
    if (m_videoItem) {
        // Reset any existing transformations
        resetTransform();
        m_scaleFactor = 1.0;
        
        // Update the video item transform to fit the current view
        updateVideoItemTransform();
        updateScrollBarsAndSceneRect();
    }
}

void VideoPane::actualSize()
{
    resetZoom();
    if (m_videoItem) {
        centerVideoItem();
    }
}

void VideoPane::resizeEvent(QResizeEvent *event)
{
    QGraphicsView::resizeEvent(event);
    
    // Track viewport size changes and emit signal
    QSize newViewportSize = viewport()->size();
    if (m_lastViewportSize != newViewportSize) {
        m_lastViewportSize = newViewportSize;
        emit viewportSizeChanged(newViewportSize);
    }
    
    // If in FFmpeg direct mode and we have a pixmap, re-evaluate frame sizing so we can pre-scale to exact viewport
    if (m_remoteClientMode) {
        // Remote frames are painted directly from m_remoteFrame; just repaint
        // with the new viewport size and leave the local scene untouched.
        viewport()->update();
        return;
    }
    if (m_directFFmpegMode && m_pixmapItem && !m_pixmapItem->pixmap().isNull()) {
        // Re-run the update path with the currently displayed pixmap to keep 1:1 mapping on resize
        updateVideoFrame(m_pixmapItem->pixmap());
    }

    // Update item transform FIRST, then compute scene rect from the new transform.
    // Order matters: updateScrollBarsAndSceneRect() uses the item's current transform
    // to calculate content bounds, so the transform must be up-to-date.
    updateVideoItemTransform();

    // Update scene rect and scroll bars on resize
    updateScrollBarsAndSceneRect();
    
    // Update overlay widget geometry for direct GStreamer mode
    if (m_directGStreamerMode && m_overlayWidget) {
        if (viewport()) {
            m_overlayWidget->setGeometry(viewport()->rect());
        } else {
            m_overlayWidget->resize(size());
            qCDebug(log_ui_video) << "VideoPane: Resized GStreamer overlay widget to:" << size();
        }
        
        // The overlay is a child of the viewport, so it does not need top-level raising.
        emit videoPaneResized(m_overlayWidget->size());
    }
}

// Helper methods
void VideoPane::updateOverlayWidgetGeometry()
{
    if (!m_overlayWidget || !viewport()) {
        return;
    }

    QRect viewportRect = viewport()->rect();
    QRect newGeometry;
    if (m_scaleFactor > 1.0) {
        QSize scaledSize(qRound(viewportRect.width() * m_scaleFactor), qRound(viewportRect.height() * m_scaleFactor));
        QPointF sceneTopLeft = mapToScene(viewportRect.topLeft());
        int x = qRound(-sceneTopLeft.x() * m_scaleFactor);
        int y = qRound(-sceneTopLeft.y() * m_scaleFactor);
        newGeometry = QRect(x, y, scaledSize.width(), scaledSize.height());
    } else {
        newGeometry = viewportRect;
    }

    if (m_overlayWidget->geometry() != newGeometry) {
        m_overlayWidget->setGeometry(newGeometry);
    }
    m_overlayWidget->update();

    qCDebug(log_ui_video) << "VideoPane: Updated GStreamer overlay widget geometry to:" << m_overlayWidget->geometry();
}

void VideoPane::updateVideoItemTransform()
{
    QGraphicsItem* targetItem = nullptr;
    QRectF itemRect;

    if (m_directFFmpegMode && m_pixmapItem) {
        targetItem = m_pixmapItem;
        itemRect = m_pixmapItem->boundingRect();
    } else if (m_directGStreamerMode) {
        updateOverlayWidgetGeometry();
        return;
    } else if (m_videoItem) {
        targetItem = m_videoItem;
        itemRect = m_videoItem->boundingRect();
    }

    if (!targetItem) {
        return;
    }

    QRectF viewRect = viewport()->rect();
    if (itemRect.isEmpty() || viewRect.isEmpty()) return;

    QRectF normalizedRect(0, 0, itemRect.width(), itemRect.height());

    // if (m_directFFmpegMode) {
    //     qCDebug(log_ui_video) << "DEBUG transform: itemRect=" << itemRect
    //                          << "viewRect=" << viewRect
    //                          << "currentPos=" << targetItem->pos()
    //                          << "currentTransform=" << targetItem->transform()
    //                          << "scaleFactor=" << m_scaleFactor
    //                          << "frameIsViewportSized=" << m_frameIsViewportSized;
    // }

    // Compute scale to fit video within viewport while maintaining aspect ratio
    double scaleX = viewRect.width() / normalizedRect.width();
    double scaleY = viewRect.height() / normalizedRect.height();
    double scale = qMin(scaleX, scaleY);

    if (m_scaleFactor > 1.0) {
        scale *= m_scaleFactor;
    } else if (!m_maintainAspectRatio) {
        scaleX = viewRect.width() / normalizedRect.width();
        scaleY = viewRect.height() / normalizedRect.height();
    }

    // With AlignCenter set on the view, Qt handles content centering automatically.
    // We only need to set the scale in the item transform — no manual translation needed.
    // The scene rect (set by updateScrollBarsAndSceneRect) matches the content size,
    // and AlignCenter places it in the center of the viewport.
    if (m_directFFmpegMode) {
        // FFmpeg mode: use content-sized scene rect (updateScrollBarsAndSceneRect
        // will set it from the item's scene-space bounds), and just scale.
        QTransform transform;
        transform.scale(scale, scale);
        targetItem->setTransform(transform);
        targetItem->setPos(0, 0);
    } else if (m_maintainAspectRatio) {
        QTransform transform;
        transform.scale(scale, scale);
        targetItem->setTransform(transform);
        targetItem->setPos(0, 0);
    } else {
        QTransform transform;
        transform.scale(viewRect.width() / normalizedRect.width(), viewRect.height() / normalizedRect.height());
        targetItem->setTransform(transform);
        targetItem->setPos(0, 0);
    }
}

void VideoPane::centerVideoItem()
{
    // With Qt::AlignCenter set on the view, QGraphicsView automatically centers
    // the scene content within the viewport. Manual centering via setPos() would
    // double-center and cause offsets, so this function is intentionally a no-op.
}

void VideoPane::setupScene()
{
    if (!m_scene) {
        m_scene = new QGraphicsScene(this);
    }
    
    m_scene->setBackgroundBrush(QBrush(Qt::black));
    
    // Set initial scene size to match viewport
    m_scene->setSceneRect(viewport()->rect());
}

void VideoPane::updateScrollBarsAndSceneRect()
{
    // Get the actual video content size in SCENE coordinates (accounts for item
    // transform and device pixel ratio).  Using the item's LOCAL boundingRect()
    // here would be wrong on HiDPI displays (DPR > 1): the pixmap logical size is
    // physical_size / DPR, which is smaller than the viewport, causing AlignCenter
    // to push the content to the right side with a large black area on the left.
    QRectF contentRect;
    if (m_directFFmpegMode && m_pixmapItem) {
        contentRect = m_pixmapItem->mapToScene(m_pixmapItem->boundingRect()).boundingRect();
    } else if (m_videoItem) {
        contentRect = m_videoItem->mapToScene(m_videoItem->boundingRect()).boundingRect();
    }

    if (contentRect.isEmpty()) {
        // Fallback to viewport size if no content
        contentRect = viewport()->rect();
    }

    if (m_scaleFactor > 1.0) {
        // Enable scroll bars when zoomed in
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        
        if (m_scene) {
            QRectF zoomedSceneRect = contentRect;
            if (zoomedSceneRect.isEmpty()) {
                zoomedSceneRect = viewport()->rect();
            }
            // Use the item's scene-space bounds so scrollbars reflect the actual
            // zoomed video content correctly regardless of DPR.
            m_scene->setSceneRect(zoomedSceneRect);
            
            qCDebug(log_ui_video) << "Updated scene rect for zoom:" << zoomedSceneRect
                                 << "zoom factor:" << m_scaleFactor
                                 << "viewport:" << viewport()->rect();
        }
    } else {
        // Disable scroll bars when at normal zoom or below
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

        if (m_scene) {
            QRectF sceneRect = contentRect;
            if (sceneRect.isEmpty()) {
                sceneRect = viewport()->rect();
            }
            m_scene->setSceneRect(sceneRect);

            // qCDebug(log_ui_video) << "Scene rect (fit):" << sceneRect
            //                      << "viewport:" << viewport()->rect()
            //                      << "contentRect:" << contentRect
            //                      << "alignment:" << alignment();
        }
    }
}

QRectF VideoPane::getGStreamerVideoContentRect() const
{
    if (m_directGStreamerMode && m_overlayWidget && viewport()) {
        // Full area covered by the overlay, in viewport coordinates.
        const QRectF displayRect(QPointF(m_overlayWidget->mapTo(viewport(), QPoint(0, 0))),
                                 QSizeF(m_overlayWidget->size()));

        // In direct GStreamer mode, mouse coordinates should map to the part of
        // the overlay that is actually on screen, not the full widget geometry
        // if part of the overlay is clipped by the screen or the parent window.
        QRectF visibleRect = displayRect;

        QRect visibleLocal = m_overlayWidget->visibleRegion().boundingRect();
        if (visibleLocal.isValid() && visibleLocal.size() != m_overlayWidget->size()) {
            visibleRect = QRectF(QPointF(m_overlayWidget->mapTo(viewport(), visibleLocal.topLeft())),
                                 QSizeF(visibleLocal.size()));
        } else {
            QRect globalOverlayRect(m_overlayWidget->mapToGlobal(QPoint(0, 0)), m_overlayWidget->size());
            QScreen *screen = nullptr;
            if (QWindow *topWindow = window() ? window()->windowHandle() : nullptr) {
                screen = topWindow->screen();
            }
            if (!screen) {
                screen = QGuiApplication::primaryScreen();
            }

            if (screen) {
                QRect visibleGlobal = globalOverlayRect.intersected(screen->availableGeometry());
                if (visibleGlobal.isValid() && visibleGlobal.size() != globalOverlayRect.size()) {
                    visibleRect = QRectF(QPointF(viewport()->mapFromGlobal(visibleGlobal.topLeft())),
                                         QSizeF(visibleGlobal.size()));
                }
            }
        }

        // The pipeline scales the camera frame to the exact caps size
        // (videoscale with fixed width/height and pixel-aspect-ratio=1/1
        // stretches instead of adding borders), so the sink paints the whole
        // picture across this rectangle. Do not shrink it towards the camera
        // aspect ratio here: that would compress the mouse range and push the
        // target cursor outwards on both sides in fullscreen. Black bars baked
        // into the frame by the capture chip are compensated separately in
        // InputHandler::mapVideoPositionToAbsolute.
        return visibleRect;
    }

    if (viewport()) {
        return QRectF(viewport()->rect());
    }

    return QRectF();
}

QRectF VideoPane::computeActiveContentRectNormalized(const QSize& frameSize, const QSize& inputSize)
{
    const QRectF fullFrame(0.0, 0.0, 1.0, 1.0);

    if (frameSize.width() <= 0 || frameSize.height() <= 0 ||
        inputSize.width() <= 0 || inputSize.height() <= 0) {
        return fullFrame;
    }

    const double frameAspect = static_cast<double>(frameSize.width()) / frameSize.height();
    const double inputAspect = static_cast<double>(inputSize.width()) / inputSize.height();

    // Within rounding tolerance there is no padding to compensate.
    if (qAbs(frameAspect - inputAspect) < 0.01) {
        return fullFrame;
    }

    double width = 1.0;
    double height = 1.0;
    if (inputAspect < frameAspect) {
        // Signal is narrower than the frame: pillarboxed (bars left/right).
        width = inputAspect / frameAspect;
    } else {
        // Signal is wider than the frame: letterboxed (bars top/bottom).
        height = frameAspect / inputAspect;
    }

    return QRectF((1.0 - width) / 2.0, (1.0 - height) / 2.0, width, height);
}

namespace {

// Working resolution for the border scan. Small enough to scan cheaply, large
// enough to keep a couple of pixels of accuracy on the bars.
constexpr int kBarSampleWidth = 240;
constexpr int kBarDarkThreshold = 48;

bool isBlackPixel(QRgb pixel)
{
    return qRed(pixel) <= kBarDarkThreshold
        && qGreen(pixel) <= kBarDarkThreshold
        && qBlue(pixel) <= kBarDarkThreshold;
}

// A line belongs to a padding bar when (almost) all of its pixels are black.
// A few bright pixels are tolerated for compression noise.
bool lineIsBlack(const QImage& image, int index, bool vertical, int maxBright)
{
    int bright = 0;
    if (vertical) {
        for (int y = 0; y < image.height(); ++y) {
            const QRgb pixel = reinterpret_cast<const QRgb*>(image.constScanLine(y))[index];
            if (!isBlackPixel(pixel) && ++bright > maxBright) {
                return false;
            }
        }
        return true;
    }

    const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(index));
    for (int x = 0; x < image.width(); ++x) {
        if (!isBlackPixel(line[x]) && ++bright > maxBright) {
            return false;
        }
    }
    return true;
}

double brightRatioInRect(const QImage& image, const QRect& rect)
{
    if (rect.isEmpty()) {
        return 0.0;
    }
    qint64 total = 0;
    qint64 bright = 0;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = rect.left(); x <= rect.right(); ++x) {
            ++total;
            if (!isBlackPixel(line[x])) {
                ++bright;
            }
        }
    }
    return total > 0 ? static_cast<double>(bright) / total : 0.0;
}

QImage sampleFrameForBarScan(const QImage& image)
{
    QImage sample = image.width() > kBarSampleWidth
        ? image.scaledToWidth(kBarSampleWidth, Qt::SmoothTransformation)
        : image;
    if (sample.format() != QImage::Format_RGB32) {
        sample = sample.convertToFormat(QImage::Format_RGB32);
    }
    return sample;
}

} // namespace

void VideoPane::updateActiveContentRectFromFrame(const QImage& image)
{
    if (image.isNull()) {
        return;
    }

    const QRectF fullFrame(0.0, 0.0, 1.0, 1.0);
    const QSize inputSize(GlobalVar::instance().getInputWidth(),
                          GlobalVar::instance().getInputHeight());
    if (m_remoteClientMode) {
        // Remote desktop frames are full content: never trim them as padding bars.
        m_activeContentRect = fullFrame;
        m_activeContentDecided = true;
        m_activeContentFrameSize = image.size();
        m_activeContentInputSize = inputSize;
        return;
    }
    const QRectF expected = computeActiveContentRectNormalized(image.size(), inputSize);

    const bool sameInputs = (image.size() == m_activeContentFrameSize &&
                             inputSize == m_activeContentInputSize);
    if (!sameInputs) {
        m_activeContentFrameSize = image.size();
        m_activeContentInputSize = inputSize;
        m_activeContentRect = fullFrame;
        m_activeContentDecided = false;
        m_activeContentCheckCounter = 0;
    }

    if (m_activeContentDecided) {
        return;
    }

    if (expected == fullFrame) {
        // Stream and target have the same aspect ratio, so frame fractions and
        // desktop fractions coincide whatever the chip does.
        m_activeContentRect = fullFrame;
        m_activeContentDecided = true;
        return;
    }

    // Retry every 15th frame while the picture is still black.
    if (sameInputs && (m_activeContentCheckCounter++ % 15) != 0) {
        return;
    }

    const QImage sample = sampleFrameForBarScan(image);
    const int sw = sample.width();
    const int sh = sample.height();
    if (sw < 32 || sh < 32) {
        return;
    }

    // The aspect difference tells us which axis can carry padding; only that
    // axis is measured.
    const bool pillarboxExpected = expected.width() < 1.0;
    const double expectedBar = pillarboxExpected ? expected.left() : expected.top();
    const int extent = pillarboxExpected ? sw : sh;
    // Narrow portrait signals (e.g. 9:19.5) pad up to ~38% of the frame on
    // each side, so allow scanning beyond a third of the extent.
    const int limit = extent * 2 / 5;
    const int maxBright = qMax(1, (pillarboxExpected ? sh : sw) / 50);

    int startBar = 0;
    while (startBar < limit && lineIsBlack(sample, startBar, pillarboxExpected, maxBright)) {
        ++startBar;
    }
    int endBar = 0;
    while (endBar < limit && lineIsBlack(sample, extent - 1 - endBar, pillarboxExpected, maxBright)) {
        ++endBar;
    }

    // An all-black frame says nothing about where the bars are (the target may
    // still be booting), so wait for a picture before deciding. Bars alone
    // would otherwise swallow the whole frame and be rejected as implausible.
    if (brightRatioInRect(sample, sample.rect()) < 0.002) {
        return; // retry later
    }

    const double nearFraction = static_cast<double>(startBar) / extent;
    const double farFraction = static_cast<double>(endBar) / extent;

    if (qAbs(nearFraction - farFraction) > 0.03) {
        // Asymmetric border: that is target content, not chip padding.
        m_activeContentRect = fullFrame;
        m_activeContentDecided = true;
        return;
    }

    const double measuredBar = (nearFraction + farFraction) / 2.0;
    // The aspect-derived bar is only an estimate (the frame may be a stretched
    // window), so allow it to be off by half its own size before distrusting
    // the measurement.
    const double barTolerance = qMax(0.05, expectedBar * 0.5);
    if (measuredBar <= 0.005 || qAbs(measuredBar - expectedBar) > barTolerance) {
        // No bars where the aspect difference predicted them (the chip
        // stretches the signal), or bars that do not match the estimate.
        m_activeContentRect = fullFrame;
        m_activeContentDecided = true;
        qCInfo(log_ui_video) << "Active content rect: no padding bars in frame, using full frame"
                             << "frame:" << image.size() << "input:" << inputSize
                             << "expected bar:" << expectedBar << "measured:" << measuredBar;
        return;
    }

    const double width = pillarboxExpected ? 1.0 - 2.0 * measuredBar : 1.0;
    const double height = pillarboxExpected ? 1.0 : 1.0 - 2.0 * measuredBar;
    m_activeContentRect = QRectF((1.0 - width) / 2.0, (1.0 - height) / 2.0, width, height);
    m_activeContentDecided = true;

    qCInfo(log_ui_video) << "Active content rect: measured black padding bars"
                         << m_activeContentRect << "frame:" << image.size() << "input:" << inputSize;
}

QRectF VideoPane::getActiveContentRectNormalized() const
{
    if (m_directFFmpegMode) {
        // The frame-based display path crops the image to this rect before
        // showing it (see updateVideoFrameFromImage), so mouse positions
        // already refer to the content area.
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }

    if (m_activeContentDecided) {
        return m_activeContentRect;
    }

    // Frame-based rendering paths decide from the delivered pixels above and
    // stay identity until then. The Qt video item path never sees frames here,
    // so keep the aspect-based estimate for it.
    if (!m_directFFmpegMode && !m_directGStreamerMode && m_videoItem) {
        QSize frameSize = m_originalVideoSize;
        const QSizeF nativeSize = m_videoItem->nativeSize();
        if (!nativeSize.isEmpty()) {
            frameSize = nativeSize.toSize();
        }
        const QSize inputSize(GlobalVar::instance().getInputWidth(),
                              GlobalVar::instance().getInputHeight());
        return computeActiveContentRectNormalized(frameSize, inputSize);
    }

    return QRectF(0.0, 0.0, 1.0, 1.0);
}

QPointF VideoPane::getTransformedMousePosition(const QPoint& viewportPos)
{
    if (m_remoteClientMode) {
        // Map against the same fitted rect used to paint m_remoteFrame.
        if (m_remoteFrame.isNull()) {
            return QPointF(0.0, 0.0);
        }
        const QRectF target = remoteFrameTargetRect();
        if (target.width() <= 0.0 || target.height() <= 0.0) {
            return QPointF(0.0, 0.0);
        }
        const double nx = qBound(0.0, (viewportPos.x() - target.left()) / target.width(), 1.0);
        const double ny = qBound(0.0, (viewportPos.y() - target.top()) / target.height(), 1.0);
        return QPointF(nx * m_remoteFrame.width(), ny * m_remoteFrame.height());
    }

    // qCDebug(log_ui_video) << "      [getTransformed] Input viewportPos:" << viewportPos;
    
    // Handle different video display modes appropriately
    QGraphicsItem* targetItem = nullptr;
    QRectF itemRect;
    
    if (m_directFFmpegMode && m_pixmapItem && m_pixmapItem->isVisible()) {
        targetItem = m_pixmapItem;
        itemRect = m_pixmapItem->boundingRect();
        // qCDebug(log_ui_video) << "      [getTransformed] Using FFmpeg pixmap item";
    } else if (m_videoItem && m_videoItem->isVisible()) {
        targetItem = m_videoItem;
        itemRect = m_videoItem->boundingRect();
        // qCDebug(log_ui_video) << "      [getTransformed] Using video item";
    } else if (m_directGStreamerMode) {
        QRectF videoRect = getGStreamerVideoContentRect();

        if (!videoRect.isValid() || videoRect.isEmpty()) {
            qCWarning(log_ui_video) << "Invalid video content rect for GStreamer mapping:" << videoRect;
            return QPointF(viewportPos);
        }

        QPointF itemPos = viewportPos - videoRect.topLeft();
        double itemWidth = videoRect.width();
        double itemHeight = videoRect.height();
        double relativeX = itemPos.x() / itemWidth;
        double relativeY = itemPos.y() / itemHeight;
        double normalizedX = qBound(0.0, relativeX, 1.0);
        double normalizedY = qBound(0.0, relativeY, 1.0);

        QPointF finalResult(normalizedX * itemWidth, normalizedY * itemHeight);
        return finalResult;
    }
    
    // If no valid target item, return the original position
    if (!targetItem || itemRect.isEmpty()) {
        // qCDebug(log_ui_video) << "      [getTransformed] No valid item, returning original pos";
        return QPointF(viewportPos);
    }
    
    // Step 1: Convert viewport coordinates to scene coordinates (this accounts for scrolling)
    QPointF scenePos = mapToScene(viewportPos);
    // qCDebug(log_ui_video) << "      [getTransformed] After mapToScene:" << scenePos;
    
    // Step 2: Map scene coordinates to item coordinates
    QPointF itemPos = targetItem->mapFromScene(scenePos);
    // qCDebug(log_ui_video) << "      [getTransformed] After mapFromScene (itemPos):" << itemPos;
    
    // Step 3: Calculate relative position within the item's original coordinates
    QPointF itemOffset = itemRect.topLeft();
    double itemWidth = itemRect.width();
    double itemHeight = itemRect.height();
    
    // qCDebug(log_ui_video) << "      [getTransformed] itemRect:" << itemRect;
    // qCDebug(log_ui_video) << "      [getTransformed] itemOffset:" << itemOffset << "size:" << QSizeF(itemWidth, itemHeight);
    
    // Check if dimensions are valid to prevent division by zero
    if (itemWidth <= 0 || itemHeight <= 0) {
        qCWarning(log_ui_video) << "Invalid item dimensions: width=" << itemWidth << "height=" << itemHeight;
        return viewportPos;
    }
    
    // Calculate relative position within the item
    double relativeX = (itemPos.x() - itemOffset.x()) / itemWidth;
    double relativeY = (itemPos.y() - itemOffset.y()) / itemHeight;
    
    // qCDebug(log_ui_video) << "      [getTransformed] relativeX/Y:" << relativeX << relativeY;
    
    // Step 4: Clamp to 0-1 range to ensure we stay within video bounds
    double normalizedX = qBound(0.0, relativeX, 1.0);
    double normalizedY = qBound(0.0, relativeY, 1.0);
    
    // qCDebug(log_ui_video) << "      [getTransformed] normalizedX/Y:" << normalizedX << normalizedY;
    
    // Step 5: Convert normalized coordinates back to original video coordinates
    // (This is the actual size expected by the target device)
    // CRITICAL FIX: Use m_originalVideoSize instead of viewRect for FFmpeg mode
    // because normalizedX/Y are relative positions in video content, and should map
    // to the target device's coordinate system (which matches the original video size)
    double transformedXDouble = normalizedX * m_originalVideoSize.width();
    double transformedYDouble = normalizedY * m_originalVideoSize.height();
    
    // qCDebug(log_ui_video) << "      [getTransformed] Before rounding:" << transformedXDouble << transformedYDouble;
    
    int transformedX = qRound(transformedXDouble);
    int transformedY = qRound(transformedYDouble);
    
    // qCDebug(log_ui_video) << "      [getTransformed] After qRound:" << transformedX << transformedY;
    
    // For zoomed mode, we need to apply additional logic to handle the scrolled view
    QPointF finalResult;
    if (m_scaleFactor > 1.0) {
        // When zoomed, we take the normalizedX/Y coordinates (relative position within the video)
        // and map them to the target device's coordinate system
        
        // Apply configurable correction factors to account for the observed offset
        // The positive correction compensates for the observed negative offset
        transformedX += m_zoomOffsetCorrectionX;
        transformedY += m_zoomOffsetCorrectionY;
        
        finalResult = QPointF(transformedX, transformedY);
        // qCDebug(log_ui_video) << "      [getTransformed] Zoomed mode - with correction:" << finalResult;
    } else {
        // When not zoomed, use the straightforward transformation
        finalResult = QPointF(transformedXDouble, transformedYDouble);
    }
    
    // qCDebug(log_ui_video) << "      [getTransformed] Final result:" << finalResult;
    
    return finalResult;
}

void VideoPane::validateMouseCoordinates(const QPoint& original, const QString& eventType)
{
    // This method helps debug coordinate transformation consistency
    QPointF transformedF = getTransformedMousePosition(original);
    QPoint transformed = QPoint(qRound(transformedF.x()), qRound(transformedF.y()));
    
    static QPoint lastOriginal, lastTransformed;
    static QString lastEventType;
    
    if (!lastOriginal.isNull() && eventType != lastEventType) {
        int originalDiff = (original - lastOriginal).manhattanLength();
        int transformedDiff = (transformed - lastTransformed).manhattanLength();
        
        // Log if there's a significant difference in coordinate transformation behavior
        if (abs(originalDiff - transformedDiff) > 2) {
            qCDebug(log_ui_video) << "VideoPane coordinate validation:"
                                  << "Event transition:" << lastEventType << "->" << eventType
                                  << "Original diff:" << originalDiff
                                  << "Transformed diff:" << transformedDiff
                                  << "Delta:" << abs(originalDiff - transformedDiff);
        }
    }
    
    lastOriginal = original;
    lastTransformed = transformed;
    lastEventType = eventType;
}

// Event handlers
void VideoPane::wheelEvent(QWheelEvent *event)
{
    // qDebug() << "VideoPane::wheelEvent - angleDelta:" << event->angleDelta();
    
    // Call InputHandler's public method to process the event
    if (m_inputHandler) {
        m_inputHandler->handleWheelEvent(event);
    }
    event->accept();
}

void VideoPane::handleCapturedKey(int qtKeyCode, int modifiers, bool isKeyDown, quint32 nativeVk)
{
    qCDebug(log_ui_video) << "VideoPane::handleCapturedKey called with qtKeyCode:" << qtKeyCode
                          << "(0x" << Qt::hex << qtKeyCode << Qt::dec << ")"
                          << "modifiers:" << Qt::hex << modifiers << Qt::dec
                          << "nativeVk:" << Qt::hex << nativeVk << Qt::dec
                          << "isKeyDown:" << isKeyDown;
    // Route SystemKeyBlocker captured keys through the same InputHandler path
    // as normal keyPressEvent/keyReleaseEvent. This ensures unified handling:
    // key mapping, Esc timer, status bar updates, etc. all work the same way.
    QEvent::Type type = isKeyDown ? QEvent::KeyPress : QEvent::KeyRelease;
    // QKeyEvent constructor: (type, key, modifiers, nativeScanCode, nativeVirtualKey, nativeModifiers)
    // nativeVk is the X11 keysym (e.g. 0xFFEB for XK_Super_L), which is the nativeVirtualKey
    QKeyEvent event(type, qtKeyCode, Qt::KeyboardModifiers(modifiers), 0, nativeVk, 0);

    if (m_inputHandler) {
        if (isKeyDown) {
            m_inputHandler->handleKeyPress(&event);
        } else {
            m_inputHandler->handleKeyRelease(&event);
        }
    }
}

bool VideoPane::event(QEvent *event)
{
    // Log all key events for debugging
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
        QKeyEvent *ke = static_cast<QKeyEvent *>(event);
        qCDebug(log_ui_video) << "VideoPane::event() received key event:"
                              << (event->type() == QEvent::KeyPress ? "KeyPress" : "KeyRelease")
                              << "key:" << ke->key();
    }

    // Intercept Tab/Backtab before QGraphicsView/QWidget base class processes them
    // for focus navigation. Without this, Tab key events may never reach keyPressEvent
    // on Windows where the platform plugin handles Tab for dialog navigation.
    if (event->type() == QEvent::KeyPress) {
        QKeyEvent *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab) {
            qCDebug(log_ui_video) << "VideoPane::event() intercepted Tab/Backtab KeyPress, forwarding to keyPressEvent";
            ke->accept();
            keyPressEvent(ke);
            return true;
        }
    } else if (event->type() == QEvent::KeyRelease) {
        QKeyEvent *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab) {
            qCDebug(log_ui_video) << "VideoPane::event() intercepted Tab/Backtab KeyRelease, forwarding to keyReleaseEvent";
            ke->accept();
            keyReleaseEvent(ke);
            return true;
        }
    }
    return QGraphicsView::event(event);
}

void VideoPane::keyPressEvent(QKeyEvent *event)
{
    qCDebug(log_ui_video) << "VideoPane::keyPressEvent called with key:" << event->key()
                          << "(0x" << Qt::hex << event->key() << Qt::dec << ")"
                          << "modifiers:" << Qt::hex << event->modifiers() << Qt::dec
                          << "nativeVirtualKey:" << Qt::hex << event->nativeVirtualKey() << Qt::dec
                          << "isActive:" << SystemKeyBlocker::instance().isActive()
                          << "hasFocus:" << hasFocus();
    // Forward to InputHandler when SystemKeyBlocker is not active
    // (When active, the hook handles keyboard forwarding to avoid duplicates)
    if (!SystemKeyBlocker::instance().isActive() && m_inputHandler) {
        m_inputHandler->handleKeyPress(event);
    }

    // Tab is a guest key, not a Qt focus-navigation key.  Do not pass it to
    // QGraphicsView, otherwise Qt may move focus away before the key release.
    if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
        event->accept();
        return;
    }

    // Handle Shift + Arrow keys for panning in zoomed mode
    if (m_scaleFactor > 1.0 && event->modifiers() == Qt::ShiftModifier) {
        // Define scroll step size (in pixels)
        const int scrollStep = 50;
        bool handled = false;
        
        switch (event->key()) {
            case Qt::Key_Up:
                // Scroll up (decrease vertical scroll bar value)
                if (verticalScrollBar()) {
                    int currentValue = verticalScrollBar()->value();
                    verticalScrollBar()->setValue(currentValue - scrollStep);
                    // Only log on first press, not on auto-repeat
                    if (!event->isAutoRepeat()) {
                        qCDebug(log_ui_video) << "Shift+Up: scrolled up, new value:" << verticalScrollBar()->value();
                    }
                    handled = true;
                }
                break;
                
            case Qt::Key_Down:
                // Scroll down (increase vertical scroll bar value)
                if (verticalScrollBar()) {
                    int currentValue = verticalScrollBar()->value();
                    verticalScrollBar()->setValue(currentValue + scrollStep);
                    if (!event->isAutoRepeat()) {
                        qCDebug(log_ui_video) << "Shift+Down: scrolled down, new value:" << verticalScrollBar()->value();
                    }
                    handled = true;
                }
                break;
                
            case Qt::Key_Left:
                // Scroll left (decrease horizontal scroll bar value)
                if (horizontalScrollBar()) {
                    int currentValue = horizontalScrollBar()->value();
                    horizontalScrollBar()->setValue(currentValue - scrollStep);
                    if (!event->isAutoRepeat()) {
                        qCDebug(log_ui_video) << "Shift+Left: scrolled left, new value:" << horizontalScrollBar()->value();
                    }
                    handled = true;
                }
                break;
                
            case Qt::Key_Right:
                // Scroll right (increase horizontal scroll bar value)
                if (horizontalScrollBar()) {
                    int currentValue = horizontalScrollBar()->value();
                    horizontalScrollBar()->setValue(currentValue + scrollStep);
                    if (!event->isAutoRepeat()) {
                        qCDebug(log_ui_video) << "Shift+Right: scrolled right, new value:" << horizontalScrollBar()->value();
                    }
                    handled = true;
                }
                break;
        }
        
        if (handled) {
            event->accept();
            return;
        }
    }
    
    // Pass unhandled events to base class
    // But for Tab/Backtab, don't call base class - it may do focus navigation
    // that interferes with KeyRelease delivery
    if (event->key() != Qt::Key_Tab && event->key() != Qt::Key_Backtab) {
        QGraphicsView::keyPressEvent(event);
    }
}

void VideoPane::keyReleaseEvent(QKeyEvent *event)
{
    qCDebug(log_ui_video) << "VideoPane::keyReleaseEvent called with key:" << event->key()
                          << "(0x" << Qt::hex << event->key() << Qt::dec << ")"
                          << "modifiers:" << Qt::hex << event->modifiers() << Qt::dec
                          << "nativeVirtualKey:" << Qt::hex << event->nativeVirtualKey() << Qt::dec;
    // Forward to InputHandler when SystemKeyBlocker is not active
    // (When active, the hook handles keyboard forwarding to avoid duplicates)
    if (!SystemKeyBlocker::instance().isActive() && m_inputHandler) {
        m_inputHandler->handleKeyRelease(event);
    }

    // Pass unhandled events to base class
    // But for Tab/Backtab, don't call base class - it may do focus navigation
    // that interferes with KeyRelease delivery
    if (event->key() != Qt::Key_Tab && event->key() != Qt::Key_Backtab) {
        QGraphicsView::keyReleaseEvent(event);
    }
}

void VideoPane::focusOutEvent(QFocusEvent *event)
{
    qCInfo(log_ui_video) << "VideoPane::focusOutEvent called - releasing all keys";

    // When the VideoPane loses focus (e.g., Alt+Tab, clicking outside the window),
    // we need to release all currently held keys on the target machine.
    // Otherwise, the target will think keys are still being held down.
    HostManager::getInstance().releaseAllKeys();

    // Pass the event to base class
    QGraphicsView::focusOutEvent(event);
}

void VideoPane::mousePressEvent(QMouseEvent *event)
{
    // Validate coordinate transformation consistency (debug helper)
    validateMouseCoordinates(event->pos(), "Press");
    
    // Transform the mouse position ONCE and cache it
    QPointF transformedPosF = getTransformedMousePosition(event->pos());
    QPoint transformedPos = QPoint(qRound(transformedPosF.x()), qRound(transformedPosF.y()));
    
    // Emit signal for status bar update
    emit mouseMoved(transformedPos, "Press");
    
    // Call InputHandler - it will skip if eventFilter already processed it
    if (m_inputHandler) {
        m_inputHandler->handleMousePress(event);
    }
    
    // Call base class handler
    QGraphicsView::mousePressEvent(event);
}

void VideoPane::mouseMoveEvent(QMouseEvent *event)
{
    // Optional debug: track raw mouse positions for troubleshooting
    static int debugCounter = 0;
    if (m_scaleFactor > 1.0 && ++debugCounter % 100 == 1) {
        QPoint viewportPos = event->pos();
        QPointF scenePos = mapToScene(viewportPos);
        qCDebug(log_ui_video) << "Raw mouse move: viewport=" << viewportPos 
                             << "scene=" << scenePos
                             << "zoom=" << m_scaleFactor
                             << "scroll=" << QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    }
    
    // Track mouse move event intervals
    static qint64 lastMoveTime = 0;
    static qint64 totalMoveInterval = 0;
    static int moveEventCount = 0;
    static qint64 lastPrintTime = 0;
    
    qint64 currentTime = QDateTime::currentMSecsSinceEpoch();
    
    if (lastMoveTime > 0) {
        qint64 interval = currentTime - lastMoveTime;
        totalMoveInterval += interval;
        moveEventCount++;
        
        // Print average interval every second
        if (currentTime - lastPrintTime >= 1000) {
            double avgInterval = static_cast<double>(totalMoveInterval) / moveEventCount;
            qCDebug(log_ui_video) << "Mouse Move Event Statistics:"
                                 << "Event count (1s):" << moveEventCount
                                 << "Average interval:" << QString::number(avgInterval, 'f', 2) << "ms";
            
            // Reset counters
            totalMoveInterval = 0;
            moveEventCount = 0;
            lastPrintTime = currentTime;
        }
    }
    lastMoveTime = currentTime;
    
    // Validate coordinate transformation consistency (debug helper) - but reduce frequency
    static int moveValidationCounter = 0;
    if (++moveValidationCounter % 10 == 1) { // Only validate every 10th move for performance
        validateMouseCoordinates(event->pos(), "Move");
    }
    
    // Transform the mouse position for status bar display only
    QPointF transformedPosF = getTransformedMousePosition(event->pos());
    QPoint transformedPos = QPoint(qRound(transformedPosF.x()), qRound(transformedPosF.y()));
    
    // Emit signal for status bar update
    emit mouseMoved(transformedPos, "Move");
    
    // Call InputHandler - it will skip if eventFilter already processed it
    if (m_inputHandler) {
        m_inputHandler->handleMouseMove(event);
    }
    
    // Let the base class handle the event
    QGraphicsView::mouseMoveEvent(event);
}

void VideoPane::mouseReleaseEvent(QMouseEvent *event)
{
    // qDebug() << "VideoPane::mouseReleaseEvent - pos:" << event->pos();
    
    // Validate coordinate transformation consistency (debug helper)
    validateMouseCoordinates(event->pos(), "Release");
    
    // Transform the mouse position for status bar display only
    QPointF transformedPosF = getTransformedMousePosition(event->pos());
    QPoint transformedPos = QPoint(qRound(transformedPosF.x()), qRound(transformedPosF.y()));
    
    // Emit signal for status bar update
    emit mouseMoved(transformedPos, "Release");
    
    // Call InputHandler - it will skip if eventFilter already processed it
    if (m_inputHandler) {
        m_inputHandler->handleMouseRelease(event);
    }
    
    // Call base class handler
    QGraphicsView::mouseReleaseEvent(event);
}

// Direct GStreamer support methods (based on widgets_main.cpp approach)
void VideoPane::enableDirectGStreamerMode(bool enable)
{
    qCDebug(log_ui_video) << "VideoPane: Setting direct GStreamer mode to:" << enable << "current mode:" << m_directGStreamerMode;
    
    if (m_directGStreamerMode == enable) {
        qCDebug(log_ui_video) << "VideoPane: GStreamer mode already in requested state, no change needed";
        return;
    }
    
    m_directGStreamerMode = enable;
    
    if (enable) {
        qCDebug(log_ui_video) << "VideoPane: Enabling GStreamer mode";
        
        // Disable FFmpeg mode if it was enabled to prevent conflicts
        if (m_directFFmpegMode) {
            qCDebug(log_ui_video) << "VideoPane: Disabling FFmpeg mode for GStreamer";
            enableDirectFFmpegMode(false);
        }
        
        // Set up the overlay for GStreamer video
        setupForGStreamerOverlay();
        
        // IMPORTANT: Hide the Qt video item to prevent interference
        if (m_videoItem) {
            m_videoItem->setVisible(false);
            qCDebug(log_ui_video) << "VideoPane: Hidden Qt video item for GStreamer mode";
        }
        
        // Also hide pixmap item if it exists
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(false);
            qCDebug(log_ui_video) << "VideoPane: Hidden pixmap item for GStreamer mode";
        }
        
    } else {
        qCDebug(log_ui_video) << "VideoPane: Disabling GStreamer mode";
        
        // Clean up overlay widget if it exists
        if (m_overlayWidget) {
            qCDebug(log_ui_video) << "VideoPane: Destroying GStreamer overlay widget";
            m_overlayWidget->hide();
            m_overlayWidget->deleteLater();
            m_overlayWidget = nullptr;
        }
        
        // Restore Qt video item when disabling GStreamer mode
        if (m_videoItem) {
            m_videoItem->setVisible(true);
            qCDebug(log_ui_video) << "VideoPane: Restored Qt video item";
        }
    }
    
    // Update the InputHandler's event filter target
    if (m_inputHandler) {
        m_inputHandler->updateEventFilterTarget();
    }
    
    // Force a scene update and repaint to ensure changes are visible
    if (m_scene) {
        m_scene->update();
    }
    update(); // Force view repaint
    
    qCDebug(log_ui_video) << "VideoPane: GStreamer mode" << (enable ? "enabled" : "disabled")
                          << "- overlay widget:" << (m_overlayWidget ? "exists" : "null")
                          << "video item visible:" << (m_videoItem ? m_videoItem->isVisible() : false);
}

WId VideoPane::getVideoOverlayWindowId() const
{
    // Use working v0.4.0 approach: simple and direct
    if (m_directGStreamerMode && m_overlayWidget) {
        return m_overlayWidget->winId();
    }
    // Fall back to the main widget's window ID
    return winId();
}

void VideoPane::setupForGStreamerOverlay()
{
    qCDebug(log_ui_video) << "VideoPane: Setting up for GStreamer video overlay";

    // Create overlay widget if it doesn't exist
    if (!m_overlayWidget) {
        QWidget* parentWidget = viewport() ? viewport() : this;
        m_overlayWidget = new QWidget(parentWidget);
        m_overlayWidget->setObjectName("gstreamerOverlayWidget");

        // CRITICAL: Black background for GStreamer overlay to work properly (from working v0.4.0)
        m_overlayWidget->setStyleSheet("background-color: black; border: none;");
        m_overlayWidget->setMinimumSize(1, 1);

        // Keep the overlay as a native child window of the viewport to avoid
        // top-level window stacking issues and menu/dialog interference.
        m_overlayWidget->setAttribute(Qt::WA_NativeWindow, true);
        m_overlayWidget->setAttribute(Qt::WA_PaintOnScreen, true);
        m_overlayWidget->setAttribute(Qt::WA_NoSystemBackground, true);
        m_overlayWidget->setAttribute(Qt::WA_OpaquePaintEvent, true);
        m_overlayWidget->setAttribute(Qt::WA_TransparentForMouseEvents, false);

        // IMPORTANT: Make sure the widget can receive video overlay (from working v0.4.0)
        // Removing transparent mouse events to ensure proper overlay functionality
        // m_overlayWidget->setAttribute(Qt::WA_TransparentForMouseEvents, false); // Enable for GStreamer input

        // Enable mouse tracking and focus for event handling
        m_overlayWidget->setMouseTracking(true);
        m_overlayWidget->setFocusPolicy(Qt::StrongFocus);

// Position the overlay widget to the portion of the viewport that is actually on-screen.
    if (viewport()) {
        m_overlayWidget->setGeometry(viewport()->rect());
    } else {
        m_overlayWidget->resize(size());
    }
    m_overlayWidget->show();
    m_overlayWidget->raise();

        qCDebug(log_ui_video) << "[OVERLAY] Created GStreamer overlay widget winId:" << m_overlayWidget->winId()
                              << "size:" << m_overlayWidget->size() << "pos:" << m_overlayWidget->pos();

        // Update the InputHandler to use the overlay widget for events
        if (m_inputHandler) {
            m_inputHandler->updateEventFilterTarget();
        }

        // Note: The initial render rectangle will be set when the overlay widget's
        // Show event triggers setupVideoOverlayForCurrentPipeline() in the backend,
        // which calls setupVideoOverlay() that sets the render rectangle.
        // The pipeline already handles scaling + centering (videoscale add-borders=true),
        // so the render rectangle fills the entire overlay widget.
    } else {
        qCDebug(log_ui_video) << "VideoPane: GStreamer overlay widget already exists, ensuring visibility";
        m_overlayWidget->show();
        m_overlayWidget->raise(); // Ensure it's on top
    }
}

// FFmpeg direct video frame support - optimized version receiving QImage
void VideoPane::updateVideoFrameFromImage(const QImage& image)
{
    if (image.isNull()) {
        return;
    }
    if (m_remoteClientMode) {
        // Local camera frames must not overwrite the remote desktop view.
        return;
    }
    paintVideoFrameImage(image);
}

void VideoPane::paintVideoFrameImage(const QImage& image)
{
    // Decide from the delivered pixels whether the capture chip padded the
    // signal with black bars or stretched it. The absolute mouse mapping must
    // not compensate for bars that are not actually there.
    updateActiveContentRectFromFrame(image);

    // When the chip pads a narrower signal inside the stream (the common case
    // for portrait/4:3 targets on a landscape USB stream), display only the
    // active content so the padding does not show up as black borders.
    // Mouse mapping then works on the cropped frame directly.
    QImage displayImage = image;
    if (m_activeContentDecided && m_activeContentRect != QRectF(0.0, 0.0, 1.0, 1.0)) {
        QRect cropRect(
            qRound(m_activeContentRect.x() * image.width()),
            qRound(m_activeContentRect.y() * image.height()),
            qRound(m_activeContentRect.width() * image.width()),
            qRound(m_activeContentRect.height() * image.height()));
        cropRect = cropRect.intersected(image.rect());
        if (cropRect.width() >= 8 && cropRect.height() >= 8 &&
            cropRect.size() != image.size()) {
            displayImage = image.copy(cropRect);
        }
    }

    // Use window/widget DPR to ensure consistent logical/physical pixel mapping
    qreal widgetDpr = 1.0;
    if (window()) widgetDpr = window()->devicePixelRatioF();
    else widgetDpr = this->devicePixelRatioF();
    
    // Convert QImage to QPixmap (fromImage already does a deep copy, no need for extra copy)
    QPixmap frame = QPixmap::fromImage(displayImage);
    frame.setDevicePixelRatio(widgetDpr);

    // qCDebug(log_ui_video) << "updateVideoFrameFromImage: image.size()=" << image.size()
    //                      << " image.dpr=" << image.devicePixelRatioF()
    //                      << " widgetDpr=" << widgetDpr
    //                      << " resulting pixmap.logicalSize=" << QSizeF(frame.width()/widgetDpr, frame.height()/widgetDpr);

    updateVideoFrame(frame);
    
    // CRITICAL FIX: Force immediate viewport update to prevent freezing
    viewport()->update();
}

// Update QGraphicsVideoItem from QImage (GUI thread conversion)
void VideoPane::updateGraphicsVideoItemFromImage(QGraphicsVideoItem* videoItem, const QImage& image)
{
    if (!videoItem || image.isNull()) {
        return;
    }

    if (!videoItem->scene()) {
        qCWarning(log_ui_video) << "QGraphicsVideoItem has no scene";
        return;
    }

    // Convert QImage to QPixmap on GUI thread
    QPixmap frame = QPixmap::fromImage(image);
    
    // Find or create pixmap item for display
    QGraphicsPixmapItem* pixmapItem = nullptr;
    QList<QGraphicsItem*> items = videoItem->scene()->items();
    for (auto item : items) {
        if (auto pItem = qgraphicsitem_cast<QGraphicsPixmapItem*>(item)) {
            pixmapItem = pItem;
            break;
        }
    }

    if (!pixmapItem) {
        pixmapItem = videoItem->scene()->addPixmap(frame);
        pixmapItem->setZValue(1); // Above video item
    } else {
        pixmapItem->setPixmap(frame);
    }
}

void VideoPane::updateVideoFrame(const QPixmap& frame)
{
    if (!m_directFFmpegMode || frame.isNull()) {
        return;
    }

    // Ensure widget DPR is used consistently
    qreal widgetDpr = 1.0;
    if (window()) widgetDpr = window()->devicePixelRatioF();
    else widgetDpr = this->devicePixelRatioF();

    // Force pixmap DPR to widget DPR (incoming pixmap may carry different DPR)
    QPixmap local = frame;
    local.setDevicePixelRatio(widgetDpr);

    // Logical frame size in device-independent pixels
    QSizeF logicalFrameSizeF(local.width() / widgetDpr, local.height() / widgetDpr);
    QSize logicalFrameSize(qRound(logicalFrameSizeF.width()), qRound(logicalFrameSizeF.height()));

    // qCDebug(log_ui_video) << "updateVideoFrame: pixmap.physical=" << local.size()
    //                      << " widgetDpr=" << widgetDpr
    //                      << " logicalFrameSize=" << logicalFrameSizeF
    //                      << " viewport=" << viewport()->rect().size();

    // Store original video logical size
    m_originalVideoSize = logicalFrameSize;

    // Compare using logical pixels (allow small tolerance to account for rounding/DPR differences)
    QSize viewportLogical = viewport()->rect().size();
    const int tolerance = 2; // allow small diffs (rounding, DPR, scrollbars, etc.)
    m_frameIsViewportSized = (qAbs(qRound(logicalFrameSizeF.width()) - viewportLogical.width()) <= tolerance &&
                              qAbs(qRound(logicalFrameSizeF.height()) - viewportLogical.height()) <= tolerance);

    // qCDebug(log_ui_video) << "updateVideoFrame: frame=" << logicalFrameSize
    //                      << "viewport=" << viewportLogical
    //                      << "isViewportSized=" << m_frameIsViewportSized;

    // FAST PATH: 1:1 mapping of logical pixels (no runtime resampling)
    if (m_frameIsViewportSized) {
        // If the sizes are close but not exact, pre-scale the pixmap to exact viewport physical size
        QSize targetPhysicalSize(qRound(viewportLogical.width() * widgetDpr), qRound(viewportLogical.height() * widgetDpr));
        if (local.size() != targetPhysicalSize) {
            qCDebug(log_ui_video) << "Treating near-match as viewport-sized; pre-scaling pixmap to exact viewport (physical):" << targetPhysicalSize;
            QPixmap scaled = local.scaled(targetPhysicalSize, Qt::IgnoreAspectRatio,
                                           m_highQualityRendering ? Qt::SmoothTransformation : Qt::FastTransformation);
            scaled.setDevicePixelRatio(widgetDpr);
            local = scaled;
        }

        if (!m_pixmapItem) {
            m_pixmapItem = m_scene->addPixmap(local);
            m_pixmapItem->setZValue(2);
            m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                         : Qt::FastTransformation);
            m_pixmapItem->setCacheMode(QGraphicsItem::NoCache);
        } else {
            m_pixmapItem->setPixmap(local);
            m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                         : Qt::FastTransformation);
        }

        m_pixmapItem->setVisible(true);

        if (m_videoItem) m_videoItem->setVisible(false);

        // Use AlignCenter-based centering: set scene rect to content size,
        // reset item transform to identity, and let QGraphicsView center it.
        m_pixmapItem->setTransform(QTransform());
        m_pixmapItem->setPos(0, 0);
        m_scene->setSceneRect(QRectF(0, 0, viewportLogical.width(), viewportLogical.height()));

        // CRITICAL FIX: Force immediate updates to prevent freezing
        QRectF updateRect = m_pixmapItem->boundingRect();
        m_pixmapItem->update(updateRect);
        m_scene->invalidate(updateRect, QGraphicsScene::ForegroundLayer);
        m_scene->update(updateRect);
        viewport()->update();

        emit newVideoFrameReceived();
        return;
    }

    // FALLBACK: Non-viewport-sized frame - let transform pipeline handle it,
    // but keep pixmap DPR consistent and disable item caching to avoid stale scaled cache.
    if (!m_pixmapItem) {
        m_pixmapItem = m_scene->addPixmap(local);
        m_pixmapItem->setZValue(2);
        m_pixmapItem->setVisible(true);
        m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                     : Qt::FastTransformation);
        m_pixmapItem->setCacheMode(QGraphicsItem::NoCache);
    } else {
        m_pixmapItem->setPixmap(local);
        m_pixmapItem->setTransformationMode(m_highQualityRendering ? Qt::SmoothTransformation
                                                                     : Qt::FastTransformation);
    }
    if (m_videoItem) m_videoItem->setVisible(false);

    updateVideoItemTransform();
    centerVideoItem();
    updateScrollBarsAndSceneRect();
    
    // CRITICAL FIX: Force updates in fallback path to prevent freezing
    QRectF updateRect = m_pixmapItem->boundingRect();
    m_pixmapItem->update(updateRect);
    m_scene->invalidate(updateRect, QGraphicsScene::ForegroundLayer);
    m_scene->update(updateRect);
    viewport()->update();

    emit newVideoFrameReceived();
}

void VideoPane::enableDirectFFmpegMode(bool enable)
{
    qCDebug(log_ui_video) << "VideoPane: enableDirectFFmpegMode called with:" << enable << "current mode:" << m_directFFmpegMode;
    
    m_directFFmpegMode = enable;
    
    if (enable) {
        qCDebug(log_ui_video) << "VideoPane: Enabling FFmpeg mode";

        // A new frame source may pad or stretch differently, so measure again.
        m_activeContentFrameSize = QSize();
        m_activeContentInputSize = QSize();
        m_activeContentDecided = false;
        m_activeContentCheckCounter = 0;

        // Disable GStreamer mode first: it restores the (empty) Qt video item,
        // which must not stay visible on top of the pixmap path.
        if (m_directGStreamerMode) {
            qCDebug(log_ui_video) << "VideoPane: Disabling GStreamer mode for FFmpeg";
            enableDirectGStreamerMode(false);
        }

        // Hide the Qt video item when using direct FFmpeg mode
        if (m_videoItem) {
            m_videoItem->setVisible(false);
            qCDebug(log_ui_video) << "VideoPane: Hidden Qt video item for FFmpeg mode";
        }
        
        // Ensure we have a pixmap item ready for frame display
        if (!m_pixmapItem) {
            QPixmap placeholder(640, 480);
            placeholder.fill(Qt::black);
            m_pixmapItem = m_scene->addPixmap(placeholder);
            m_pixmapItem->setZValue(2); // Above video item
            qCDebug(log_ui_video) << "VideoPane: Created pixmap item for FFmpeg frames";
        }
        
        // CRITICAL: Force pixmap item to be visible
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(true);
            qCDebug(log_ui_video) << "VideoPane: Forced pixmap item visibility to true";
        }
        
    } else {
        qCDebug(log_ui_video) << "VideoPane: Disabling FFmpeg mode";
        
        // Restore Qt video item when disabling FFmpeg mode
        if (m_videoItem) {
            m_videoItem->setVisible(true);
            qCDebug(log_ui_video) << "VideoPane: Restored Qt video item";
        }
        
        // Hide the pixmap item
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(false);
            qCDebug(log_ui_video) << "VideoPane: Hidden pixmap item";
        }
    }
    
    // Force a scene update and repaint
    if (m_scene) {
        m_scene->update();
    }
    update(); // Force view repaint
    
    qCDebug(log_ui_video) << "VideoPane: FFmpeg mode" << (enable ? "enabled" : "disabled") 
                          << "- pixmap visible:" << (m_pixmapItem ? m_pixmapItem->isVisible() : false)
                          << "video visible:" << (m_videoItem ? m_videoItem->isVisible() : false);
}

void VideoPane::clearVideoFrame()
{
    qWarning() << "VideoPane: Clearing current video frame";
    
    if (m_pixmapItem) {
        // Create a black pixmap of the same size as the current one or default size
        QSize size = m_pixmapItem->pixmap().size();
        if (size.isEmpty()) {
            size = QSize(640, 480); // Default size
        }
        QPixmap blackPixmap(size);
        blackPixmap.fill(Qt::black);
        m_pixmapItem->setPixmap(blackPixmap);
        
        // Force update
        if (m_scene) {
            m_scene->invalidate(m_pixmapItem->boundingRect());
            m_scene->update();
        }
        update();
        
        qCDebug(log_ui_video) << "VideoPane: Cleared pixmap item with black frame";
    }
}

void VideoPane::setRemoteClientMode(bool enable)
{
    if (m_remoteClientMode == enable) {
        return;
    }
    qCInfo(log_ui_video) << "VideoPane: remote client mode" << enable;
    m_remoteClientMode = enable;
    if (enable) {
        // Keep the direct FFmpeg flag on so local frames resume on disconnect.
        if (!m_directFFmpegMode) {
            enableDirectFFmpegMode(true);
        }
        m_remoteFrame = QImage();
        m_activeContentRect = QRectF(0.0, 0.0, 1.0, 1.0);
        m_activeContentDecided = true;
        if (m_pixmapItem) {
            m_pixmapItem->setVisible(false);
        }
        if (m_videoItem) {
            m_videoItem->setVisible(false);
        }
    } else {
        m_remoteFrame = QImage();
    }
    viewport()->update();
}

QRectF VideoPane::remoteFrameTargetRect() const
{
    const QRectF viewportRect(viewport()->rect());
    if (m_remoteFrame.isNull() || viewportRect.isEmpty()) {
        return viewportRect;
    }
    const QSizeF frameSize(m_remoteFrame.size());
    const double scale = qMin(viewportRect.width() / frameSize.width(),
                              viewportRect.height() / frameSize.height());
    const QSizeF targetSize(frameSize.width() * scale, frameSize.height() * scale);
    return QRectF(viewportRect.center().x() - targetSize.width() / 2.0,
                  viewportRect.center().y() - targetSize.height() / 2.0,
                  targetSize.width(), targetSize.height());
}

void VideoPane::updateRemoteFrame(const QImage& image)
{
    if (image.isNull() || !m_remoteClientMode) {
        return;
    }
    m_remoteFrame = image;
    m_originalVideoSize = image.size();
    if (m_pixmapItem) {
        m_pixmapItem->setVisible(false);
    }
    if (m_videoItem) {
        m_videoItem->setVisible(false);
    }
    viewport()->update();
}

void VideoPane::onCameraActiveChanged(bool active)
{
    qWarning() << "VideoPane: Camera active changed:" << active;

    if (m_remoteClientMode) {
        // Remote client owns the display; keep the last remote frame.
        return;
    }
    
    if (!active) {
        // Camera deactivated, clear the current frame
        qWarning() << "VideoPane: Clearing video frame due to camera deactivation";
        clearVideoFrame();
        qWarning() << "VideoPane: Video frame cleared";
    }else{
        // Camera activated — defer fitToWindow to allow the first frames to arrive
        // and let the sizing logic work with actual video dimensions.
        // Use a context-bound single-shot timer: Qt cancels it automatically if
        // this VideoPane is destroyed before it fires, so there is no dangling
        // 'this' (a detached std::thread here previously caused a use-after-free).
        QTimer::singleShot(1000, this, [this]() {
            qCInfo(log_ui_video) << "VideoPane: Calling fitToWindow after camera activation";
            fitToWindow();
        });
    }
}

void VideoPane::showZoomHint()
{
    if (!m_zoomHintLabel || m_zoomHintShown) {
        return;
    }
    
    qCDebug(log_ui_video) << "Showing zoom hint for the first time";
    
    // Mark as shown so it won't appear again in this session
    m_zoomHintShown = true;
    
    // Remove any existing opacity effect
    if (m_zoomHintLabel->graphicsEffect()) {
        delete m_zoomHintLabel->graphicsEffect();
    }
    
    // Show the label
    m_zoomHintLabel->show();
    m_zoomHintLabel->raise(); // Bring to front
    
    // Start timer to trigger fade out after 3 seconds
    m_zoomHintTimer->start(3000);
}

void VideoPane::startZoomHintFadeOut()
{
    if (!m_zoomHintLabel || !m_zoomHintLabel->isVisible()) {
        return;
    }
    
    qCDebug(log_ui_video) << "Starting zoom hint fade out animation";
    
    // Create opacity effect
    QGraphicsOpacityEffect *opacityEffect = new QGraphicsOpacityEffect(m_zoomHintLabel);
    m_zoomHintLabel->setGraphicsEffect(opacityEffect);
    
    // Create fade out animation
    QPropertyAnimation *fadeAnimation = new QPropertyAnimation(opacityEffect, "opacity");
    fadeAnimation->setDuration(1000); // 1 second fade duration
    fadeAnimation->setStartValue(1.0);
    fadeAnimation->setEndValue(0.0);
    fadeAnimation->setEasingCurve(QEasingCurve::OutQuad);
    
    // Hide the label when animation finishes
    connect(fadeAnimation, &QPropertyAnimation::finished, this, [this, fadeAnimation]() {
        if (m_zoomHintLabel) {
            m_zoomHintLabel->hide();
        }
        fadeAnimation->deleteLater();
        qCDebug(log_ui_video) << "Zoom hint fade out completed";
    });
    
    fadeAnimation->start(QAbstractAnimation::DeleteWhenStopped);
}
