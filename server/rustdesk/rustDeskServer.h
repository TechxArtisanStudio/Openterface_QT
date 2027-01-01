#ifndef RUSTDESK_SERVER_H
#define RUSTDESK_SERVER_H
#include <QObject>
class CameraManager;
class RustDeskServer : public QObject {
    Q_OBJECT
public:
    explicit RustDeskServer(QObject* parent = nullptr) : QObject(parent) {}
    void setCameraManager(CameraManager*) {}
};
#endif
