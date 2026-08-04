#include "drop_line_edit.h"

#include <QDragEnterEvent>
#include <QMimeData>
#include <QUrl>

DropLineEdit::DropLineEdit(QWidget *parent)
    : QLineEdit(parent)
{
    setAcceptDrops(true);
}

void DropLineEdit::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls() || event->mimeData()->hasText()) {
        event->acceptProposedAction();
        return;
    }
    QLineEdit::dragEnterEvent(event);
}

void DropLineEdit::dropEvent(QDropEvent *event)
{
    const QList<QUrl> urls = event->mimeData()->urls();
    if (!urls.isEmpty()) {
        const QString path = urls.first().toLocalFile();
        if (!path.isEmpty()) {
            setText(path);
            event->acceptProposedAction();
            return;
        }
    }
    if (event->mimeData()->hasText()) {
        setText(event->mimeData()->text().trimmed());
        event->acceptProposedAction();
        return;
    }
    QLineEdit::dropEvent(event);
}
