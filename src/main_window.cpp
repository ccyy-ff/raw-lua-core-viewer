#include "main_window.h"

#include "drop_line_edit.h"
#include "flame_view.h"

#include <QAbstractAnimation>
#include <QAbstractItemView>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGraphicsItem>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QParallelAnimationGroup>
#include <QPalette>
#include <QPen>
#include <QPlainTextEdit>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QSplitter>
#include <QSpinBox>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlQueryModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QTableView>
#include <QTableWidget>
#include <QTabWidget>
#include <QThread>
#include <QTime>
#include <QVBoxLayout>
#include <QVector>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

QString defaultOutDir()
{
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return QDir(documents.isEmpty() ? QDir::homePath() : documents).filePath(QStringLiteral("raw_view_out"));
}

QPushButton *browseButton()
{
    auto *button = new QPushButton(QStringLiteral("..."));
    button->setFixedWidth(34);
    return button;
}

void setupTable(QTableWidget *table, const QStringList &headers)
{
    table->clear();
    table->setRowCount(0);
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setStretchLastSection(false);
    table->verticalHeader()->setVisible(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setWordWrap(false);
    table->clearSelection();
}

void addRow(QTableWidget *table, const QStringList &values)
{
    const int row = table->rowCount();
    table->insertRow(row);
    for (int col = 0; col < values.size(); ++col) {
        table->setItem(row, col, new QTableWidgetItem(values.at(col)));
    }
}

constexpr int AddressRole = Qt::UserRole + 1;

void setAddressLink(QTableWidget *table, int row, int column, const QString &addr)
{
    QTableWidgetItem *item = table->item(row, column);
    const QString normalized = normalizeAddr(addr);
    if (!item || normalized == QLatin1String("0x0")) {
        return;
    }
    item->setData(AddressRole, normalized);
    QFont font = item->font();
    font.setUnderline(true);
    item->setFont(font);
    item->setForeground(table->palette().color(QPalette::Link));
}

QString bytesText(quint64 bytes)
{
    static const QStringList units = { QStringLiteral("B"), QStringLiteral("KB"),
                                      QStringLiteral("MB"), QStringLiteral("GB"),
                                      QStringLiteral("TB") };
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size()) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0
        ? QStringLiteral("%1B").arg(bytes)
        : QStringLiteral("%1%2").arg(value, 0, 'f', 2).arg(units.at(unit));
}

QString elapsedText(qint64 elapsedMs)
{
    const qint64 totalSeconds = qMax<qint64>(0, elapsedMs / 1000);
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds % 3600) / 60;
    const qint64 seconds = totalSeconds % 60;
    if (hours > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hours, 2, 10, QLatin1Char('0'))
            .arg(minutes, 2, 10, QLatin1Char('0'))
            .arg(seconds, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'));
}

QVariant scalar(QSqlDatabase db, const QString &sql)
{
    QSqlQuery query(db);
    if (query.exec(sql) && query.next()) {
        return query.value(0);
    }
    return {};
}

struct RefVisualNode {
    QString addr;
    QString type;
    QString direction;
    QString edgeLabel;
    QString extra;
    QString contentLine;
    quint64 bytes = 0;
    int edgeCount = 0;
    bool isRoot = false;
    bool isOmitted = false;
    int omittedCount = 0;
};

constexpr double RefsNodeWidth = 340.0;
constexpr double RefsNodeHeight = 62.0;

QString clipped(QString text, int maxChars)
{
    text = text.simplified();
    if (text.size() <= maxChars) {
        return text;
    }
    return text.left(qMax(1, maxChars - 3)) + QStringLiteral("...");
}

QFont refsFont(int pointSize = 9, bool bold = false)
{
    QFont font(QStringLiteral("Segoe UI"));
    font.setPointSize(pointSize);
    font.setBold(bold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.0);
    font.setStyleStrategy(QFont::PreferAntialias);
    return font;
}

QString cleanedExtra(QString extra)
{
    extra = extra.simplified();
    static const QRegularExpression ttPrefix(QStringLiteral("^tt=\\d+\\s+"));
    extra.remove(ttPrefix);
    return extra;
}

QString sampleValueText(const QString &description, const QString &type, const QString &addr)
{
    QString actualType = type.trimmed();
    QString text = description.trimmed();
    if (actualType.isEmpty()) {
        const int colon = text.indexOf(QLatin1Char(':'));
        const int at = text.indexOf(QLatin1Char('@'));
        int cut = -1;
        if (colon >= 0 && at >= 0) {
            cut = qMin(colon, at);
        } else {
            cut = qMax(colon, at);
        }
        if (cut > 0) {
            actualType = text.left(cut);
        }
    }
    if (actualType.isEmpty()) {
        actualType = QStringLiteral("value");
    }

    QString value = text;
    static const QRegularExpression stringText(QStringLiteral("\\btext=(.*)$"));
    const QRegularExpressionMatch stringMatch = stringText.match(text);
    if (actualType == QLatin1String("string") && stringMatch.hasMatch()) {
        value = stringMatch.captured(1);
    } else if (text.startsWith(actualType + QLatin1Char(':'))) {
        value = text.mid(actualType.size() + 1).trimmed();
    } else if (text.startsWith(actualType + QLatin1Char('@'))) {
        value = normalizeAddr(text);
        if (value == QStringLiteral("0x0") && !addr.isEmpty()) {
            value = normalizeAddr(addr);
        }
    } else if (!addr.isEmpty() && normalizeAddr(addr) != QStringLiteral("0x0") &&
               (actualType == QLatin1String("table") ||
                actualType == QLatin1String("dict") ||
                actualType == QLatin1String("list") ||
                actualType == QLatin1String("listproxy") ||
                actualType == QLatin1String("dictproxy") ||
                actualType == QLatin1String("function") ||
                actualType == QLatin1String("userdata") ||
                actualType == QLatin1String("thread") ||
                actualType == QLatin1String("class") ||
                actualType == QLatin1String("instance") ||
                actualType == QLatin1String("proto") ||
                actualType == QLatin1String("upvalue"))) {
        value = normalizeAddr(addr);
    }

    return QStringLiteral("[%1]: %2").arg(actualType, value);
}

QString edgeText(QString label)
{
    label = label.trimmed();
    if (label.startsWith(QStringLiteral("key:"))) {
        return QStringLiteral("key %1").arg(sampleValueText(label.mid(4), QString(), QString()));
    }
    return sampleValueText(label, QString(), QString());
}

QString relationObjectText(const QString &addr, const QString &type, quint64 bytes, const QString &extra)
{
    const QString normalized = normalizeAddr(addr);
    const QString actualType = type.trimmed().isEmpty() ? QStringLiteral("unknown") : type.trimmed();
    QStringList parts;
    parts << QStringLiteral("[%1] %2").arg(actualType, normalized);
    if (bytes > 0) {
        parts << bytesText(bytes);
    }

    const QString cleaned = cleanedExtra(extra);
    if (actualType == QLatin1String("string")) {
        static const QRegularExpression textRegex(QStringLiteral("\\btext=(.*)$"));
        const QRegularExpressionMatch match = textRegex.match(cleaned);
        if (match.hasMatch()) {
            parts << QStringLiteral("text=%1").arg(match.captured(1));
        }
    } else if (!cleaned.isEmpty()) {
        parts << cleaned;
    }
    return parts.join(QStringLiteral("  "));
}

QString objectNodeTitle(const RefVisualNode &node)
{
    if (node.isOmitted) {
        return QStringLiteral("omitted %1 smaller refs").arg(node.omittedCount);
    }
    if (node.isRoot) {
        return clipped(QStringLiteral("ROOT:%1").arg(node.edgeLabel), 56);
    }
    const QString type = node.type.isEmpty() ? QStringLiteral("unknown") : node.type;
    return clipped(QStringLiteral("%1@%2  %3").arg(type, node.addr, bytesText(node.bytes)), 54);
}

QString objectNodeTitleFull(const RefVisualNode &node)
{
    if (node.isOmitted) {
        return QStringLiteral("omitted %1 smaller refs").arg(node.omittedCount);
    }
    if (node.isRoot) {
        return QStringLiteral("ROOT:%1").arg(node.edgeLabel);
    }
    const QString type = node.type.isEmpty() ? QStringLiteral("unknown") : node.type;
    return QStringLiteral("%1@%2  %3").arg(type, node.addr, bytesText(node.bytes));
}

QString fullObjectContentLine(const RefVisualNode &node)
{
    if (node.isOmitted || node.isRoot) {
        return {};
    }
    if (!node.contentLine.isEmpty()) {
        return node.contentLine;
    }
    const QString extra = cleanedExtra(node.extra);
    if (extra.isEmpty()) {
        return {};
    }
    if (node.type == QLatin1String("string")) {
        static const QRegularExpression textRegex(QStringLiteral("text=(.*)$"));
        const QRegularExpressionMatch match = textRegex.match(extra);
        if (match.hasMatch()) {
            return QStringLiteral("text=%1").arg(match.captured(1));
        }
    }
    if (node.type == QLatin1String("function") || node.type == QLatin1String("proto")) {
        return extra;
    }
    return {};
}

QString objectNodeSubtitleFull(const RefVisualNode &node)
{
    if (node.isOmitted) {
        return QStringLiteral("hidden by limit");
    }
    if (node.isRoot) {
        return QStringLiteral("root reference");
    }
    const QString content = fullObjectContentLine(node);
    if (!content.isEmpty()) {
        return content;
    }
    if (!node.edgeLabel.isEmpty()) {
        return node.edgeLabel;
    }
    return QStringLiteral("no sampled content");
}

QString objectNodeSubtitle(const RefVisualNode &node)
{
    return clipped(objectNodeSubtitleFull(node), 90);
}

QString fullNodeInfo(const RefVisualNode &node)
{
    QStringList lines;
    if (node.isOmitted) {
        lines << QStringLiteral("[Omitted]")
              << QStringLiteral("count: %1").arg(node.omittedCount);
        return lines.join(QLatin1Char('\n'));
    }
    if (node.isRoot) {
        lines << QStringLiteral("[Root]")
              << QStringLiteral("label: %1").arg(node.edgeLabel);
        return lines.join(QLatin1Char('\n'));
    }

    const QString type = node.type.isEmpty() ? QStringLiteral("unknown") : node.type;
    const QString content = objectNodeSubtitleFull(node);
    const QString extra = cleanedExtra(node.extra);

    lines << QStringLiteral("[Object]")
          << QStringLiteral("type: %1").arg(type)
          << QStringLiteral("addr: %1").arg(node.addr)
          << QStringLiteral("bytes: %1 (%2)").arg(bytesText(node.bytes)).arg(node.bytes);
    if (!node.direction.isEmpty()) {
        lines << QStringLiteral("direction: %1").arg(node.direction);
    }

    if (node.edgeCount > 0) {
        lines << QStringLiteral("")
              << QStringLiteral("[Reference]")
              << QStringLiteral("edge count: %1").arg(node.edgeCount);
    } else if (!node.edgeLabel.isEmpty()) {
        lines << QStringLiteral("")
              << QStringLiteral("[Reference]");
    }
    if (!node.edgeLabel.isEmpty() && !content.contains(node.edgeLabel)) {
        lines << QStringLiteral("edge: %1").arg(node.edgeLabel);
    }

    if (!content.isEmpty() && content != QStringLiteral("no sampled content")) {
        lines << QStringLiteral("")
              << QStringLiteral("[Content]")
              << content;
    }

    if (!extra.isEmpty() && !content.contains(extra)) {
        lines << QStringLiteral("")
              << QStringLiteral("[Raw extra]")
              << extra;
    }

    if (node.edgeCount > 0 && node.edgeLabel.isEmpty() && content.isEmpty()) {
        lines << QStringLiteral("edge count: %1").arg(node.edgeCount);
    }
    return lines.join(QLatin1Char('\n'));
}

QString refsTypePredicate(const QString &mode)
{
    if (mode == QLatin1String("containers")) {
        return QStringLiteral(
            " AND o.type IN ('table','dict','list','listproxy','dictproxy','class','instance')");
    }
    if (mode == QLatin1String("tables")) {
        return QStringLiteral(" AND o.type='table'");
    }
    if (mode == QLatin1String("dicts")) {
        return QStringLiteral(" AND o.type IN ('dict','dictproxy')");
    }
    if (mode == QLatin1String("lists")) {
        return QStringLiteral(" AND o.type IN ('list','listproxy')");
    }
    if (mode == QLatin1String("objects")) {
        return QStringLiteral(" AND o.type IN ('class','instance')");
    }
    if (mode == QLatin1String("functions")) {
        return QStringLiteral(" AND o.type IN ('function','proto','upvalue')");
    }
    return {};
}

QString refsOrderBy(const QString &mode, const QString &addressColumn)
{
    if (mode == QLatin1String("references")) {
        return QStringLiteral(" ORDER BY COUNT(*) DESC, COALESCE(o.bytes,0) DESC, %1")
            .arg(addressColumn);
    }
    if (mode == QLatin1String("type")) {
        return QStringLiteral(" ORDER BY COALESCE(o.type,'unknown'), COALESCE(o.bytes,0) DESC, %1")
            .arg(addressColumn);
    }
    if (mode == QLatin1String("address")) {
        return QStringLiteral(" ORDER BY %1").arg(addressColumn);
    }
    return QStringLiteral(" ORDER BY COALESCE(o.bytes,0) DESC, %1").arg(addressColumn);
}

QString compactRelationSummary(const RefVisualNode &node)
{
    QStringList labels = node.edgeLabel.split(QStringLiteral(", "), Qt::SkipEmptyParts);
    QString summary;
    if (!labels.isEmpty()) {
        summary = edgeText(labels.constFirst());
    }
    if (node.edgeCount > 1) {
        const int hidden = qMax(0, node.edgeCount - 1);
        const QString countText = hidden > 0
            ? QStringLiteral("%1 refs, +%2 labels").arg(node.edgeCount).arg(hidden)
            : QStringLiteral("%1 refs").arg(node.edgeCount);
        summary = summary.isEmpty()
            ? countText
            : QStringLiteral("%1  |  %2").arg(summary, countText);
    }
    return summary;
}

QString compactAddress(const QString &addr)
{
    return addr.size() <= 15
        ? addr
        : addr.left(5) + QStringLiteral("...") + addr.right(7);
}

QColor mixColor(const QColor &a, const QColor &b, double t)
{
    t = qBound(0.0, t, 1.0);
    return QColor(static_cast<int>(a.red() + (b.red() - a.red()) * t),
                  static_cast<int>(a.green() + (b.green() - a.green()) * t),
                  static_cast<int>(a.blue() + (b.blue() - a.blue()) * t));
}

QColor byteHeatColor(quint64 bytes, quint64 maxBytes)
{
    if (maxBytes == 0 || bytes == 0) {
        return QColor("#edf4fb");
    }
    const double ratio = std::log1p(static_cast<double>(bytes)) /
                         std::log1p(static_cast<double>(maxBytes));
    if (ratio < 0.5) {
        return mixColor(QColor("#dff1fb"), QColor("#69b3d2"), ratio / 0.5);
    }
    return mixColor(QColor("#f0c15c"), QColor("#d85b5b"), (ratio - 0.5) / 0.5);
}

QColor readableTextColor(const QColor &color)
{
    const int luminance = (color.red() * 299 + color.green() * 587 + color.blue() * 114) / 1000;
    return luminance < 128 ? QColor("#ffffff") : QColor("#111827");
}

QRectF addRefsNode(QGraphicsScene *scene,
                   const QPointF &center,
                   const RefVisualNode &node,
                   const QColor &fill,
                   const QColor &textColor = Qt::black,
                   const QPainterPath &highlightPath = QPainterPath())
{
    const QString hoverInfo = fullNodeInfo(node);
    const double width = node.isOmitted ? 240.0 : RefsNodeWidth;
    const double height = RefsNodeHeight;
    const QRectF rect(center.x() - width / 2.0, center.y() - height / 2.0, width, height);
    auto applyItemData = [&](QGraphicsItem *item) {
        item->setZValue(2.0);
        if (!node.addr.isEmpty() && !node.isOmitted && !node.isRoot) {
            item->setData(0, node.addr);
        }
        if (!highlightPath.isEmpty()) {
            item->setData(1, QVariant::fromValue(highlightPath));
        }
        item->setData(4, hoverInfo);
    };

    auto *box = scene->addRect(rect, QPen(QColor("#d3dae4")), QBrush(fill));
    applyItemData(box);

    QFont titleFont = refsFont(8, true);
    auto *title = scene->addText(objectNodeTitle(node), titleFont);
    title->setDefaultTextColor(textColor);
    title->setTextWidth(width - 16.0);
    title->setPos(rect.left() + 8.0, rect.top() + 5.0);
    applyItemData(title);

    QFont subFont = refsFont(8, false);
    auto *subtitle = scene->addText(objectNodeSubtitle(node), subFont);
    subtitle->setDefaultTextColor(textColor);
    subtitle->setTextWidth(width - 16.0);
    subtitle->setPos(rect.left() + 8.0, rect.top() + 28.0);
    applyItemData(subtitle);

    return rect;
}

void addRefsLine(QGraphicsScene *scene,
                 const QPointF &from,
                 const QPointF &to,
                 const QColor &color)
{
    QPen pen(color, 1.15);
    pen.setCosmetic(true);
    auto *line = scene->addLine(QLineF(from, to), pen);
    line->setZValue(0.25);
}

void addArrow(QGraphicsScene *scene, const QPointF &from, const QPointF &to, const QColor &color)
{
    QPen pen(color, 2.0);
    auto *line = scene->addLine(QLineF(from, to), pen);
    line->setZValue(0.5);
    const double angle = std::atan2(to.y() - from.y(), to.x() - from.x());
    const double arrowSize = 10.0;
    const double pi = 3.14159265358979323846;
    const QPointF p1 = to - QPointF(std::cos(angle - pi / 6.0) * arrowSize,
                                    std::sin(angle - pi / 6.0) * arrowSize);
    const QPointF p2 = to - QPointF(std::cos(angle + pi / 6.0) * arrowSize,
                                    std::sin(angle + pi / 6.0) * arrowSize);
    auto *head1 = scene->addLine(QLineF(to, p1), pen);
    auto *head2 = scene->addLine(QLineF(to, p2), pen);
    head1->setZValue(0.5);
    head2->setZValue(0.5);
}

quint64 groupedRefCount(QSqlDatabase db, const QString &sql, const QString &addr)
{
    QSqlQuery query(db);
    query.prepare(sql);
    query.addBindValue(addr);
    if (query.exec() && query.next()) {
        return query.value(0).toULongLong();
    }
    return 0;
}

QVector<RefVisualNode> loadGroupedRefs(QSqlDatabase db,
                                       const QString &sql,
                                       const QString &addr,
                                       int limit,
                                       const std::function<void(const QString &)> &log,
                                       const QString &errorPrefix)
{
    QVector<RefVisualNode> nodes;
    QSqlQuery query(db);
    query.prepare(sql);
    query.addBindValue(addr);
    query.addBindValue(limit);
    if (!query.exec()) {
        if (log) {
            log(QStringLiteral("%1 query failed: %2").arg(errorPrefix, query.lastError().text()));
        }
        return nodes;
    }
    while (query.next()) {
        RefVisualNode node;
        node.addr = normalizeAddr(query.value(0).toString());
        node.type = query.value(1).toString();
        node.bytes = query.value(2).toULongLong();
        node.extra = query.value(3).toString();
        node.edgeLabel = query.value(4).toString();
        node.edgeCount = query.value(5).toInt();
        nodes.push_back(node);
    }
    return nodes;
}

QWidget *tablePanel(const QString &title, QTableWidget *table, QWidget *parent)
{
    auto *panel = new QWidget(parent);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(new QLabel(title, panel));
    layout->addWidget(table, 1);
    return panel;
}

void stretchTableColumn(QTableWidget *table, int stretchColumn)
{
    auto *header = table->horizontalHeader();
    for (int col = 0; col < table->columnCount(); ++col) {
        header->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    }
    if (stretchColumn >= 0 && stretchColumn < table->columnCount()) {
        header->setSectionResizeMode(stretchColumn, QHeaderView::Stretch);
    }
    table->resizeRowsToContents();
    table->scrollToTop();
}

void setAddressTableColumns(QTableWidget *table, const QVector<int> &widths, int stretchColumn)
{
    auto *header = table->horizontalHeader();
    header->setStretchLastSection(false);
    for (int col = 0; col < table->columnCount(); ++col) {
        if (col == stretchColumn) {
            header->setSectionResizeMode(col, QHeaderView::Stretch);
        } else {
            header->setSectionResizeMode(col, QHeaderView::Interactive);
            const int width = col < widths.size() ? widths.at(col) : 90;
            header->resizeSection(col, qMax(48, width));
        }
    }
    table->resizeRowsToContents();
    table->scrollToTop();
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent),
      m_binary(new DropLineEdit(this)),
      m_core(new DropLineEdit(this)),
      m_luaState(new QLineEdit(QStringLiteral("auto"), this)),
      m_outDir(new DropLineEdit(this)),
      m_minScanBytes(new QSpinBox(this)),
      m_edgeLimit(new QSpinBox(this)),
      m_maxObjects(new QSpinBox(this)),
      m_start(new QPushButton(tr("Start Analysis"), this)),
      m_openTsv(new QPushButton(tr("Open TSV"), this)),
      m_stop(new QPushButton(tr("Stop"), this)),
      m_log(new QPlainTextEdit(this)),
      m_tabs(new QTabWidget(this)),
      m_overview(new QLabel(this)),
      m_metaTable(new QTableView(this)),
      m_typesTable(new QTableView(this)),
      m_topType(new QComboBox(this)),
      m_topCount(new QSpinBox(this)),
      m_topSort(new QComboBox(this)),
      m_topObjectsTable(new QTableView(this)),
      m_addrBack(new QPushButton(this)),
      m_addrInput(new QLineEdit(this)),
      m_addrSummary(new QLabel(this)),
      m_samplesTable(new QTableWidget(this)),
      m_outgoingTable(new QTableWidget(this)),
      m_refsBack(new QPushButton(this)),
      m_refsForward(new QPushButton(this)),
      m_refsInput(new QLineEdit(this)),
      m_refsType(new QComboBox(this)),
      m_refsSort(new QComboBox(this)),
      m_refsLimit(new QSpinBox(this)),
      m_refsBreadcrumb(new QLabel(this)),
      m_refsDetails(new QPlainTextEdit(this)),
      m_refsScene(new QGraphicsScene(this)),
      m_refsView(new QGraphicsView(m_refsScene, this)),
      m_flame(new FlameView(this)),
      m_metaModel(new QSqlQueryModel(this)),
      m_typesModel(new QSqlQueryModel(this)),
      m_topObjectsModel(new QStandardItemModel(this))
{
    setWindowTitle(tr("Raw Lua Core Viewer"));
    resize(1280, 820);

    m_outDir->setText(defaultOutDir());
    m_minScanBytes->setRange(0, 2147483647);
    m_minScanBytes->setSingleStep(65536);
    m_minScanBytes->setValue(1);
    m_edgeLimit->setRange(0, 100000000);
    m_edgeLimit->setValue(0);
    m_maxObjects->setRange(1, 100000000);
    m_maxObjects->setValue(8000000);
    m_topType->addItem(tr("All Containers"), QString());
    m_topType->addItem(tr("Dict"), QStringLiteral("dict"));
    m_topType->addItem(tr("Table"), QStringLiteral("table"));
    m_topType->addItem(tr("List"), QStringLiteral("list"));
    m_topType->addItem(tr("Dict Proxy"), QStringLiteral("dictproxy"));
    m_topType->addItem(tr("List Proxy"), QStringLiteral("listproxy"));
    m_topType->addItem(tr("Class"), QStringLiteral("class"));
    m_topType->addItem(tr("Instance"), QStringLiteral("instance"));
    m_topCount->setRange(1, 100000);
    m_topCount->setValue(30);
    m_topSort->addItem(tr("Memory"), QStringLiteral("memory"));
    m_topSort->addItem(tr("Entries"), QStringLiteral("entries"));
    m_topSort->addItem(tr("Load"), QStringLiteral("load"));
    m_topSort->addItem(tr("Incoming References"), QStringLiteral("incoming"));
    m_topSort->addItem(tr("Outgoing References"), QStringLiteral("outgoing"));
    m_stop->setEnabled(false);
    m_addrBack->setIcon(style()->standardIcon(QStyle::SP_ArrowBack));
    m_addrBack->setToolTip(tr("Back to the previous address"));
    m_addrBack->setFixedWidth(34);
    m_addrBack->setEnabled(false);
    m_log->setReadOnly(true);
    m_addrSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_addrSummary->setWordWrap(false);

    auto *binaryBrowse = browseButton();
    auto *coreBrowse = browseButton();
    auto *outBrowse = browseButton();
    connect(binaryBrowse, &QPushButton::clicked, this, &MainWindow::chooseBinary);
    connect(coreBrowse, &QPushButton::clicked, this, &MainWindow::chooseCore);
    connect(outBrowse, &QPushButton::clicked, this, &MainWindow::chooseOutDir);

    auto *top = new QWidget(this);
    auto *grid = new QGridLayout(top);
    grid->addWidget(new QLabel(tr("Binary")), 0, 0);
    grid->addWidget(m_binary, 0, 1);
    grid->addWidget(binaryBrowse, 0, 2);
    grid->addWidget(new QLabel(tr("Core")), 1, 0);
    grid->addWidget(m_core, 1, 1);
    grid->addWidget(coreBrowse, 1, 2);
    grid->addWidget(new QLabel(tr("lua_state")), 2, 0);
    grid->addWidget(m_luaState, 2, 1);
    grid->addWidget(new QLabel(tr("Output Dir")), 3, 0);
    grid->addWidget(m_outDir, 3, 1);
    grid->addWidget(outBrowse, 3, 2);
    grid->addWidget(new QLabel(tr("min_scan_bytes")), 0, 3);
    grid->addWidget(m_minScanBytes, 0, 4);
    grid->addWidget(new QLabel(tr("edge_limit")), 1, 3);
    grid->addWidget(m_edgeLimit, 1, 4);
    grid->addWidget(new QLabel(tr("max_objects")), 2, 3);
    grid->addWidget(m_maxObjects, 2, 4);
    grid->addWidget(m_start, 0, 5);
    grid->addWidget(m_openTsv, 1, 5);
    grid->addWidget(m_stop, 2, 5);
    grid->setColumnStretch(1, 1);

    auto *overviewPage = new QWidget(this);
    auto *overviewLayout = new QVBoxLayout(overviewPage);
    overviewLayout->addWidget(m_overview);

    auto *overviewTables = new QSplitter(Qt::Horizontal, overviewPage);
    auto *metaPanel = new QWidget(overviewTables);
    auto *metaLayout = new QVBoxLayout(metaPanel);
    metaLayout->setContentsMargins(0, 0, 0, 0);
    metaLayout->setSpacing(4);
    metaLayout->addWidget(new QLabel(tr("Metadata"), metaPanel));
    metaLayout->addWidget(m_metaTable, 1);

    auto *typesPanel = new QWidget(overviewTables);
    auto *typesLayout = new QVBoxLayout(typesPanel);
    typesLayout->setContentsMargins(0, 0, 0, 0);
    typesLayout->setSpacing(4);
    typesLayout->addWidget(new QLabel(tr("Types"), typesPanel));
    typesLayout->addWidget(m_typesTable, 1);

    overviewTables->addWidget(metaPanel);
    overviewTables->addWidget(typesPanel);
    overviewTables->setChildrenCollapsible(false);
    overviewTables->setStretchFactor(0, 11);
    overviewTables->setStretchFactor(1, 9);
    overviewTables->setSizes({704, 576});
    overviewLayout->addWidget(overviewTables, 1);

    auto *topObjectsPage = new QWidget(this);
    auto *topObjectsLayout = new QVBoxLayout(topObjectsPage);
    auto *topObjectsToolbar = new QHBoxLayout();
    topObjectsToolbar->addWidget(new QLabel(tr("Type:"), topObjectsPage));
    topObjectsToolbar->addWidget(m_topType);
    topObjectsToolbar->addSpacing(12);
    topObjectsToolbar->addWidget(new QLabel(tr("Count:"), topObjectsPage));
    topObjectsToolbar->addWidget(m_topCount);
    topObjectsToolbar->addSpacing(12);
    topObjectsToolbar->addWidget(new QLabel(tr("Sort:"), topObjectsPage));
    topObjectsToolbar->addWidget(m_topSort);
    topObjectsToolbar->addStretch(1);
    topObjectsLayout->addLayout(topObjectsToolbar);
    topObjectsLayout->addWidget(m_topObjectsTable);

    m_addrPage = new QWidget(this);
    auto *addrLayout = new QVBoxLayout(m_addrPage);
    auto *addrToolbar = new QHBoxLayout();
    auto *addrButton = new QPushButton(tr("Open"), m_addrPage);
    m_addrInput->setPlaceholderText(QStringLiteral("0x..."));
    addrToolbar->addWidget(m_addrBack);
    addrToolbar->addWidget(m_addrInput, 1);
    addrToolbar->addWidget(addrButton);
    addrLayout->addLayout(addrToolbar);
    addrLayout->addWidget(m_addrSummary);
    auto *addrTables = new QSplitter(Qt::Horizontal, m_addrPage);
    addrTables->addWidget(tablePanel(tr("Samples"), m_samplesTable, addrTables));
    addrTables->addWidget(tablePanel(tr("References"), m_outgoingTable, addrTables));
    addrTables->setChildrenCollapsible(false);
    addrTables->setSizes({460, 820});
    addrLayout->addWidget(addrTables, 1);

    auto *refsPage = new QWidget(this);
    auto *refsLayout = new QVBoxLayout(refsPage);
    auto *refsToolbar = new QHBoxLayout();
    auto *refsButton = new QPushButton(tr("Open"), refsPage);
    auto *refsCopy = new QPushButton(tr("Copy Address"), refsPage);
    auto *refsOpenAddr = new QPushButton(tr("Addr Search"), refsPage);
    m_refsBack->setIcon(style()->standardIcon(QStyle::SP_ArrowBack));
    m_refsForward->setIcon(style()->standardIcon(QStyle::SP_ArrowForward));
    m_refsBack->setToolTip(tr("Previous reference focus"));
    m_refsForward->setToolTip(tr("Next reference focus"));
    m_refsBack->setFixedWidth(34);
    m_refsForward->setFixedWidth(34);
    m_refsBack->setEnabled(false);
    m_refsForward->setEnabled(false);
    m_refsInput->setPlaceholderText(QStringLiteral("0x..."));
    m_refsType->addItem(tr("All Containers"), QStringLiteral("containers"));
    m_refsType->addItem(tr("All Objects"), QStringLiteral("all"));
    m_refsType->addItem(tr("Tables"), QStringLiteral("tables"));
    m_refsType->addItem(tr("Dicts"), QStringLiteral("dicts"));
    m_refsType->addItem(tr("Lists"), QStringLiteral("lists"));
    m_refsType->addItem(tr("Class / Instance"), QStringLiteral("objects"));
    m_refsType->addItem(tr("Functions"), QStringLiteral("functions"));
    m_refsSort->addItem(tr("Memory"), QStringLiteral("memory"));
    m_refsSort->addItem(tr("Reference Count"), QStringLiteral("references"));
    m_refsSort->addItem(tr("Type"), QStringLiteral("type"));
    m_refsSort->addItem(tr("Address"), QStringLiteral("address"));
    m_refsLimit->setRange(1, 10000);
    m_refsLimit->setValue(30);
    m_refsBreadcrumb->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_refsDetails->setReadOnly(true);
    m_refsDetails->setMinimumWidth(280);
    m_refsDetails->setMaximumWidth(420);
    refsToolbar->addWidget(m_refsBack);
    refsToolbar->addWidget(m_refsForward);
    refsToolbar->addWidget(m_refsInput, 1);
    refsToolbar->addWidget(new QLabel(tr("Type:"), refsPage));
    refsToolbar->addWidget(m_refsType);
    refsToolbar->addWidget(new QLabel(tr("Sort:"), refsPage));
    refsToolbar->addWidget(m_refsSort);
    refsToolbar->addWidget(new QLabel(tr("Count:"), refsPage));
    refsToolbar->addWidget(m_refsLimit);
    refsToolbar->addWidget(refsButton);
    refsToolbar->addWidget(refsCopy);
    refsToolbar->addWidget(refsOpenAddr);
    refsLayout->addLayout(refsToolbar);
    refsLayout->addWidget(m_refsBreadcrumb);
    auto *refsContent = new QSplitter(Qt::Horizontal, refsPage);
    refsContent->addWidget(m_refsView);
    auto *refsDetailsPanel = new QWidget(refsContent);
    auto *refsDetailsLayout = new QVBoxLayout(refsDetailsPanel);
    refsDetailsLayout->setContentsMargins(6, 0, 0, 0);
    refsDetailsLayout->addWidget(new QLabel(tr("Reference Details"), refsDetailsPanel));
    refsDetailsLayout->addWidget(m_refsDetails, 1);
    refsContent->addWidget(refsDetailsPanel);
    refsContent->setChildrenCollapsible(false);
    refsContent->setStretchFactor(0, 1);
    refsContent->setStretchFactor(1, 0);
    refsContent->setSizes({980, 320});
    refsLayout->addWidget(refsContent, 1);
    m_refsView->setRenderHint(QPainter::Antialiasing, true);
    m_refsView->setRenderHint(QPainter::TextAntialiasing, true);
    m_refsView->setDragMode(QGraphicsView::ScrollHandDrag);
    m_refsView->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_refsView->setResizeAnchor(QGraphicsView::AnchorUnderMouse);
    m_refsView->setMouseTracking(true);
    m_refsView->viewport()->setMouseTracking(true);
    m_refsView->viewport()->installEventFilter(this);

    m_tabs->addTab(overviewPage, tr("Overview"));
    m_tabs->addTab(topObjectsPage, tr("Top Containers"));
    m_tabs->addTab(m_addrPage, tr("Addr Search"));
    m_tabs->addTab(refsPage, tr("Refs Search"));
    m_tabs->addTab(m_flame, tr("Flame"));

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->addWidget(top);
    layout->addWidget(m_tabs, 1);
    layout->addWidget(new QLabel(tr("Progress Log"), central));
    layout->addWidget(m_log, 0);
    setCentralWidget(central);

    m_metaTable->setModel(m_metaModel);
    m_typesTable->setModel(m_typesModel);
    m_topObjectsTable->setModel(m_topObjectsModel);
    for (QTableView *view : {m_metaTable, m_typesTable, m_topObjectsTable}) {
        view->horizontalHeader()->setStretchLastSection(false);
        view->horizontalHeader()->setMinimumSectionSize(64);
        view->setSelectionBehavior(QAbstractItemView::SelectRows);
        view->setEditTriggers(QAbstractItemView::NoEditTriggers);
        view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    }

    connect(m_start, &QPushButton::clicked, this, &MainWindow::startAnalysis);
    connect(m_openTsv, &QPushButton::clicked, this, &MainWindow::openTsv);
    connect(m_stop, &QPushButton::clicked, this, &MainWindow::stopTask);
    connect(m_addrBack, &QPushButton::clicked, this, &MainWindow::goBackAddress);
    connect(addrButton, &QPushButton::clicked, this, &MainWindow::searchAddress);
    connect(m_addrInput, &QLineEdit::returnPressed, this, &MainWindow::searchAddress);
    connect(refsButton, &QPushButton::clicked, this, &MainWindow::traceRefs);
    connect(m_refsInput, &QLineEdit::returnPressed, this, &MainWindow::traceRefs);
    connect(m_refsBack, &QPushButton::clicked, this, &MainWindow::goBackRefs);
    connect(m_refsForward, &QPushButton::clicked, this, &MainWindow::goForwardRefs);
    connect(refsCopy, &QPushButton::clicked, this, [this]() {
        if (!m_currentRefsAddr.isEmpty()) {
            QApplication::clipboard()->setText(m_currentRefsAddr);
            log(QStringLiteral("copied address: %1").arg(m_currentRefsAddr));
        }
    });
    connect(refsOpenAddr, &QPushButton::clicked, this, [this]() {
        if (m_currentRefsAddr.isEmpty()) {
            return;
        }
        m_tabs->setCurrentWidget(m_addrPage);
        navigateAddress(m_currentRefsAddr, true);
    });
    auto refreshRefs = [this]() {
        if (!m_currentRefsAddr.isEmpty()) {
            renderRefsGraph(m_currentRefsAddr);
        }
    };
    connect(m_refsType, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [refreshRefs](int) { refreshRefs(); });
    connect(m_refsSort, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [refreshRefs](int) { refreshRefs(); });
    connect(m_refsLimit, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [refreshRefs](int) { refreshRefs(); });
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    connect(m_flame, &FlameView::log, this, &MainWindow::log);
    connect(m_topType, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { populateTopContainers(); });
    connect(m_topCount, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { populateTopContainers(); });
    connect(m_topSort, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { populateTopContainers(); });
    auto openTableAddress = [this](QTableWidget *table, int row, int column) {
        QTableWidgetItem *item = table->item(row, column);
        if (!item) {
            return;
        }
        const QString addr = item->data(AddressRole).toString();
        if (!addr.isEmpty()) {
            navigateAddress(addr, true);
        }
    };
    connect(m_samplesTable, &QTableWidget::cellClicked, this,
            [openTableAddress, this](int row, int column) {
                openTableAddress(m_samplesTable, row, column);
            });
    connect(m_outgoingTable, &QTableWidget::cellClicked, this,
            [openTableAddress, this](int row, int column) {
                openTableAddress(m_outgoingTable, row, column);
            });
    connect(m_topObjectsTable, &QTableView::clicked, this, [this](const QModelIndex &index) {
        if (index.column() != 0) {
            return;
        }
        const QModelIndex addrIndex = m_topObjectsModel->index(index.row(), 0);
        const QString addr = normalizeAddr(addrIndex.data().toString());
        QApplication::clipboard()->setText(addr);
        m_addrInput->setText(addr);
        m_tabs->setCurrentWidget(m_addrPage);
        searchAddress();
        log(QStringLiteral("copied address: %1").arg(addr));
    });
}

MainWindow::~MainWindow()
{
    stopTask();
    if (m_workerThread) {
        m_workerThread->quit();
        m_workerThread->wait(3000);
    }
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_refsView && watched == m_refsView->viewport()) {
        if (event->type() == QEvent::Wheel) {
            auto *wheel = static_cast<QWheelEvent *>(event);
            if (wheel->modifiers().testFlag(Qt::ControlModifier)) {
                const double factor = wheel->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
                m_refsView->scale(factor, factor);
                event->accept();
                return true;
            }
        }

        auto clearHighlight = [this]() {
            if (m_refsHighlight) {
                m_refsScene->removeItem(m_refsHighlight);
                delete m_refsHighlight;
                m_refsHighlight = nullptr;
            }
        };

        if (event->type() == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            const QPoint viewPos =
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                mouse->position().toPoint();
#else
                mouse->pos();
#endif
            QGraphicsItem *item = m_refsScene->itemAt(m_refsView->mapToScene(viewPos), m_refsView->transform());
            if (item && item->data(4).isValid()) {
                const QString fullInfo = item->data(4).toString();
                clearHighlight();
                if (item->data(1).isValid()) {
                    const QPainterPath path = item->data(1).value<QPainterPath>();
                    m_refsHighlight =
                        m_refsScene->addPath(path, QPen(QColor("#2f6fed"), 2.6));
                    m_refsHighlight->setZValue(1.0);
                }
                if (m_refsDetails && !fullInfo.isEmpty()) {
                    m_refsDetails->setPlainText(fullInfo);
                }
            } else {
                clearHighlight();
                if (m_refsDetails) {
                    m_refsDetails->setPlainText(m_refsCenterInfo);
                }
            }
            return QMainWindow::eventFilter(watched, event);
        }

        if (event->type() == QEvent::Leave) {
            clearHighlight();
            if (m_refsDetails) {
                m_refsDetails->setPlainText(m_refsCenterInfo);
            }
            return QMainWindow::eventFilter(watched, event);
        }

        if (event->type() == QEvent::MouseButtonPress) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton) {
                const QPoint viewPos =
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                    mouse->position().toPoint();
#else
                    mouse->pos();
#endif
                QGraphicsItem *item = m_refsScene->itemAt(m_refsView->mapToScene(viewPos), m_refsView->transform());
                if (item && item->data(0).isValid()) {
                    const QString addr = normalizeAddr(item->data(0).toString());
                    animateRefsTo(addr, item->sceneBoundingRect().center());
                    event->accept();
                    return true;
                }
            } else if (mouse->button() == Qt::RightButton) {
                const QPoint viewPos =
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                    mouse->position().toPoint();
#else
                    mouse->pos();
#endif
                QGraphicsItem *item =
                    m_refsScene->itemAt(m_refsView->mapToScene(viewPos), m_refsView->transform());
                if (item && item->data(0).isValid()) {
                    const QString addr = normalizeAddr(item->data(0).toString());
                    QMenu menu(this);
                    QAction *focusAction = menu.addAction(tr("Set as Focus"));
                    QAction *addrAction = menu.addAction(tr("Open in Addr Search"));
                    QAction *copyAction = menu.addAction(tr("Copy Address"));
                    QAction *selected =
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                        menu.exec(mouse->globalPosition().toPoint());
#else
                        menu.exec(mouse->globalPos());
#endif
                    if (selected == focusAction) {
                        animateRefsTo(addr, item->sceneBoundingRect().center());
                    } else if (selected == addrAction) {
                        m_tabs->setCurrentWidget(m_addrPage);
                        navigateAddress(addr, true);
                    } else if (selected == copyAction) {
                        QApplication::clipboard()->setText(addr);
                        log(QStringLiteral("copied address: %1").arg(addr));
                    }
                    event->accept();
                    return true;
                }
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::chooseBinary()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Choose Linux binary"));
    if (!path.isEmpty()) {
        m_binary->setText(path);
    }
}

void MainWindow::chooseCore()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Choose core file"));
    if (!path.isEmpty()) {
        m_core->setText(path);
    }
}

void MainWindow::chooseOutDir()
{
    const QString path = QFileDialog::getExistingDirectory(this, tr("Choose output directory"), m_outDir->text());
    if (!path.isEmpty()) {
        m_outDir->setText(path);
    }
}

QString MainWindow::findDumpScript() const
{
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + QStringLiteral("/gdb/raw_dump.py"),
        QDir::current().filePath(QStringLiteral("gdb/raw_dump.py")),
        QDir::current().filePath(QStringLiteral("raw_view/gdb/raw_dump.py"))
    };
    for (const QString &path : candidates) {
        if (QFileInfo::exists(path)) {
            return QFileInfo(path).absoluteFilePath();
        }
    }
    return {};
}

QString MainWindow::makeOutputPath(const QString &suffix) const
{
    const QString outDir = m_outDir->text().trimmed().isEmpty() ? defaultOutDir() : m_outDir->text().trimmed();
    QDir().mkpath(outDir);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss"));
    return QDir(outDir).filePath(QStringLiteral("raw_core_%1.%2").arg(stamp, suffix));
}

void MainWindow::startAnalysis()
{
    if (m_binary->text().trimmed().isEmpty() || m_core->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, tr("Missing input"), tr("Drop or choose both binary and core."));
        return;
    }
    const QString script = findDumpScript();
    if (script.isEmpty()) {
        QMessageBox::critical(this, tr("Missing dumper"), tr("Cannot find gdb/raw_dump.py."));
        return;
    }

    AnalysisRequest request;
    request.binaryPath = m_binary->text().trimmed();
    request.corePath = m_core->text().trimmed();
    request.luaState = m_luaState->text().trimmed().isEmpty() ? QStringLiteral("auto") : m_luaState->text().trimmed();
    request.outputDir = m_outDir->text().trimmed().isEmpty() ? defaultOutDir() : m_outDir->text().trimmed();
    request.scriptPath = script;
    request.tsvPath = makeOutputPath(QStringLiteral("tsv"));
    request.dbPath = request.tsvPath + QStringLiteral(".sqlite");
    request.maxObjects = m_maxObjects->value();
    request.sampleLimit = 16;
    request.edgeLimit = m_edgeLimit->value();
    request.minSampleBytes = m_minScanBytes->value();
    request.runGdb = true;
    startWorker(request);
}

void MainWindow::openTsv()
{
    const QString tsv = QFileDialog::getOpenFileName(this, tr("Open TSV"), m_outDir->text(), tr("TSV files (*.tsv);;All files (*)"));
    if (tsv.isEmpty()) {
        return;
    }
    AnalysisRequest request;
    request.tsvPath = tsv;
    request.dbPath = tsv + QStringLiteral(".sqlite");
    request.runGdb = false;
    startWorker(request);
}

void MainWindow::startWorker(const AnalysisRequest &request)
{
    if (m_workerThread) {
        QMessageBox::information(this, tr("Busy"), tr("A task is already running."));
        return;
    }

    m_taskStartedMs = QDateTime::currentMSecsSinceEpoch();
    m_taskRunsGdb = request.runGdb;
    m_flame->setDatabasePath(QString());
    m_metaModel->clear();
    m_typesModel->clear();
    m_topObjectsModel->clear();
    m_store.close();
    m_currentTsv.clear();
    m_currentAddr.clear();
    m_addrHistory.clear();
    m_addrBack->setEnabled(false);
    m_currentRefsAddr.clear();
    m_refsBackHistory.clear();
    m_refsForwardHistory.clear();
    m_refsCenterInfo.clear();
    updateRefsNavigation();
    m_overview->clear();
    m_addrSummary->clear();
    m_refsScene->clear();
    m_refsHighlight = nullptr;
    m_refsDetails->clear();

    setBusy(true);
    m_log->clear();
    log(QStringLiteral("TSV: %1").arg(request.tsvPath));
    log(QStringLiteral("SQLite: %1").arg(request.dbPath));

    m_workerThread = new QThread(this);
    m_worker = new AnalysisWorker(request);
    m_worker->moveToThread(m_workerThread);
    connect(m_workerThread, &QThread::started, m_worker, &AnalysisWorker::run);
    connect(m_worker, &AnalysisWorker::log, this, &MainWindow::log);
    connect(m_worker, &AnalysisWorker::finished, this, &MainWindow::taskFinished);
    connect(m_worker, &AnalysisWorker::finished, m_workerThread, &QThread::quit);
    connect(m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_workerThread, &QThread::finished, m_workerThread, &QObject::deleteLater);
    connect(m_workerThread, &QThread::finished, this, [this]() {
        m_worker = nullptr;
        m_workerThread = nullptr;
    });
    m_workerThread->start();
}

void MainWindow::stopTask()
{
    if (m_worker) {
        m_worker->cancel();
        m_stop->setEnabled(false);
        log(QStringLiteral("cancel requested"));
    }
}

void MainWindow::taskFinished(bool ok, const QString &tsvPath, const QString &dbPath, const QString &error)
{
    setBusy(false);
    const QString finalStage = m_taskRunsGdb
        ? QStringLiteral("[3/3]")
        : QStringLiteral("[2/2]");
    if (!ok) {
        log(QStringLiteral("%1 failed: %2").arg(finalStage, error));
        if (error == QStringLiteral("cancelled")) {
            return;
        }
        QMessageBox::critical(this, tr("Analysis failed"), error);
        return;
    }
    log(QStringLiteral("%1 Opening SQLite cache and loading views...").arg(finalStage));
    QString openError;
    if (!m_store.open(dbPath, &openError)) {
        QMessageBox::critical(this, tr("SQLite open failed"), openError);
        return;
    }
    m_currentTsv = tsvPath;
    m_flame->setDatabasePath(dbPath);
    refreshAll();
    const qint64 totalElapsed =
        QDateTime::currentMSecsSinceEpoch() - m_taskStartedMs;
    log(QStringLiteral("%1 Analysis ready | total elapsed=%2")
            .arg(finalStage, elapsedText(totalElapsed)));
}

void MainWindow::setBusy(bool busy)
{
    m_start->setEnabled(!busy);
    m_openTsv->setEnabled(!busy);
    m_stop->setEnabled(busy);
}

void MainWindow::log(const QString &message)
{
    if (message.isEmpty()) {
        return;
    }
    m_log->appendPlainText(QStringLiteral("[%1] %2")
                               .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), message));
}

void MainWindow::setQuery(QSqlQueryModel *model, const QString &sql)
{
    model->setQuery(sql, m_store.database());
    if (model->lastError().isValid()) {
        log(QStringLiteral("SQL error: %1").arg(model->lastError().text()));
    }
}

void MainWindow::populateTopContainers()
{
    m_topObjectsModel->clear();
    m_topObjectsModel->setHorizontalHeaderLabels({
        tr("Address"),
        tr("Memory"),
        tr("Entries/Capacity"),
        tr("Load"),
        tr("References"),
        tr("Business Hint"),
    });
    auto *topHeader = m_topObjectsTable->horizontalHeader();
    for (int column = 0; column < 5; ++column) {
        topHeader->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    }
    topHeader->setSectionResizeMode(5, QHeaderView::Stretch);
    m_topObjectsTable->setWordWrap(false);
    m_topObjectsTable->setTextElideMode(Qt::ElideRight);
    if (!m_store.isOpen()) {
        return;
    }

    const QSqlDatabase db = m_store.database();
    auto extraNumber = [](const QString &extra, const QString &name) -> quint64 {
        const QRegularExpression expression(
            QStringLiteral("(?:^|\\s)%1=(\\d+)").arg(QRegularExpression::escape(name)));
        const QRegularExpressionMatch match = expression.match(extra);
        return match.hasMatch() ? match.captured(1).toULongLong() : 0;
    };

    const QString containerTypes =
        QStringLiteral("('table','dict','list','listproxy','dictproxy','class','instance')");
    auto referenceCount = [&](const QString &addr, bool incoming) -> quint64 {
        QSqlQuery query(db);
        const QString sql = incoming
            ? QStringLiteral("SELECT COUNT(DISTINCT e.from_addr) "
                             "FROM edges e JOIN objects o ON o.addr=e.from_addr "
                             "WHERE e.to_addr=? AND o.type IN %1").arg(containerTypes)
            : QStringLiteral("SELECT COUNT(DISTINCT e.to_addr) "
                             "FROM edges e JOIN objects o ON o.addr=e.to_addr "
                             "WHERE e.from_addr=? AND o.type IN %1").arg(containerTypes);
        query.prepare(sql);
        query.addBindValue(addr);
        return query.exec() && query.next() ? query.value(0).toULongLong() : 0;
    };

    auto incomingLabels = [&](const QString &addr) {
        QStringList labels;
        QSqlQuery query(db);
        query.prepare(QStringLiteral(
            "SELECT DISTINCT label FROM edges WHERE to_addr=? ORDER BY label"));
        query.addBindValue(addr);
        if (query.exec()) {
            while (query.next()) {
                labels.push_back(edgeText(query.value(0).toString()));
            }
        }
        return labels;
    };

    struct SampleHint {
        QString key;
        QString value;
        QString keyType;
        QString keyAddr;
        QString valueType;
        QString valueAddr;
    };
    auto sampleHints = [&](const QString &addr) {
        QVector<SampleHint> rows;
        QSqlQuery query(db);
        query.prepare(QStringLiteral(
            "SELECT \"key\",value,key_type,key_addr,value_type,value_addr "
            "FROM samples WHERE obj_addr=? ORDER BY rowid"));
        query.addBindValue(addr);
        if (query.exec()) {
            while (query.next()) {
                rows.push_back({
                    query.value(0).toString(),
                    query.value(1).toString(),
                    query.value(2).toString(),
                    query.value(3).toString(),
                    query.value(4).toString(),
                    query.value(5).toString(),
                });
            }
        }

        QVector<int> selected;
        QSet<int> selectedSet;
        QSet<QString> signatures;
        for (int i = 0; i < rows.size() && selected.size() < 8; ++i) {
            const QString signature = rows[i].keyType + QStringLiteral("->") + rows[i].valueType;
            if (!signatures.contains(signature)) {
                signatures.insert(signature);
                selected.push_back(i);
                selectedSet.insert(i);
            }
        }
        for (int i = 0; i < 8 && selected.size() < 8 && !rows.isEmpty(); ++i) {
            const int index = rows.size() == 1 ? 0 : (rows.size() - 1) * i / 7;
            if (!selectedSet.contains(index)) {
                selected.push_back(index);
                selectedSet.insert(index);
            }
        }
        for (int i = 0; i < rows.size() && selected.size() < 8; ++i) {
            if (!selectedSet.contains(i)) {
                selected.push_back(i);
                selectedSet.insert(i);
            }
        }

        QStringList result;
        for (int index : selected) {
            const SampleHint &row = rows[index];
            const QString key = clipped(
                sampleValueText(row.key, row.keyType, row.keyAddr), 72);
            const QString value = clipped(
                sampleValueText(row.value, row.valueType, row.valueAddr), 72);
            result.push_back(QStringLiteral("%1 -> %2").arg(key, value));
        }
        return result;
    };

    auto valueTypeDistribution = [&](const QString &addr) {
        QVector<QPair<QString, quint64>> values;
        quint64 total = 0;
        QSqlQuery query(db);
        query.prepare(QStringLiteral(
            "SELECT type,count FROM value_types WHERE obj_addr=? ORDER BY count DESC,type"));
        query.addBindValue(addr);
        if (query.exec()) {
            while (query.next()) {
                const quint64 count = query.value(1).toULongLong();
                values.push_back(qMakePair(query.value(0).toString(), count));
                total += count;
            }
        }

        QStringList result;
        for (const auto &value : values) {
            const double percent = total
                ? static_cast<double>(value.second) * 100.0 / static_cast<double>(total)
                : 0.0;
            result.push_back(QStringLiteral("%1: %2 (%3%)")
                                 .arg(value.first)
                                 .arg(value.second)
                                 .arg(percent, 0, 'f', 2));
        }
        return result;
    };

    struct BackStep {
        QString addr;
        QStringList path;
        int depth = 0;
    };
    auto rootPath = [&](const QString &targetAddr) {
        QVector<BackStep> queue;
        QSet<QString> visited;
        queue.push_back({targetAddr, {}, 0});
        visited.insert(targetAddr);
        int head = 0;

        QSqlQuery rootQuery(db);
        rootQuery.prepare(QStringLiteral(
            "SELECT label FROM roots WHERE to_addr=? ORDER BY label LIMIT 1"));
        QSqlQuery incomingQuery(db);
        incomingQuery.prepare(QStringLiteral(
            "SELECT e.from_addr,e.label,COALESCE(o.bytes,0) "
            "FROM edges e LEFT JOIN objects o ON o.addr=e.from_addr "
            "WHERE e.to_addr=? "
            "ORDER BY CASE WHEN e.label LIKE 'key:%' THEN 1 ELSE 0 END,"
            "COALESCE(o.bytes,0) DESC"));

        while (head < queue.size() && visited.size() <= 20000) {
            const BackStep current = queue[head++];
            rootQuery.bindValue(0, current.addr);
            if (rootQuery.exec() && rootQuery.next()) {
                QStringList path;
                path.push_back(QStringLiteral("ROOT:%1").arg(rootQuery.value(0).toString()));
                path += current.path;
                return path.join(QStringLiteral(" -> "));
            }
            if (current.depth >= 32) {
                continue;
            }

            incomingQuery.bindValue(0, current.addr);
            if (!incomingQuery.exec()) {
                continue;
            }
            while (incomingQuery.next()) {
                const QString from = normalizeAddr(incomingQuery.value(0).toString());
                if (visited.contains(from)) {
                    continue;
                }
                visited.insert(from);
                QStringList path = current.path;
                path.prepend(edgeText(incomingQuery.value(1).toString()));
                queue.push_back({from, path, current.depth + 1});
            }
        }
        return QStringLiteral("ORPHAN / no root path found");
    };

    struct TopContainer {
        QString addr;
        QString type;
        QString extra;
        quint64 bytes = 0;
        quint64 entries = 0;
        quint64 capacity = 0;
        quint64 incoming = 0;
        quint64 outgoing = 0;
        bool hasEntries = false;
        bool hasCapacity = false;
    };
    auto fillMetrics = [&](TopContainer &row) {
        if (row.type == QLatin1String("dict") ||
            row.type == QLatin1String("dictproxy")) {
            row.entries = extraNumber(row.extra, QStringLiteral("size"));
            row.capacity = extraNumber(row.extra, QStringLiteral("capacity"));
            row.hasEntries = true;
            row.hasCapacity = row.capacity != 0;
        } else if (row.type == QLatin1String("list") ||
                   row.type == QLatin1String("listproxy")) {
            row.entries = extraNumber(row.extra, QStringLiteral("size"));
            row.capacity = extraNumber(row.extra, QStringLiteral("allocated"));
            row.hasEntries = true;
            row.hasCapacity = row.capacity != 0;
        }
    };
    auto rowFromQuery = [&](const QSqlQuery &query) {
        TopContainer row;
        row.addr = normalizeAddr(query.value(0).toString());
        row.type = query.value(1).toString();
        row.bytes = query.value(2).toULongLong();
        row.extra = query.value(3).toString();
        fillMetrics(row);
        return row;
    };

    const QString selectedType = m_topType->currentData().toString();
    const QString sortMode = m_topSort->currentData().toString();
    const int count = m_topCount->value();
    const QString whereClause = selectedType.isEmpty()
        ? QStringLiteral("o.type IN %1").arg(containerTypes)
        : QStringLiteral("o.type=?");
    QVector<TopContainer> rows;
    QSqlQuery topQuery(db);

    if (sortMode == QLatin1String("incoming") ||
        sortMode == QLatin1String("outgoing")) {
        const bool incomingSort = sortMode == QLatin1String("incoming");
        const QString edgeJoin = incomingSort
            ? QStringLiteral("e.to_addr=o.addr")
            : QStringLiteral("e.from_addr=o.addr");
        const QString objectJoin = incomingSort
            ? QStringLiteral("r.addr=e.from_addr")
            : QStringLiteral("r.addr=e.to_addr");
        topQuery.prepare(QStringLiteral(
            "SELECT o.addr,o.type,o.bytes,o.extra,COUNT(DISTINCT r.addr) AS ref_count "
            "FROM objects o "
            "LEFT JOIN edges e ON %1 "
            "LEFT JOIN objects r ON %2 AND r.type IN %3 "
            "WHERE %4 "
            "GROUP BY o.addr,o.type,o.bytes,o.extra "
            "ORDER BY ref_count DESC,o.bytes DESC,o.addr "
            "LIMIT ?")
                             .arg(edgeJoin, objectJoin, containerTypes, whereClause));
        if (!selectedType.isEmpty()) {
            topQuery.addBindValue(selectedType);
        }
        topQuery.addBindValue(count);
    } else if (sortMode == QLatin1String("memory")) {
        topQuery.prepare(QStringLiteral(
            "SELECT o.addr,o.type,o.bytes,o.extra FROM objects o "
            "WHERE %1 ORDER BY o.bytes DESC,o.addr LIMIT ?")
                             .arg(whereClause));
        if (!selectedType.isEmpty()) {
            topQuery.addBindValue(selectedType);
        }
        topQuery.addBindValue(count);
    } else {
        topQuery.prepare(QStringLiteral(
            "SELECT o.addr,o.type,o.bytes,o.extra FROM objects o WHERE %1")
                             .arg(whereClause));
        if (!selectedType.isEmpty()) {
            topQuery.addBindValue(selectedType);
        }
    }

    if (!topQuery.exec()) {
        log(QStringLiteral("top container query failed: %1").arg(topQuery.lastError().text()));
        return;
    }
    while (topQuery.next()) {
        rows.push_back(rowFromQuery(topQuery));
    }

    if (sortMode == QLatin1String("entries") ||
        sortMode == QLatin1String("load")) {
        const bool loadSort = sortMode == QLatin1String("load");
        std::stable_sort(rows.begin(), rows.end(), [&](const TopContainer &left,
                                                       const TopContainer &right) {
            const double leftValue = loadSort
                ? (left.hasCapacity
                       ? static_cast<double>(left.entries) /
                             static_cast<double>(left.capacity)
                       : -1.0)
                : (left.hasEntries ? static_cast<double>(left.entries) : -1.0);
            const double rightValue = loadSort
                ? (right.hasCapacity
                       ? static_cast<double>(right.entries) /
                             static_cast<double>(right.capacity)
                       : -1.0)
                : (right.hasEntries ? static_cast<double>(right.entries) : -1.0);
            if (leftValue != rightValue) {
                return leftValue > rightValue;
            }
            if (left.bytes != right.bytes) {
                return left.bytes > right.bytes;
            }
            return left.addr < right.addr;
        });
        if (rows.size() > count) {
            rows.resize(count);
        }
    }

    for (TopContainer &row : rows) {
        row.incoming = referenceCount(row.addr, true);
        row.outgoing = referenceCount(row.addr, false);
        const double load = row.hasCapacity
            ? static_cast<double>(row.entries) * 100.0 /
                  static_cast<double>(row.capacity)
            : 0.0;

        const QStringList incomingNames = incomingLabels(row.addr);
        const QStringList samples = sampleHints(row.addr);
        const QStringList valueTypes = valueTypeDistribution(row.addr);
        QStringList business;
        business.push_back(QStringLiteral("Type: %1").arg(row.type));
        business.push_back(QString());
        business.push_back(QStringLiteral("Incoming:"));
        business += incomingNames.isEmpty()
            ? QStringList {QStringLiteral("(none)")}
            : incomingNames;
        business.push_back(QString());
        business.push_back(QStringLiteral("Key / Value samples:"));
        business += samples.isEmpty()
            ? QStringList {QStringLiteral("(none)")}
            : samples;
        if (!valueTypes.isEmpty() ||
            row.type == QLatin1String("dict") ||
            row.type == QLatin1String("dictproxy")) {
            business.push_back(QString());
            business.push_back(QStringLiteral("Value types:"));
            business += valueTypes.isEmpty()
                ? QStringList {QStringLiteral("(unavailable: legacy TSV or container not scanned)")}
                : valueTypes;
        }
        business.push_back(QString());
        business.push_back(QStringLiteral("Root path: %1").arg(rootPath(row.addr)));
        const QString businessText = business.join(QLatin1Char('\n'));

        auto *addressItem = new QStandardItem(row.addr);
        QFont addressFont = addressItem->font();
        addressFont.setUnderline(true);
        addressItem->setFont(addressFont);
        addressItem->setForeground(m_topObjectsTable->palette().color(QPalette::Link));
        addressItem->setToolTip(
            tr("%1. Click to copy this address and open Addr Search.").arg(row.type));
        addressItem->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);

        auto *memoryItem = new QStandardItem(bytesText(row.bytes));
        QString entriesText = QStringLiteral("n/a");
        if (row.hasEntries) {
            entriesText = row.hasCapacity
                ? QStringLiteral("%1 / %2").arg(row.entries).arg(row.capacity)
                : QString::number(row.entries);
        }
        auto *entriesItem = new QStandardItem(entriesText);
        auto *loadItem = new QStandardItem(
            row.hasCapacity ? QStringLiteral("%1%").arg(load, 0, 'f', 2)
                            : QStringLiteral("n/a"));
        auto *referencesItem = new QStandardItem(
            QStringLiteral("in:%1 / out:%2").arg(row.incoming).arg(row.outgoing));
        auto *businessItem = new QStandardItem(businessText);
        businessItem->setToolTip(businessText);

        for (QStandardItem *item :
             {memoryItem, entriesItem, loadItem, referencesItem}) {
            item->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);
        }
        businessItem->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);
        m_topObjectsModel->appendRow({
            addressItem,
            memoryItem,
            entriesItem,
            loadItem,
            referencesItem,
            businessItem,
        });
    }
    m_topObjectsTable->resizeRowsToContents();
}

void MainWindow::refreshAll()
{
    if (!m_store.isOpen()) {
        return;
    }
    const QSqlDatabase db = m_store.database();
    const quint64 objects = scalar(db, QStringLiteral("SELECT COUNT(*) FROM objects")).toULongLong();
    const quint64 edges = scalar(db, QStringLiteral("SELECT COUNT(*) FROM edges")).toULongLong();
    const quint64 roots = scalar(db, QStringLiteral("SELECT COUNT(*) FROM roots")).toULongLong();
    const quint64 bytes = scalar(db, QStringLiteral("SELECT COALESCE(SUM(bytes),0) FROM objects")).toULongLong();
    m_overview->setText(QStringLiteral("TSV: %1\nObjects: %2\nEdges: %3\nRoots: %4\nEstimated bytes: %5 (%6)")
                            .arg(m_currentTsv)
                            .arg(objects)
                            .arg(edges)
                            .arg(roots)
                            .arg(bytesText(bytes))
                            .arg(bytes));
    setQuery(m_metaModel, QStringLiteral(
        "SELECT CASE key "
        "WHEN 'edge_limit_per_table' THEN 'edge_limit' "
        "WHEN 'container_sample_min_bytes' THEN 'min_sample_bytes' "
        "ELSE key END AS key,value FROM meta"));
    setQuery(m_typesModel, QStringLiteral("SELECT type,count,bytes FROM types ORDER BY bytes DESC"));
    populateTopContainers();

    m_metaTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_metaTable->horizontalHeader()->resizeSection(0, 260);
    m_metaTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);

    m_typesTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_typesTable->horizontalHeader()->resizeSection(0, 180);
    m_typesTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_typesTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);

}

QString MainWindow::objectSummary(const QString &addr) const
{
    QSqlQuery query(m_store.database());
    query.prepare(QStringLiteral("SELECT addr,type,bytes,extra FROM objects WHERE addr=?"));
    query.addBindValue(normalizeAddr(addr));
    if (!query.exec() || !query.next()) {
        return QStringLiteral("Address not found: %1").arg(addr);
    }
    const quint64 bytes = query.value(2).toULongLong();
    QString extra = query.value(3).toString();
    extra.remove(QRegularExpression(QStringLiteral("(?:^|\\s)tt=\\d+(?=\\s|$)")));
    extra.remove(QRegularExpression(QStringLiteral("(?:^|\\s)node_size=\\d+(?=\\s|$)")));
    extra = extra.simplified();

    QString summary = QStringLiteral("%1@%2  bytes=%3 (%4)")
                          .arg(query.value(1).toString(),
                               query.value(0).toString(),
                               bytesText(bytes),
                               QString::number(bytes));
    if (!extra.isEmpty()) {
        summary += QStringLiteral("  ") + extra;
    }

    QStringList incomingNames;
    QSet<QString> seenNames;
    QSqlQuery incomingQuery(m_store.database());
    incomingQuery.prepare(QStringLiteral(
        "SELECT e.label,MAX(COALESCE(o.bytes,0)) AS source_bytes "
        "FROM edges e LEFT JOIN objects o ON o.addr=e.from_addr "
        "WHERE e.to_addr=? GROUP BY e.label "
        "ORDER BY source_bytes DESC,e.label"));
    incomingQuery.addBindValue(normalizeAddr(addr));
    if (incomingQuery.exec()) {
        static const QRegularExpression plainPrefix(
            QStringLiteral("^\\[(?:string|value)\\]:\\s*"));
        static const QRegularExpression keyStringPrefix(
            QStringLiteral("^key\\s+\\[string\\]:\\s*"));
        while (incomingQuery.next() && incomingNames.size() < 3) {
            QString name = edgeText(incomingQuery.value(0).toString());
            name.replace(keyStringPrefix, QStringLiteral("key "));
            name.remove(plainPrefix);
            name = name.trimmed();
            if (!name.isEmpty() && !seenNames.contains(name)) {
                seenNames.insert(name);
                incomingNames.push_back(name);
            }
        }
    }

    summary += QLatin1Char('\n') + tr("Incoming:");
    if (incomingNames.isEmpty()) {
        summary += QStringLiteral(" (none)");
    } else {
        for (const QString &name : incomingNames) {
            summary += QStringLiteral(" \u3010%1\u3011").arg(name);
        }
    }
    return summary;
}

void MainWindow::populateAddressTables(const QString &addr)
{
    const QString normalized = normalizeAddr(addr);
    setupTable(m_samplesTable, {tr("Key"), tr("Value")});
    setupTable(m_outgoingTable, {tr("Source"), tr("Edge"), tr("Target")});

    QSqlQuery query(m_store.database());
    query.prepare(QStringLiteral("SELECT \"key\",value,key_type,key_addr,value_type,value_addr FROM samples WHERE obj_addr=? LIMIT 500"));
    query.addBindValue(normalized);
    if (query.exec()) {
        while (query.next()) {
            const QString rawKey = query.value(0).toString();
            const QString rawValue = query.value(1).toString();
            const QString keyAddr = query.value(3).toString();
            const QString valueAddr = query.value(5).toString();
            const QString keyText = sampleValueText(rawKey, query.value(2).toString(), query.value(3).toString());
            const QString valueText = sampleValueText(rawValue, query.value(4).toString(), query.value(5).toString());
            addRow(m_samplesTable, {keyText, valueText});
            const int row = m_samplesTable->rowCount() - 1;
            if (row >= 0) {
                if (auto *item = m_samplesTable->item(row, 0)) {
                    item->setToolTip(rawKey);
                }
                if (auto *item = m_samplesTable->item(row, 1)) {
                    item->setToolTip(rawValue);
                }
                setAddressLink(m_samplesTable, row, 0, keyAddr);
                setAddressLink(m_samplesTable, row, 1, valueAddr);
            }
        }
    } else {
        log(QStringLiteral("samples query failed: %1").arg(query.lastError().text()));
    }
    if (m_samplesTable->rowCount() == 0) {
        addRow(m_samplesTable, {tr("No samples for this object."), QString()});
    }

    query.prepare(QStringLiteral("SELECT e.label,e.to_addr,o.type,o.bytes,o.extra "
                                 "FROM edges e LEFT JOIN objects o ON o.addr=e.to_addr "
                                 "WHERE e.from_addr=? AND COALESCE(o.type,'') <> 'string' "
                                 "LIMIT 500"));
    query.addBindValue(normalized);
    if (query.exec()) {
        while (query.next()) {
            const QString rawEdge = query.value(0).toString();
            const QString targetAddr = query.value(1).toString();
            const QString target = relationObjectText(targetAddr,
                                                       query.value(2).toString(),
                                                       query.value(3).toULongLong(),
                                                       query.value(4).toString());
            addRow(m_outgoingTable, {QString(), edgeText(rawEdge), target});
            const int row = m_outgoingTable->rowCount() - 1;
            if (row >= 0) {
                if (auto *item = m_outgoingTable->item(row, 1)) {
                    item->setToolTip(rawEdge);
                }
                if (auto *item = m_outgoingTable->item(row, 2)) {
                    item->setToolTip(target);
                }
                setAddressLink(m_outgoingTable, row, 2, targetAddr);
            }
        }
    } else {
        log(QStringLiteral("outgoing query failed: %1").arg(query.lastError().text()));
    }
    query.prepare(QStringLiteral("SELECT label FROM roots WHERE to_addr=?"));
    query.addBindValue(normalized);
    if (query.exec()) {
        while (query.next()) {
            addRow(m_outgoingTable, {QStringLiteral("ROOT"), query.value(0).toString(), QString()});
        }
    } else {
        log(QStringLiteral("root query failed: %1").arg(query.lastError().text()));
    }
    query.prepare(QStringLiteral("SELECT e.label,e.from_addr,o.type,o.bytes,o.extra "
                                 "FROM edges e LEFT JOIN objects o ON o.addr=e.from_addr "
                                 "WHERE e.to_addr=?"));
    query.addBindValue(normalized);
    if (query.exec()) {
        while (query.next()) {
            const QString sourceAddr = query.value(1).toString();
            const QString source = relationObjectText(sourceAddr,
                                                       query.value(2).toString(),
                                                       query.value(3).toULongLong(),
                                                       query.value(4).toString());
            const QString rawEdge = query.value(0).toString();
            addRow(m_outgoingTable, {source, edgeText(rawEdge), QString()});
            const int row = m_outgoingTable->rowCount() - 1;
            if (row >= 0) {
                if (auto *item = m_outgoingTable->item(row, 0)) {
                    item->setToolTip(source);
                }
                if (auto *item = m_outgoingTable->item(row, 1)) {
                    item->setToolTip(rawEdge);
                }
                setAddressLink(m_outgoingTable, row, 0, sourceAddr);
            }
        }
    } else {
        log(QStringLiteral("incoming query failed: %1").arg(query.lastError().text()));
    }
    if (m_outgoingTable->rowCount() == 0) {
        addRow(m_outgoingTable, {tr("No incoming/outgoing references."), QString(), QString()});
    }
    setAddressTableColumns(m_samplesTable, {260, 360}, 1);
    setAddressTableColumns(m_outgoingTable, {360, 240, 420}, 2);
}

void MainWindow::searchAddress()
{
    if (!m_store.isOpen()) {
        log(QStringLiteral("no SQLite cache loaded"));
        return;
    }
    const QString addr = normalizeAddr(m_addrInput->text());
    if (addr == QStringLiteral("0x0")) {
        m_addrSummary->setText(tr("Enter an address such as 0x1234."));
        return;
    }
    navigateAddress(addr, true);
}

void MainWindow::navigateAddress(const QString &addr, bool recordHistory)
{
    if (!m_store.isOpen()) {
        log(QStringLiteral("no SQLite cache loaded"));
        return;
    }
    const QString normalized = normalizeAddr(addr);
    if (normalized == QLatin1String("0x0")) {
        return;
    }

    QSqlQuery query(m_store.database());
    query.prepare(QStringLiteral("SELECT 1 FROM objects WHERE addr=? LIMIT 1"));
    query.addBindValue(normalized);
    if (!query.exec() || !query.next()) {
        m_addrSummary->setText(tr("Address not found: %1").arg(normalized));
        return;
    }

    if (recordHistory && !m_currentAddr.isEmpty() &&
        m_currentAddr != normalized) {
        if (m_addrHistory.isEmpty() ||
            m_addrHistory.constLast() != m_currentAddr) {
            m_addrHistory.push_back(m_currentAddr);
        }
    }

    m_currentAddr = normalized;
    m_addrInput->setText(normalized);
    m_addrSummary->setText(objectSummary(normalized));
    populateAddressTables(normalized);
    m_addrBack->setEnabled(!m_addrHistory.isEmpty());
}

void MainWindow::goBackAddress()
{
    while (!m_addrHistory.isEmpty()) {
        const QString previous = m_addrHistory.takeLast();
        if (previous != m_currentAddr) {
            navigateAddress(previous, false);
            break;
        }
    }
    m_addrBack->setEnabled(!m_addrHistory.isEmpty());
}

void MainWindow::traceRefs()
{
    if (!m_store.isOpen()) {
        log(QStringLiteral("no SQLite cache loaded"));
        return;
    }
    navigateRefsAddress(m_refsInput->text(), true);
}

void MainWindow::navigateRefsAddress(const QString &addr, bool recordHistory)
{
    if (!m_store.isOpen()) {
        return;
    }
    const QString normalized = normalizeAddr(addr);
    if (normalized == QStringLiteral("0x0")) {
        m_refsScene->clear();
        m_refsHighlight = nullptr;
        m_refsScene->addText(tr("Enter an address such as 0x1234."), refsFont(9, false));
        m_refsDetails->clear();
        return;
    }

    QSqlQuery query(m_store.database());
    query.prepare(QStringLiteral("SELECT 1 FROM objects WHERE addr=? LIMIT 1"));
    query.addBindValue(normalized);
    if (!query.exec() || !query.next()) {
        m_refsScene->clear();
        m_refsScene->addText(tr("Address not found: %1").arg(normalized), refsFont(9, false));
        m_refsDetails->clear();
        return;
    }

    if (recordHistory && !m_currentRefsAddr.isEmpty() &&
        m_currentRefsAddr != normalized) {
        if (m_refsBackHistory.isEmpty() ||
            m_refsBackHistory.constLast() != m_currentRefsAddr) {
            m_refsBackHistory.push_back(m_currentRefsAddr);
        }
        m_refsForwardHistory.clear();
    }

    m_currentRefsAddr = normalized;
    m_refsInput->setText(normalized);
    updateRefsNavigation();
    renderRefsGraph(normalized);
}

void MainWindow::goBackRefs()
{
    if (m_refsBackHistory.isEmpty()) {
        return;
    }
    const QString previous = m_refsBackHistory.takeLast();
    if (!m_currentRefsAddr.isEmpty()) {
        m_refsForwardHistory.push_back(m_currentRefsAddr);
    }
    m_currentRefsAddr = previous;
    m_refsInput->setText(previous);
    updateRefsNavigation();
    renderRefsGraph(previous);
}

void MainWindow::goForwardRefs()
{
    if (m_refsForwardHistory.isEmpty()) {
        return;
    }
    const QString next = m_refsForwardHistory.takeLast();
    if (!m_currentRefsAddr.isEmpty()) {
        m_refsBackHistory.push_back(m_currentRefsAddr);
    }
    m_currentRefsAddr = next;
    m_refsInput->setText(next);
    updateRefsNavigation();
    renderRefsGraph(next);
}

void MainWindow::updateRefsNavigation()
{
    m_refsBack->setEnabled(!m_refsBackHistory.isEmpty());
    m_refsForward->setEnabled(!m_refsForwardHistory.isEmpty());
    QStringList trail;
    const int start = qMax(0, m_refsBackHistory.size() - 3);
    for (int i = start; i < m_refsBackHistory.size(); ++i) {
        trail.push_back(compactAddress(m_refsBackHistory.at(i)));
    }
    if (!m_currentRefsAddr.isEmpty()) {
        trail.push_back(compactAddress(m_currentRefsAddr));
    }
    m_refsBreadcrumb->setText(trail.isEmpty()
        ? tr("No reference focus")
        : trail.join(QStringLiteral("  >  ")));
}

void MainWindow::renderRefsGraph(const QString &addr)
{
    m_refsScene->clear();
    m_refsHighlight = nullptr;
    const QString normalized = normalizeAddr(addr);
    QSqlDatabase db = m_store.database();

    RefVisualNode center;
    center.addr = normalized;
    QSqlQuery centerQuery(db);
    centerQuery.prepare(QStringLiteral("SELECT type,bytes,extra FROM objects WHERE addr=?"));
    centerQuery.addBindValue(normalized);
    if (!centerQuery.exec()) {
        log(QStringLiteral("refs center query failed: %1").arg(centerQuery.lastError().text()));
        return;
    }
    if (!centerQuery.next()) {
        m_refsScene->addText(tr("Address not found: %1").arg(normalized), refsFont(9, false));
        return;
    }
    center.type = centerQuery.value(0).toString();
    center.bytes = centerQuery.value(1).toULongLong();
    center.extra = centerQuery.value(2).toString();
    center.direction = QStringLiteral("focus");
    QSqlQuery sampleQuery(db);
    sampleQuery.prepare(QStringLiteral(
        "SELECT \"key\",value,key_type,key_addr,value_type,value_addr "
        "FROM samples WHERE obj_addr=? LIMIT 1"));
    sampleQuery.addBindValue(normalized);
    if (sampleQuery.exec() && sampleQuery.next()) {
        const QString key = sampleValueText(
            sampleQuery.value(0).toString(),
            sampleQuery.value(2).toString(),
            sampleQuery.value(3).toString());
        const QString value = sampleValueText(
            sampleQuery.value(1).toString(),
            sampleQuery.value(4).toString(),
            sampleQuery.value(5).toString());
        center.contentLine = QStringLiteral("sample %1  ->  %2").arg(key, value);
    }
    m_refsCenterInfo = fullNodeInfo(center);
    m_refsDetails->setPlainText(m_refsCenterInfo);

    const int limit = qMax(1, m_refsLimit->value());
    const QString filter = refsTypePredicate(m_refsType->currentData().toString());
    const QString sortMode = m_refsSort->currentData().toString();
    QVector<RefVisualNode> incoming;
    QSqlQuery rootQuery(db);
    rootQuery.prepare(QStringLiteral("SELECT label FROM roots WHERE to_addr=? ORDER BY label"));
    rootQuery.addBindValue(normalized);
    if (rootQuery.exec()) {
        while (rootQuery.next()) {
            RefVisualNode root;
            root.isRoot = true;
            root.direction = QStringLiteral("incoming root");
            root.edgeLabel = rootQuery.value(0).toString();
            incoming.push_back(root);
        }
    } else {
        log(QStringLiteral("refs root query failed: %1").arg(rootQuery.lastError().text()));
    }
    const int incomingRootCount = incoming.size();

    const QString incomingSql =
        QStringLiteral("SELECT e.from_addr,COALESCE(o.type,'unknown'),COALESCE(o.bytes,0),COALESCE(o.extra,''),"
                       "GROUP_CONCAT(e.label, ', '),COUNT(*) "
                       "FROM edges e LEFT JOIN objects o ON o.addr=e.from_addr "
                       "WHERE e.to_addr=?%1 GROUP BY e.from_addr%2 LIMIT ?")
            .arg(filter, refsOrderBy(sortMode, QStringLiteral("e.from_addr")));
    QVector<RefVisualNode> incomingObjects =
        loadGroupedRefs(db, incomingSql, normalized, limit, [this](const QString &message) { log(message); },
                        QStringLiteral("incoming refs"));
    const quint64 incomingGroups = groupedRefCount(
        db,
        QStringLiteral(
            "SELECT COUNT(DISTINCT e.from_addr) "
            "FROM edges e LEFT JOIN objects o ON o.addr=e.from_addr "
            "WHERE e.to_addr=?%1").arg(filter),
        normalized);
    for (RefVisualNode &node : incomingObjects) {
        node.direction = QStringLiteral("incoming");
        node.contentLine = compactRelationSummary(node);
    }
    const int incomingOmitted = qMax<qlonglong>(0, static_cast<qlonglong>(incomingGroups) - incomingObjects.size());
    incoming += incomingObjects;
    if (incomingOmitted > 0) {
        RefVisualNode omitted;
        omitted.isOmitted = true;
        omitted.direction = QStringLiteral("incoming");
        omitted.omittedCount = incomingOmitted;
        incoming.push_back(omitted);
    }

    const QString outgoingSql =
        QStringLiteral("SELECT e.to_addr,COALESCE(o.type,'unknown'),COALESCE(o.bytes,0),COALESCE(o.extra,''),"
                       "GROUP_CONCAT(e.label, ', '),COUNT(*) "
                       "FROM edges e LEFT JOIN objects o ON o.addr=e.to_addr "
                       "WHERE e.from_addr=?%1 GROUP BY e.to_addr%2 LIMIT ?")
            .arg(filter, refsOrderBy(sortMode, QStringLiteral("e.to_addr")));
    QVector<RefVisualNode> outgoing =
        loadGroupedRefs(db, outgoingSql, normalized, limit, [this](const QString &message) { log(message); },
                        QStringLiteral("outgoing refs"));
    const quint64 outgoingGroups = groupedRefCount(
        db,
        QStringLiteral(
            "SELECT COUNT(DISTINCT e.to_addr) "
            "FROM edges e LEFT JOIN objects o ON o.addr=e.to_addr "
            "WHERE e.from_addr=?%1").arg(filter),
        normalized);
    for (RefVisualNode &node : outgoing) {
        node.direction = QStringLiteral("outgoing");
        node.contentLine = compactRelationSummary(node);
    }
    const int outgoingOmitted = qMax<qlonglong>(0, static_cast<qlonglong>(outgoingGroups) - outgoing.size());
    if (outgoingOmitted > 0) {
        RefVisualNode omitted;
        omitted.isOmitted = true;
        omitted.direction = QStringLiteral("outgoing");
        omitted.omittedCount = outgoingOmitted;
        outgoing.push_back(omitted);
    }

    quint64 maxNodeBytes = center.bytes;
    auto updateMaxBytes = [&](const QVector<RefVisualNode> &nodes) {
        for (const RefVisualNode &node : nodes) {
            if (!node.isRoot && !node.isOmitted) {
                maxNodeBytes = qMax(maxNodeBytes, node.bytes);
            }
        }
    };
    updateMaxBytes(incoming);
    updateMaxBytes(outgoing);

    const int maxRows = qMax(1, qMax(incoming.size(), outgoing.size()));
    const double rowStep = RefsNodeHeight + 16.0;
    const double startY = 104.0;
    const double leftX = 190.0;
    const double centerX = 780.0;
    const double rightX = 1370.0;
    const double centerY = qMax(190.0, startY + (maxRows - 1) * rowStep / 2.0);
    const QPointF centerPoint(centerX, centerY);
    const QColor centerColor = byteHeatColor(center.bytes, maxNodeBytes);
    const QRectF centerRect = addRefsNode(m_refsScene, centerPoint, center, centerColor, readableTextColor(centerColor));

    const QFont headingFont = refsFont(10, true);
    const QFont emptyFont = refsFont(9, false);

    auto addHeading = [&](const QString &title,
                          const QString &summary,
                          double x,
                          const QColor &color) {
        const QString label = QStringLiteral("%1\n%2").arg(title, summary);
        auto *text = m_refsScene->addText(label, headingFont);
        text->setDefaultTextColor(color);
        text->setTextWidth(RefsNodeWidth);
        text->setPos(x - RefsNodeWidth / 2.0, 24.0);
    };

    auto drawEmpty = [&](const QString &text, double x) {
        auto *item = m_refsScene->addText(text, emptyFont);
        item->setDefaultTextColor(QColor("#667085"));
        item->setTextWidth(RefsNodeWidth);
        item->setPos(x - RefsNodeWidth / 2.0, startY - 12.0);
    };

    QColor connectorColor(QStringLiteral("#a9b7c8"));
    connectorColor.setAlpha(165);
    auto drawSide = [&](const QVector<RefVisualNode> &nodes, bool isIncoming, double x) {
        if (nodes.isEmpty()) {
            drawEmpty(isIncoming ? tr("No incoming references.") : tr("No outgoing references."), x);
            return;
        }
        const bool directConnection = nodes.size() == 1;
        const double busX = isIncoming
            ? (x + RefsNodeWidth / 2.0 + centerRect.left()) / 2.0
            : (centerRect.right() + x - RefsNodeWidth / 2.0) / 2.0;
        if (!directConnection) {
            const double lastY = startY + (nodes.size() - 1) * rowStep;
            addRefsLine(m_refsScene,
                        QPointF(busX, qMin(startY, centerRect.center().y())),
                        QPointF(busX, qMax(lastY, centerRect.center().y())),
                        connectorColor);
            if (isIncoming) {
                addArrow(m_refsScene,
                         QPointF(busX, centerRect.center().y()),
                         QPointF(centerRect.left(), centerRect.center().y()),
                         connectorColor);
            } else {
                addArrow(m_refsScene,
                         QPointF(centerRect.right(), centerRect.center().y()),
                         QPointF(busX, centerRect.center().y()),
                         connectorColor);
            }
        }
        for (int i = 0; i < nodes.size(); ++i) {
            const double y = directConnection
                ? centerRect.center().y()
                : startY + i * rowStep;
            const RefVisualNode &node = nodes.at(i);
            const QColor color = node.isOmitted
                ? QColor("#d6dbe2")
                : (node.isRoot ? QColor("#cbb8e6") : byteHeatColor(node.bytes, maxNodeBytes));
            const QPointF cardPoint(x, y);
            const double cardWidth = node.isOmitted ? 240.0 : RefsNodeWidth;
            const QPointF from = isIncoming
                ? QPointF(cardPoint.x() + cardWidth / 2.0, y)
                : QPointF(centerRect.right(), centerRect.center().y());
            const QPointF to = isIncoming
                ? QPointF(centerRect.left(), centerRect.center().y())
                : QPointF(cardPoint.x() - cardWidth / 2.0, y);
            QPainterPath highlightPath;
            highlightPath.moveTo(from);
            if (!directConnection) {
                highlightPath.lineTo(QPointF(busX, from.y()));
                highlightPath.lineTo(QPointF(busX, to.y()));
            }
            highlightPath.lineTo(to);
            addRefsNode(
                m_refsScene,
                cardPoint,
                node,
                color,
                readableTextColor(color),
                highlightPath);
            if (directConnection) {
                addArrow(m_refsScene, from, to, connectorColor);
            } else if (isIncoming) {
                addArrow(m_refsScene, from, QPointF(busX, y), connectorColor);
            } else {
                addArrow(m_refsScene, QPointF(busX, y), to, connectorColor);
            }
        }
    };

    addHeading(
        tr("Incoming"),
        tr("shown %1 / %2 objects  |  roots %3")
            .arg(incomingObjects.size())
            .arg(incomingGroups)
            .arg(incomingRootCount),
        leftX,
        QColor("#5f3c13"));
    addHeading(
        tr("Focus Object"),
        tr("one-hop references"),
        centerX,
        QColor("#1f2937"));
    addHeading(
        tr("Outgoing"),
        tr("shown %1 / %2 objects")
            .arg(outgoingGroups - outgoingOmitted)
            .arg(outgoingGroups),
        rightX,
        QColor("#174760"));
    drawSide(incoming, true, leftX);
    drawSide(outgoing, false, rightX);

    const QRectF bounds = m_refsScene->itemsBoundingRect().adjusted(-40.0, -28.0, 40.0, 28.0);
    m_refsScene->setSceneRect(bounds);
    m_refsView->resetTransform();
    const double availableWidth = qMax(1, m_refsView->viewport()->width() - 24);
    if (bounds.width() > availableWidth) {
        m_refsView->scale(availableWidth / bounds.width(),
                          availableWidth / bounds.width());
    }
    m_refsView->centerOn(centerPoint);
}

void MainWindow::animateRefsTo(const QString &addr, const QPointF &scenePoint)
{
    if (addr.isEmpty() || !m_refsView) {
        return;
    }
    if (m_refsAnimation) {
        m_refsAnimation->stop();
        m_refsAnimation->deleteLater();
        m_refsAnimation = nullptr;
    }

    const QPointF current = m_refsView->mapToScene(m_refsView->viewport()->rect().center());
    const QPointF delta = scenePoint - current;
    auto *horizontal = m_refsView->horizontalScrollBar();
    auto *vertical = m_refsView->verticalScrollBar();
    const int targetH = qBound(horizontal->minimum(), horizontal->value() + static_cast<int>(delta.x()), horizontal->maximum());
    const int targetV = qBound(vertical->minimum(), vertical->value() + static_cast<int>(delta.y()), vertical->maximum());

    auto *group = new QParallelAnimationGroup(this);
    auto *hAnim = new QPropertyAnimation(horizontal, "value", group);
    hAnim->setDuration(260);
    hAnim->setStartValue(horizontal->value());
    hAnim->setEndValue(targetH);
    auto *vAnim = new QPropertyAnimation(vertical, "value", group);
    vAnim->setDuration(260);
    vAnim->setStartValue(vertical->value());
    vAnim->setEndValue(targetV);
    group->addAnimation(hAnim);
    group->addAnimation(vAnim);
    connect(group, &QParallelAnimationGroup::finished, this, [this, group, addr]() {
        if (m_refsAnimation == group) {
            m_refsAnimation = nullptr;
        }
        m_refsInput->setText(addr);
        traceRefs();
    });
    m_refsAnimation = group;
    group->start(QAbstractAnimation::DeleteWhenStopped);
}

void MainWindow::onTabChanged(int index)
{
    if (m_tabs->widget(index) == m_flame) {
        m_flame->ensureLoaded();
    }
}
