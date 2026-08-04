#pragma once

#include <QLineEdit>

class DropLineEdit : public QLineEdit
{
    Q_OBJECT

public:
    explicit DropLineEdit(QWidget *parent = nullptr);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
};
