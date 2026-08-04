#include "flame_view.h"

#include "tsv_store.h"

#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QEvent>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QScrollBar>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>
#include <QVector>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <functional>
#include <memory>

struct FlameView::FlameGraph {
    struct Node {
        QString label;
        QString tooltip;
        QString searchText;
        QString addr;
        quint64 value = 0;
        quint64 ownValue = 0;
        bool container = false;
        QVector<int> children;
        QHash<QString, int> childByLabel;
    };

    QVector<Node> nodes;
    int root = 0;
    quint64 total = 0;
    int containerCount = 0;
    QString warning;
};

namespace {

struct ObjectMini {
    QString addr;
    QString type;
    QString extra;
    quint64 bytes = 0;
    bool container = false;
};

struct EdgeMini {
    int from = -1;
    int to = -1;
    QString label;
};

struct PathSegment {
    QString label;
    QString tooltip;
    QString searchText;
    QString addr;
    bool container = false;
};

QString objectLabel(const ObjectMini &object)
{
    return object.type + QLatin1Char('@') + object.addr;
}

bool isContainerType(const QString &type)
{
    return type == QStringLiteral("table") ||
           type == QStringLiteral("dict") ||
           type == QStringLiteral("list") ||
           type == QStringLiteral("listproxy") ||
           type == QStringLiteral("dictproxy") ||
           type == QStringLiteral("class") ||
           type == QStringLiteral("instance");
}

QString formatBytes(quint64 bytes)
{
    const double value = static_cast<double>(bytes);
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        return QStringLiteral("%1GB").arg(value / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024ull * 1024ull) {
        return QStringLiteral("%1MB").arg(value / (1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024ull) {
        return QStringLiteral("%1KB").arg(value / 1024.0, 0, 'f', 2);
    }
    return QStringLiteral("%1B").arg(bytes);
}

QString truncateMiddle(const QString &value, int maxChars)
{
    if (value.size() <= maxChars || maxChars < 8) {
        return value;
    }
    const int left = (maxChars - 3) / 2;
    const int right = maxChars - 3 - left;
    return value.left(left) + QStringLiteral("...") + value.right(right);
}

QString textValueFromLabel(const QString &label)
{
    const QString marker = QStringLiteral("text=");
    const int pos = label.indexOf(marker);
    if (pos < 0) {
        return {};
    }
    return label.mid(pos + marker.size()).trimmed();
}

QString compactEdgeLabel(QString label)
{
    label = label.trimmed();
    if (label.isEmpty()) {
        return {};
    }

    bool isKey = false;
    if (label.startsWith(QStringLiteral("key:"))) {
        isKey = true;
        label = label.mid(4).trimmed();
    }

    QString text = textValueFromLabel(label);
    if (!text.isEmpty()) {
        text = truncateMiddle(text, 44);
        return isKey ? QStringLiteral("key:%1").arg(text) : text;
    }

    if (label.startsWith(QStringLiteral("array[")) ||
        label.startsWith(QStringLiteral("index[")) ||
        label.startsWith(QStringLiteral("integer:"))) {
        return label;
    }

    if (label.contains(QLatin1Char('@'))) {
        label = label.left(label.indexOf(QLatin1Char('@')));
    }
    label = truncateMiddle(label, 44);
    return isKey ? QStringLiteral("key:%1").arg(label) : label;
}

PathSegment rootSegment(const QString &label)
{
    PathSegment segment;
    segment.label = label;
    segment.tooltip = label;
    segment.searchText = label;
    return segment;
}

PathSegment containerSegment(const ObjectMini &object,
                             const QString &edgeLabel,
                             int incomingEdges,
                             int incomingContainerEdges)
{
    PathSegment segment;
    const QString compactEdge = compactEdgeLabel(edgeLabel);
    const QString objectName = objectLabel(object);
    segment.label = compactEdge.isEmpty()
        ? objectName
        : QStringLiteral("%1: %2").arg(compactEdge, objectName);
    segment.addr = object.addr;
    segment.container = true;
    segment.searchText = QStringLiteral("%1 %2 %3 %4")
        .arg(segment.label, object.extra, edgeLabel, object.addr);
    segment.tooltip = QStringLiteral("%1\nown bytes: %2 (%3)\nincoming edges: %4, container incoming: %5\nparent edge: %6\nextra: %7")
        .arg(objectName)
        .arg(formatBytes(object.bytes))
        .arg(object.bytes)
        .arg(incomingEdges)
        .arg(incomingContainerEdges)
        .arg(edgeLabel.isEmpty() ? QStringLiteral("(root/orphan)") : edgeLabel)
        .arg(object.extra.isEmpty() ? QStringLiteral("(none)") : object.extra);
    return segment;
}

QString rootGroupLabel(const QString &rootLabel)
{
    return rootLabel.startsWith(QStringLiteral("ROOT:ORPHAN:"))
        ? QStringLiteral("ORPHANS")
        : QStringLiteral("ROOTS");
}

QString groupedRootLabel(const QString &rootLabel)
{
    return rootLabel.startsWith(QStringLiteral("ROOT:ORPHAN:"))
        ? QStringLiteral("ORPHAN:%1").arg(rootLabel.mid(QStringLiteral("ROOT:ORPHAN:").size()))
        : rootLabel;
}

QColor flameColor(int depth)
{
    static const QVector<QColor> colors = {
        QColor("#d65f5f"), QColor("#e08a47"), QColor("#d2a84a"),
        QColor("#8fb85a"), QColor("#4fa78f"), QColor("#4f8fbd"),
        QColor("#7277c9"), QColor("#a66ab6")
    };
    return colors.at(depth % colors.size());
}

int addChild(FlameView::FlameGraph &graph, int parent, const PathSegment &segment)
{
    auto &node = graph.nodes[parent];
    auto it = node.childByLabel.find(segment.label);
    if (it != node.childByLabel.end()) {
        const int id = it.value();
        auto &child = graph.nodes[id];
        if (child.tooltip.isEmpty() && !segment.tooltip.isEmpty()) {
            child.tooltip = segment.tooltip;
        }
        if (child.searchText.isEmpty() && !segment.searchText.isEmpty()) {
            child.searchText = segment.searchText;
        }
        if (child.addr.isEmpty() && !segment.addr.isEmpty()) {
            child.addr = segment.addr;
        }
        child.container = child.container || segment.container;
        return id;
    }

    FlameView::FlameGraph::Node child;
    child.label = segment.label;
    child.tooltip = segment.tooltip;
    child.searchText = segment.searchText.isEmpty() ? segment.label : segment.searchText;
    child.addr = segment.addr;
    child.container = segment.container;
    const int id = graph.nodes.size();
    graph.nodes.push_back(child);
    graph.nodes[parent].children.push_back(id);
    graph.nodes[parent].childByLabel.insert(segment.label, id);
    return id;
}

void addPath(FlameView::FlameGraph &graph, const QVector<PathSegment> &segments, quint64 weight)
{
    int current = graph.root;
    graph.nodes[current].value += weight;
    for (int i = 0; i < segments.size(); ++i) {
        current = addChild(graph, current, segments[i]);
        graph.nodes[current].value += weight;
        if (i == segments.size() - 1 && segments[i].container) {
            graph.nodes[current].ownValue += weight;
        }
    }
}

void sortChildren(FlameView::FlameGraph &graph, int nodeId)
{
    auto &children = graph.nodes[nodeId].children;
    std::sort(children.begin(), children.end(), [&graph](int a, int b) {
        if (graph.nodes[a].value != graph.nodes[b].value) {
            return graph.nodes[a].value > graph.nodes[b].value;
        }
        return graph.nodes[a].label < graph.nodes[b].label;
    });
    for (int child : children) {
        sortChildren(graph, child);
    }
}

std::shared_ptr<FlameView::FlameGraph> buildGraphFromDatabase(const QString &dbPath,
                                                              const std::function<void(const QString &)> &log,
                                                              QString *error)
{
    const QString connectionName = QStringLiteral("flame_") +
        QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(dbPath);
    if (!db.open()) {
        if (error) {
            *error = db.lastError().text();
        }
        QSqlDatabase::removeDatabase(connectionName);
        return {};
    }

    QVector<ObjectMini> objects;
    QHash<QString, int> indexByAddr;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("SELECT addr,type,bytes,extra FROM objects"))) {
        if (error) *error = query.lastError().text();
        db.close();
        QSqlDatabase::removeDatabase(connectionName);
        return {};
    }
    while (query.next()) {
        ObjectMini object;
        object.addr = normalizeAddr(query.value(0).toString());
        object.type = query.value(1).toString();
        object.bytes = query.value(2).toULongLong();
        object.extra = query.value(3).toString();
        object.container = isContainerType(object.type);
        indexByAddr.insert(object.addr, objects.size());
        objects.push_back(object);
        if (objects.size() % 100000 == 0 && log) {
            log(QStringLiteral("flame: loaded %1 objects").arg(objects.size()));
        }
    }

    QVector<int> head(objects.size(), -1);
    QVector<int> incomingEdges(objects.size(), 0);
    QVector<int> incomingContainerEdges(objects.size(), 0);
    QVector<int> next;
    QVector<EdgeMini> edges;
    if (!query.exec(QStringLiteral("SELECT from_addr,to_addr,label FROM edges"))) {
        if (error) *error = query.lastError().text();
        db.close();
        QSqlDatabase::removeDatabase(connectionName);
        return {};
    }
    while (query.next()) {
        const int from = indexByAddr.value(normalizeAddr(query.value(0).toString()), -1);
        const int to = indexByAddr.value(normalizeAddr(query.value(1).toString()), -1);
        if (from < 0 || to < 0) {
            continue;
        }
        EdgeMini edge;
        edge.from = from;
        edge.to = to;
        edge.label = query.value(2).toString();
        const int edgeId = edges.size();
        edges.push_back(edge);
        next.push_back(head[from]);
        head[from] = edgeId;
        ++incomingEdges[to];
        if (objects[from].container && objects[to].container) {
            ++incomingContainerEdges[to];
        }
        if (edges.size() % 100000 == 0 && log) {
            log(QStringLiteral("flame: loaded %1 edges").arg(edges.size()));
        }
    }

    QString completenessWarning;
    QSqlQuery metaQuery(db);
    if (metaQuery.exec(QStringLiteral(
            "SELECT key,value FROM meta WHERE key IN ("
            "'edge_limit','edge_limit_per_table',"
            "'min_sample_bytes','container_sample_min_bytes')"))) {
        QHash<QString, QString> meta;
        while (metaQuery.next()) {
            meta.insert(metaQuery.value(0).toString(), metaQuery.value(1).toString());
        }
        bool edgeOk = false;
        bool sampleOk = false;
        const QString edgeValue = meta.contains(QStringLiteral("edge_limit"))
            ? meta.value(QStringLiteral("edge_limit"))
            : meta.value(QStringLiteral("edge_limit_per_table"));
        const QString sampleValue = meta.contains(QStringLiteral("min_sample_bytes"))
            ? meta.value(QStringLiteral("min_sample_bytes"))
            : meta.value(QStringLiteral("container_sample_min_bytes"));
        const quint64 edgeLimit = edgeValue.toULongLong(&edgeOk);
        const quint64 sampleMin = sampleValue.toULongLong(&sampleOk);
        if ((edgeOk && edgeLimit != 0) || (sampleOk && sampleMin != 0)) {
            completenessWarning = QStringLiteral("Warning: TSV may not contain complete container edges. Use edge_limit=0 and min_sample_bytes=0 for a complete graph.");
        }
    }

    QVector<int> parent(objects.size(), -1);
    QVector<QString> parentLabel(objects.size());
    QVector<int> queue;
    queue.reserve(objects.size());
    int qh = 0;
    if (!query.exec(QStringLiteral("SELECT to_addr,label FROM roots"))) {
        if (error) *error = query.lastError().text();
        db.close();
        QSqlDatabase::removeDatabase(connectionName);
        return {};
    }
    while (query.next()) {
        const int to = indexByAddr.value(normalizeAddr(query.value(0).toString()), -1);
        if (to >= 0 && parent[to] == -1) {
            parent[to] = -2;
            parentLabel[to] = QStringLiteral("ROOT:%1").arg(query.value(1).toString());
            queue.push_back(to);
        }
    }

    auto runBfs = [&]() {
        while (qh < queue.size()) {
            const int current = queue[qh++];
            for (int edgeId = head[current]; edgeId >= 0; edgeId = next[edgeId]) {
                const int to = edges[edgeId].to;
                if (parent[to] == -1) {
                    parent[to] = current;
                    parentLabel[to] = edges[edgeId].label.isEmpty()
                        ? QStringLiteral("?")
                        : edges[edgeId].label;
                    queue.push_back(to);
                }
            }
        }
    };

    runBfs();
    const int rootReachable = queue.size();
    int rootReachableContainers = 0;
    for (int i = 0; i < rootReachable; ++i) {
        if (objects[queue[i]].container) {
            ++rootReachableContainers;
        }
    }
    QVector<int> orphanIncoming(objects.size(), 0);
    for (const EdgeMini &edge : edges) {
        if (parent[edge.from] == -1 && parent[edge.to] == -1) {
            ++orphanIncoming[edge.to];
        }
    }

    auto startOrphanComponent = [&](int objectId) {
        const QString type = objects[objectId].type.isEmpty()
            ? QStringLiteral("unknown")
            : objects[objectId].type;
        parent[objectId] = -2;
        parentLabel[objectId] = QStringLiteral("ROOT:ORPHAN:%1").arg(type);
        queue.push_back(objectId);
        runBfs();
    };

    int orphanComponents = 0;
    int zeroIncomingHeads = 0;
    for (int i = 0; i < objects.size(); ++i) {
        if (parent[i] == -1 && orphanIncoming[i] == 0) {
            startOrphanComponent(i);
            ++orphanComponents;
            ++zeroIncomingHeads;
        }
    }

    int cyclicFallbacks = 0;
    for (int i = 0; i < objects.size(); ++i) {
        if (parent[i] == -1) {
            startOrphanComponent(i);
            ++orphanComponents;
            ++cyclicFallbacks;
        }
    }
    if (log) {
        log(QStringLiteral("container flame: root reachable %1 objects, %2 containers, orphan components %3 (zero-incoming heads %4, cyclic fallbacks %5)")
                .arg(rootReachable)
                .arg(rootReachableContainers)
                .arg(orphanComponents)
                .arg(zeroIncomingHeads)
                .arg(cyclicFallbacks));
        if (!completenessWarning.isEmpty()) {
            log(completenessWarning);
        }
    }

    auto graph = std::make_shared<FlameView::FlameGraph>();
    FlameView::FlameGraph::Node root;
    root.label = QStringLiteral("container heap");
    root.searchText = root.label;
    graph->nodes.push_back(root);
    graph->root = 0;
    graph->warning = completenessWarning;

    QVector<PathSegment> path;
    for (int i = 0; i < objects.size(); ++i) {
        if (!objects[i].container) {
            continue;
        }
        path.clear();
        int current = i;
        int guard = 0;
        while (current >= 0 && guard++ < objects.size() + 4) {
            if (parent[current] == -2) {
                if (objects[current].container) {
                    path.push_back(containerSegment(objects[current], QString(), incomingEdges[current], incomingContainerEdges[current]));
                }
                path.push_back(rootSegment(groupedRootLabel(parentLabel[current])));
                path.push_back(rootSegment(rootGroupLabel(parentLabel[current])));
                break;
            }
            if (objects[current].container) {
                path.push_back(containerSegment(objects[current], parentLabel[current], incomingEdges[current], incomingContainerEdges[current]));
            }
            current = parent[current];
        }
        std::reverse(path.begin(), path.end());
        if (path.isEmpty()) {
            continue;
        }
        const quint64 weight = objects[i].bytes ? objects[i].bytes : 1;
        addPath(*graph, path, weight);
        graph->total += weight;
        ++graph->containerCount;
        if (i > 0 && i % 100000 == 0 && log) {
            log(QStringLiteral("container flame: aggregated through object %1").arg(i));
        }
    }

    sortChildren(*graph, graph->root);
    db.close();
    QSqlDatabase::removeDatabase(connectionName);
    return graph;
}

} // namespace

FlameView::FlameView(QWidget *parent)
    : QWidget(parent),
      m_status(new QLabel(tr("Open or generate a TSV first."), this)),
      m_search(new QLineEdit(this)),
      m_rebuild(new QPushButton(tr("Build Container Flame"), this)),
      m_reset(new QPushButton(tr("Reset"), this)),
      m_scene(new QGraphicsScene(this)),
      m_view(new QGraphicsView(m_scene, this))
{
    auto *layout = new QVBoxLayout(this);
    auto *toolbar = new QHBoxLayout();
    m_search->setPlaceholderText(tr("Search label or address"));
    toolbar->addWidget(m_rebuild);
    toolbar->addWidget(m_reset);
    toolbar->addWidget(m_search, 1);
    layout->addLayout(toolbar);
    layout->addWidget(m_status);
    layout->addWidget(m_view, 1);

    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->setResizeAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->viewport()->installEventFilter(this);
    connect(m_rebuild, &QPushButton::clicked, this, &FlameView::rebuild);
    connect(m_reset, &QPushButton::clicked, this, &FlameView::resetZoom);
    connect(m_search, &QLineEdit::returnPressed, this, &FlameView::search);
}

void FlameView::setDatabasePath(const QString &dbPath)
{
    m_dbPath = dbPath;
    m_loaded = false;
    m_loading = false;
    m_currentRoot = 0;
    m_graph.reset();
    m_scene->clear();
    m_status->setText(dbPath.isEmpty() ? tr("Open or generate a TSV first.")
                                       : tr("Container flame is not built yet."));
}

void FlameView::ensureLoaded()
{
    if (!m_loaded && !m_loading && !m_dbPath.isEmpty()) {
        startBuild();
    }
}

void FlameView::rebuild()
{
    if (m_dbPath.isEmpty()) {
        m_status->setText(tr("No SQLite cache loaded."));
        return;
    }
    m_loaded = false;
    m_graph.reset();
    startBuild();
}

void FlameView::startBuild()
{
    if (m_loading) {
        return;
    }
    m_loading = true;
    m_scene->clear();
    m_status->setText(tr("Loading container flame graph..."));
    m_rebuild->setEnabled(false);
    const QString dbPath = m_dbPath;

    QThread *thread = QThread::create([this, dbPath]() {
        QString error;
        auto graph = buildGraphFromDatabase(dbPath,
            [this](const QString &message) {
                QMetaObject::invokeMethod(this, [this, message]() {
                    emit log(message);
                    m_status->setText(message);
                }, Qt::QueuedConnection);
            },
            &error);
        QMetaObject::invokeMethod(this, [this, graph, error]() {
            finishBuild(graph, error);
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void FlameView::finishBuild(const std::shared_ptr<FlameGraph> &graph, const QString &error)
{
    m_loading = false;
    m_rebuild->setEnabled(true);
    if (!graph) {
        m_status->setText(tr("Container flame failed: %1").arg(error));
        return;
    }
    m_graph = graph;
    m_currentRoot = m_graph->root;
    m_loaded = true;
    render();
}

void FlameView::render()
{
    m_scene->clear();
    if (!m_graph || m_graph->nodes.isEmpty()) {
        return;
    }
    const int root = (m_currentRoot >= 0 && m_currentRoot < m_graph->nodes.size())
        ? m_currentRoot
        : m_graph->root;
    const double width = qMax(1600, m_view->viewport()->width() - 24);
    drawNode(root, 0.0, 0.0, width, 0, m_graph->nodes[root].value);
    m_scene->setSceneRect(m_scene->itemsBoundingRect().adjusted(-4, -4, 4, 4));
    resetViewTransform();
    QString status = tr("Container flame loaded: %1 containers, %2 nodes, %3 container bytes. Wheel zooms, drag pans, click a block to drill down.")
                         .arg(m_graph->containerCount)
                         .arg(m_graph->nodes.size())
                         .arg(formatBytes(m_graph->total));
    if (!m_graph->warning.isEmpty()) {
        status += QStringLiteral(" ") + m_graph->warning;
    }
    m_status->setText(status);
}

void FlameView::drawNode(int nodeId, double x, double y, double width, int depth, quint64 total)
{
    Q_UNUSED(total);
    const auto &node = m_graph->nodes[nodeId];
    if (nodeId != m_graph->root) {
        auto *rect = m_scene->addRect(x, y, width, 20.0, QPen(Qt::white), QBrush(flameColor(depth)));
        const QString tooltip = node.tooltip.isEmpty()
            ? QStringLiteral("%1\nsubtree bytes: %2 (%3)")
                  .arg(node.label)
                  .arg(formatBytes(node.value))
                  .arg(node.value)
            : QStringLiteral("%1\nsubtree bytes: %2 (%3)")
                  .arg(node.tooltip)
                  .arg(formatBytes(node.value))
                  .arg(node.value);
        rect->setToolTip(tooltip);
        rect->setData(0, node.searchText.isEmpty() ? node.label : node.searchText);
        rect->setData(1, QString::number(node.value));
        rect->setData(2, nodeId);
        if (!node.addr.isEmpty()) {
            rect->setData(3, node.addr);
        }
        if (width > 42.0) {
            QString label = node.label;
            const int maxChars = static_cast<int>(width / 7.0);
            if (label.size() > maxChars) {
                label = label.left(std::max(1, maxChars - 3)) + QStringLiteral("...");
            }
            auto *text = m_scene->addText(label);
            text->setDefaultTextColor(Qt::black);
            text->setPos(x + 3.0, y + 1.0);
            text->setTextWidth(width - 4.0);
            text->setData(0, node.searchText.isEmpty() ? node.label : node.searchText);
            text->setData(2, nodeId);
            if (!node.addr.isEmpty()) {
                text->setData(3, node.addr);
            }
        }
    }

    if (!node.value) {
        return;
    }
    double cursor = x;
    for (int childId : node.children) {
        const auto &child = m_graph->nodes[childId];
        const double childWidth = width * static_cast<double>(child.value) /
                                  static_cast<double>(node.value);
        if (childWidth >= 0.35) {
            const double childY = nodeId == m_graph->root ? y : y + 24.0;
            drawNode(childId, cursor, childY, childWidth, depth + 1, total);
        }
        cursor += childWidth;
    }
}

void FlameView::search()
{
    const QString term = m_search->text().trimmed().toLower();
    for (QGraphicsItem *item : m_scene->items()) {
        auto *rect = qgraphicsitem_cast<QGraphicsRectItem *>(item);
        if (!rect) {
            continue;
        }
        const QString label = rect->data(0).toString().toLower();
        rect->setPen(term.isEmpty() || !label.contains(term)
                         ? QPen(Qt::white)
                         : QPen(Qt::black, 2.0));
    }
}

bool FlameView::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != m_view->viewport()) {
        return QWidget::eventFilter(watched, event);
    }

    if (event->type() == QEvent::Wheel) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        const double factor = wheel->angleDelta().y() > 0 ? 1.18 : 1.0 / 1.18;
        m_view->scale(factor, factor);
        event->accept();
        return true;
    }

    if (event->type() == QEvent::MouseButtonPress) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        const QPoint viewPos =
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            mouse->position().toPoint();
#else
            mouse->pos();
#endif
        if (mouse->button() == Qt::LeftButton) {
            QGraphicsItem *item = m_scene->itemAt(m_view->mapToScene(viewPos), m_view->transform());
            while (item && !item->data(2).isValid()) {
                item = item->parentItem();
            }
            if (item && item->data(2).isValid()) {
                zoomToNode(item->data(2).toInt());
                event->accept();
                return true;
            }
        } else if (mouse->button() == Qt::RightButton) {
            QGraphicsItem *item =
                m_scene->itemAt(m_view->mapToScene(viewPos), m_view->transform());
            while (item && !item->data(3).isValid()) {
                item = item->parentItem();
            }
            if (item && item->data(3).isValid()) {
                const QString addr = normalizeAddr(item->data(3).toString());
                QApplication::clipboard()->setText(addr);
                emit log(QStringLiteral("copied address: %1").arg(addr));
                event->accept();
                return true;
            }
        }
    }

    return QWidget::eventFilter(watched, event);
}

void FlameView::zoomToNode(int nodeId)
{
    if (!m_graph || nodeId < 0 || nodeId >= m_graph->nodes.size()) {
        return;
    }
    m_currentRoot = nodeId;
    render();
}

void FlameView::resetZoom()
{
    if (m_graph) {
        m_currentRoot = m_graph->root;
        render();
        return;
    }
    resetViewTransform();
}

void FlameView::resetViewTransform()
{
    m_view->resetTransform();
    const QRectF scene = m_scene->sceneRect();
    if (scene.isEmpty()) {
        return;
    }
    const double viewportWidth = qMax(1, m_view->viewport()->width() - 24);
    const double scale = viewportWidth / qMax(1.0, scene.width());
    if (scale > 0.0 && scale < 1.0) {
        m_view->scale(scale, scale);
    }
    m_view->horizontalScrollBar()->setValue(m_view->horizontalScrollBar()->minimum());
    m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->minimum());
}
