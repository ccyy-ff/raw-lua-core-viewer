#pragma once

#include "analysis_worker.h"
#include "tsv_store.h"

#include <QMainWindow>
#include <QPointF>
#include <QStringList>

class DropLineEdit;
class FlameView;
class QEvent;
class QComboBox;
class QGraphicsPathItem;
class QGraphicsScene;
class QGraphicsView;
class QLabel;
class QLineEdit;
class QParallelAnimationGroup;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QSqlQueryModel;
class QStandardItemModel;
class QTableView;
class QTableWidget;
class QTabWidget;
class QThread;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void chooseBinary();
    void chooseCore();
    void chooseOutDir();
    void startAnalysis();
    void openTsv();
    void stopTask();
    void taskFinished(bool ok, const QString &tsvPath, const QString &dbPath, const QString &error);
    void log(const QString &message);
    void refreshAll();
    void searchAddress();
    void traceRefs();
    void onTabChanged(int index);

private:
    QString findDumpScript() const;
    QString makeOutputPath(const QString &suffix) const;
    void startWorker(const AnalysisRequest &request);
    void setBusy(bool busy);
    void setQuery(QSqlQueryModel *model, const QString &sql);
    void populateTopContainers();
    void populateAddressTables(const QString &addr);
    void navigateAddress(const QString &addr, bool recordHistory);
    void goBackAddress();
    QString objectSummary(const QString &addr) const;
    void renderRefsGraph(const QString &addr);
    void navigateRefsAddress(const QString &addr, bool recordHistory);
    void goBackRefs();
    void goForwardRefs();
    void updateRefsNavigation();
    void animateRefsTo(const QString &addr, const QPointF &scenePoint);

    DropLineEdit *m_binary = nullptr;
    DropLineEdit *m_core = nullptr;
    QLineEdit *m_luaState = nullptr;
    DropLineEdit *m_outDir = nullptr;
    QSpinBox *m_minScanBytes = nullptr;
    QSpinBox *m_edgeLimit = nullptr;
    QSpinBox *m_maxObjects = nullptr;
    QPushButton *m_start = nullptr;
    QPushButton *m_openTsv = nullptr;
    QPushButton *m_stop = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QTabWidget *m_tabs = nullptr;

    QLabel *m_overview = nullptr;
    QTableView *m_metaTable = nullptr;
    QTableView *m_typesTable = nullptr;
    QComboBox *m_topType = nullptr;
    QSpinBox *m_topCount = nullptr;
    QComboBox *m_topSort = nullptr;
    QTableView *m_topObjectsTable = nullptr;
    QPushButton *m_addrBack = nullptr;
    QLineEdit *m_addrInput = nullptr;
    QLabel *m_addrSummary = nullptr;
    QTableWidget *m_samplesTable = nullptr;
    QTableWidget *m_outgoingTable = nullptr;
    QWidget *m_addrPage = nullptr;
    QPushButton *m_refsBack = nullptr;
    QPushButton *m_refsForward = nullptr;
    QLineEdit *m_refsInput = nullptr;
    QComboBox *m_refsType = nullptr;
    QComboBox *m_refsSort = nullptr;
    QSpinBox *m_refsLimit = nullptr;
    QLabel *m_refsBreadcrumb = nullptr;
    QPlainTextEdit *m_refsDetails = nullptr;
    QGraphicsScene *m_refsScene = nullptr;
    QGraphicsView *m_refsView = nullptr;
    QGraphicsPathItem *m_refsHighlight = nullptr;
    QParallelAnimationGroup *m_refsAnimation = nullptr;
    FlameView *m_flame = nullptr;

    QSqlQueryModel *m_metaModel = nullptr;
    QSqlQueryModel *m_typesModel = nullptr;
    QStandardItemModel *m_topObjectsModel = nullptr;

    TsvStore m_store;
    QThread *m_workerThread = nullptr;
    AnalysisWorker *m_worker = nullptr;
    QString m_currentTsv;
    QString m_currentAddr;
    QStringList m_addrHistory;
    QString m_currentRefsAddr;
    QStringList m_refsBackHistory;
    QStringList m_refsForwardHistory;
    QString m_refsCenterInfo;
    qint64 m_taskStartedMs = 0;
    bool m_taskRunsGdb = true;
};
