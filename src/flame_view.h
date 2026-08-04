#pragma once

#include <memory>

#include <QWidget>

class QLabel;
class QGraphicsScene;
class QGraphicsView;
class QLineEdit;
class QPushButton;

class FlameView : public QWidget
{
    Q_OBJECT

public:
    struct FlameGraph;

    explicit FlameView(QWidget *parent = nullptr);

    void setDatabasePath(const QString &dbPath);
    void ensureLoaded();

signals:
    void log(const QString &message);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void rebuild();
    void search();
    void resetZoom();

private:
    void startBuild();
    void finishBuild(const std::shared_ptr<FlameGraph> &graph, const QString &error);
    void render();
    void drawNode(int nodeId, double x, double y, double width, int depth, quint64 total);
    void zoomToNode(int nodeId);
    void resetViewTransform();

    QString m_dbPath;
    bool m_loaded = false;
    bool m_loading = false;
    int m_currentRoot = 0;
    std::shared_ptr<FlameGraph> m_graph;

    QLabel *m_status = nullptr;
    QLineEdit *m_search = nullptr;
    QPushButton *m_rebuild = nullptr;
    QPushButton *m_reset = nullptr;
    QGraphicsScene *m_scene = nullptr;
    QGraphicsView *m_view = nullptr;
};
