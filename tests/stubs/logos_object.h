#pragma once
#include <QObject>

class LogosObject : public QObject {
    Q_OBJECT
public:
    explicit LogosObject(QObject* parent = nullptr) : QObject(parent) {}
    ~LogosObject() override = default;
    void release() { deleteLater(); }
};
