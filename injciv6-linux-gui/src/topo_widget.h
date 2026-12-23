#pragma once

#include <QWidget>
#include "config_ipc.h"

namespace icv6_linux {

class TopoWidget : public QWidget {
    Q_OBJECT
public:
    explicit TopoWidget(QWidget *parent = nullptr);

    void setSnapshot(const StateSnapshot *snap, bool gameRunning, bool dllLoaded);

protected:
    void paintEvent(QPaintEvent *ev) override;

private:
    bool hasSnap_ = false;
    bool gameRunning_ = false;
    bool dllLoaded_ = false;
    StateSnapshot snap_;
};

} // namespace icv6_linux
