// Plain Player for Linux: plays a video or a song. One menu, one optional list, one row of controls.
// The same player as ../player.cpp, with its window made with Qt. The playing itself is libmpv.
// License: GPL, see ../LICENSE.txt.
#include <QtWidgets>
#include <QtOpenGLWidgets/QOpenGLWidget>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOpenGLFunctions>
#include <QtDBus/QtDBus>
#include <algorithm>
#include <clocale>
#include <cmath>
#include <functional>
#include <thread>
#include <unistd.h>
#include <csignal>
#include <mpv/client.h>
#include <mpv/render_gl.h>

static const char *VERSION = "1.4";
static const QColor BLUE(0, 103, 192), RED(208, 0, 0), INK(40, 40, 40);
static const int LIST_WIDTH = 280, BAR_HEIGHT = 66;
enum { GOT_COVER = 1000, GOT_WIDTH, GOT_HEIGHT, SEE_TIME, SEE_LENGTH, SEE_PAUSE };
enum { LOOP_OFF, LOOP_LIST, LOOP_ONE };
enum { B_SHUFFLE, B_PREV, B_BACK, B_PLAY, B_FORWARD, B_NEXT, B_LOOP, B_COUNT };

// ---------------------------------------------------------------- text and files

static QString nameOf(const QString &p) { return p.mid(p.lastIndexOf('/') + 1); }
static bool isFile(const QString &p) { return QFileInfo(p).isFile(); }
static QString fullPath(const QString &p) { return QDir::cleanPath(QFileInfo(p).absoluteFilePath()); }
static QStringList once(QStringList p) { p.removeDuplicates(); return p; }

static QString clockText(double t) {
    int n = (int)std::max(0.0, t);
    QString s = QString("%1:%2").arg(n / 60 % 60, n >= 3600 ? 2 : 1, 10, QChar('0')).arg(n % 60, 2, 10, QChar('0'));
    return n >= 3600 ? QString("%1:%2").arg(n / 3600).arg(s) : s;
}

// ---------------------------------------------------------------- the saved list
// One path per line in ~/.local/share/plain-player/list.txt. Only references, never the files.

static QString dataFile(const char *name) {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/plain-player";
    QDir().mkpath(dir);
    return dir + "/" + name;
}
static QDateTime listTime() { return QFileInfo(dataFile("list.txt")).lastModified(); }
static bool readFile(const QString &file, QByteArray &s) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    s = f.readAll();
    return f.error() == QFile::NoError;
}
// Written beside the old file first, so that a failure never leaves half a list.
static bool writeFile(const QString &file, const QByteArray &s) {
    QSaveFile f(file);
    return f.open(QIODevice::WriteOnly) && f.write(s) == s.size() && f.commit();
}
static QByteArray listText(const QStringList &paths) {
    QByteArray s;
    for (auto &p : paths) s += p.toUtf8() + "\n";
    return s;
}
static QStringList textList(const QString &s) {
    QStringList out;
    for (QString line : s.split('\n')) {
        while (line.endsWith('\r')) line.chop(1);
        if (!line.isEmpty()) out << line;
    }
    return out;
}
static QString decode(QByteArray s) {
    if (s.startsWith("\xFF\xFE")) return QString::fromUtf16((const char16_t *)(s.constData() + 2), (s.size() - 2) / 2);
    if (s.startsWith("\xEF\xBB\xBF")) s.remove(0, 3);
    QStringDecoder d(QStringDecoder::Utf8);
    QString t = d(s);
    return d.hasError() ? QString::fromLatin1(s) : t;
}
// False if the list is there but can't be read, so it is never saved over.
static bool readList(QStringList &out) {
    QByteArray s;
    if (!readFile(dataFile("list.txt"), s)) return !QFileInfo::exists(dataFile("list.txt"));
    out = textList(decode(s));
    return true;
}
// What shuffle has played in this round, kept beside the list so that a long list survives closing.
static QSet<QString> readPlayed() {
    QByteArray s;
    readFile(dataFile("played.txt"), s);
    QStringList p = textList(decode(s));
    return QSet<QString>(p.begin(), p.end());
}

// ---------------------------------------------------------------- playlists, as text or JSON

static QByteArray listJson(const QStringList &paths) {
    return QJsonDocument(QJsonObject{ { "files", QJsonArray::fromStringList(paths) } }).toJson();
}
// Takes {"files": [...]}, a bare [...], and entries like {"path": "..."}.
static void jsonPaths(const QJsonValue &v, bool wanted, QStringList &out) {
    if (v.isString()) { if (wanted) out << v.toString(); }
    else if (v.isArray()) for (auto x : v.toArray()) jsonPaths(x, true, out);
    else if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (auto i = o.begin(); i != o.end(); ++i) jsonPaths(i.value(), i.key() == "path" || i.key() == "file", out);
    }
}
static bool isJsonName(const QString &file) { return file.endsWith(".json", Qt::CaseInsensitive); }

static bool readPlaylist(const QString &file, QStringList &out) {
    QByteArray s;
    if (!readFile(file, s)) return false;
    QString w = decode(s);
    if (w.contains(QChar(0))) return false;                // not text at all
    out.clear();
    QJsonDocument j = QJsonDocument::fromJson(w.toUtf8());
    if (!j.isNull()) jsonPaths(j.isArray() ? QJsonValue(j.array()) : QJsonValue(j.object()), false, out);
    else if (isJsonName(file)) return false;
    else out = textList(w);
    QDir dir = QFileInfo(file).absoluteDir();
    static const QRegularExpression edges("^[ \\t\"]+|[ \\t\"]+$"), windows("^([A-Za-z]:|\\\\\\\\)");
    for (auto &p : out) {
        p.remove(edges);
        // A bare name is looked for beside the playlist. A path from Windows is kept as it is, and shows as missing.
        if (!p.isEmpty() && !p.contains(windows)) p = QDir::cleanPath(dir.absoluteFilePath(p));
    }
    out.removeAll(QString());
    out = once(out);
    return true;
}

// ---------------------------------------------------------------- the picture

// mpv draws into this. It may never be waited for here, so every call to it elsewhere is an async one.
class Video : public QOpenGLWidget {
public:
    mpv_handle *mpv = 0;
    mpv_render_context *render = 0;
    bool failed = false, noCard = false;
    std::function<void()> moved, pressed, doubled;
    std::function<bool()> mayDrag;
    QTimer cursor;

    explicit Video(QWidget *parent) : QOpenGLWidget(parent) {
        setMouseTracking(true);
        cursor.setSingleShot(true);
        connect(this, &QOpenGLWidget::frameSwapped, this, [this] { if (render) mpv_render_context_report_swap(render); });
    }
    void stop() {
        if (!render) return;
        makeCurrent();
        mpv_render_context_set_update_callback(render, 0, 0);
        mpv_render_context_free(render);
        render = 0;
        doneCurrent();
    }

protected:
    static void *address(void *, const char *name) { return (void *)QOpenGLContext::currentContext()->getProcAddress(name); }
    static void changed(void *self) {
        Video *v = (Video *)self;
        QMetaObject::invokeMethod(v, [v] { v->fresh(); }, Qt::QueuedConnection);
    }
    void fresh() {
        if (render && (mpv_render_context_update(render) & MPV_RENDER_UPDATE_FRAME)) update();
    }
    void initializeGL() override {
        if (render) return;
        mpv_opengl_init_params gl = { address, 0 };
        mpv_render_param p[] = { { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL },
                                 { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl }, { MPV_RENDER_PARAM_INVALID, 0 }, { MPV_RENDER_PARAM_INVALID, 0 } };
        if (auto *x = qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            p[2] = { MPV_RENDER_PARAM_X11_DISPLAY, x->display() };      // for decoding on the graphics card
        failed = mpv_render_context_create(&render, mpv, p) < 0;
        if (failed) { render = 0; return; }
        mpv_render_context_set_update_callback(render, changed, this);
        const char *card = (const char *)context()->functions()->glGetString(GL_RENDERER);
        noCard = card && (strstr(card, "llvmpipe") || strstr(card, "softpipe"));
    }
    void paintGL() override {
        qreal k = devicePixelRatioF();
        if (!render) return;
        mpv_opengl_fbo fbo = { (int)defaultFramebufferObject(), (int)std::lround(width() * k), (int)std::lround(height() * k), 0 };
        int flip = 1, wait = 0;
        mpv_render_param p[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo }, { MPV_RENDER_PARAM_FLIP_Y, &flip },
                                 { MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &wait }, { MPV_RENDER_PARAM_INVALID, 0 } };
        mpv_render_context_render(render, p);
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        held = true;
        down = e->globalPosition().toPoint();
        pressed();
    }
    void mouseReleaseEvent(QMouseEvent *) override { held = false; }
    void mouseDoubleClickEvent(QMouseEvent *e) override { held = false; if (e->button() == Qt::LeftButton) doubled(); }
    void mouseMoveEvent(QMouseEvent *e) override {
        QPoint p = e->globalPosition().toPoint();
        if (p != last) { last = p; moved(); }
        if (held && mayDrag() && (p - down).manhattanLength() > 6) {
            held = false;
            window()->windowHandle()->startSystemMove();
        }
    }

private:
    bool held = false;
    QPoint down, last;
};

// ---------------------------------------------------------------- the controls

struct State {                       // what the controls show
    double time = 0, length = 0;     // seconds
    bool on = false, steps = false, last = false, shuffle = false;
    int paused = 0, loop = LOOP_OFF;
};

class Bar : public QWidget {
public:
    State &s;
    bool drag = false;               // the slider is held
    std::function<void(int)> press;
    std::function<void()> dragBegan;
    std::function<void(double)> dragTo;
    std::function<void()> dragEnded;

    Bar(State &state, QWidget *parent) : QWidget(parent), s(state) { setMouseTracking(true); setFocusPolicy(Qt::NoFocus); }
    int sliderX(double t) const {
        return line().left() + (s.length > 0 ? (int)(line().width() * std::clamp(t / s.length, 0.0, 1.0)) : 0);
    }

protected:
    QRect line() const { int side = width() > 420 ? 66 : 56; return QRect(side, 6, std::max(1, width() - 2 * side), 20); }
    QRect button(int i) const { return QRect((width() - 38 * B_COUNT) / 2 + 38 * i, 28, 38, 34); }
    int over(QPoint p) const { for (int i = 0; i < B_COUNT; i++) if (button(i).contains(p)) return i; return -1; }
    bool dead(int i) const {
        return ((i == B_NEXT || i == B_PREV) && !s.steps) || ((i == B_BACK || i == B_FORWARD) && !s.on) ||
               (i == B_PLAY && !s.on && !s.last && !s.steps);
    }
    void icon(QPainter &g, int b, const QRect &r, QColor color) {
        // Drawn on a 20 by 20 field in the middle of the button.
        g.save();
        g.translate(QRectF(r).center());
        g.setPen(Qt::NoPen);
        g.setBrush(color);
        QPen pen(color, 1.8, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin);
        auto tri = [&](double x, double w, double h) {      // points right if w > 0
            g.drawPolygon(QPolygonF() << QPointF(x, -h) << QPointF(x + w, 0) << QPointF(x, h));
        };
        auto lines = [&](const QPolygonF &p) { g.setPen(pen); g.setBrush(Qt::NoBrush); g.drawPolyline(p); g.setPen(Qt::NoPen); g.setBrush(color); };
        switch (b) {
        case B_PREV: tri(6, -10, 6); g.drawRect(QRectF(-7, -6, 2.4, 12)); break;
        case B_NEXT: tri(-6, 10, 6); g.drawRect(QRectF(4.6, -6, 2.4, 12)); break;
        case B_BACK: tri(0, -8, 6); tri(8, -8, 6); break;
        case B_FORWARD: tri(-8, 8, 6); tri(0, 8, 6); break;
        case B_PLAY:
            if (!s.on || s.paused) tri(-6, 14, 9);
            else { g.drawRect(QRectF(-6.5, -8, 4.5, 16)); g.drawRect(QRectF(2, -8, 4.5, 16)); }
            break;
        case B_SHUFFLE:
            lines({ { -9, -4.5 }, { -5, -4.5 }, { 2, 4.5 }, { 6, 4.5 } });
            lines({ { -9, 4.5 }, { -5, 4.5 }, { 2, -4.5 }, { 6, -4.5 } });
            for (double y : { -4.5, 4.5 }) g.drawPolygon(QPolygonF({ { 5, y - 3.5 }, { 10, y }, { 5, y + 3.5 } }));
            break;
        case B_LOOP:
            lines({ { -9.5, 1 }, { -9.5, -6.5 }, { 5.5, -6.5 } });
            lines({ { 9.5, -1 }, { 9.5, 6.5 }, { -5.5, 6.5 } });
            g.drawPolygon(QPolygonF({ { 5, -10 }, { 10, -6.5 }, { 5, -3 } }));
            g.drawPolygon(QPolygonF({ { -5, 3 }, { -10, 6.5 }, { -5, 10 } }));
            if (s.loop == LOOP_ONE) lines({ { -2.4, -1.4 }, { 0.2, -3 }, { 0.2, 3.8 } });
            break;
        }
        g.restore();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter g(this);
        g.setRenderHint(QPainter::Antialiasing);
        g.fillRect(rect(), QColor(240, 240, 240));
        // The line, the part played, the knob
        QRectF l = line();
        double y = l.center().y(), x = sliderX(s.time);
        bool on = s.on && s.length > 0;
        g.fillRect(QRectF(l.left(), y - 2, l.width(), 4), QColor(200, 200, 200));
        if (on) {
            g.fillRect(QRectF(l.left(), y - 2, x - l.left(), 4), BLUE);
            g.setPen(Qt::NoPen);
            g.setBrush(BLUE);
            g.drawEllipse(QPointF(x, y), 7, 7);
        }
        for (int i = 0; i < B_COUNT; i++) {
            QRect b = button(i);
            bool lit = (i == B_SHUFFLE && s.shuffle) || (i == B_LOOP && s.loop);
            if (i == hot && !dead(i)) g.fillRect(b.adjusted(1, 0, -1, 0), i == down ? QColor(205, 205, 205) : QColor(224, 224, 224));
            icon(g, i, b, dead(i) ? QColor(175, 175, 175) : lit ? BLUE : INK);
            if (lit) g.fillRect(QRectF(QRectF(b).center().x() - 7, b.bottom() - 3, 14, 2), BLUE);
        }
        g.setPen(INK);
        if (s.on) g.drawText(QRectF(0, l.top(), l.left() - 10, l.height()), Qt::AlignRight | Qt::AlignVCenter, clockText(s.time));
        if (on) g.drawText(QRectF(l.right() + 10, l.top(), width(), l.height()), Qt::AlignLeft | Qt::AlignVCenter, clockText(s.length));
    }
    void slide(int x) {
        double t = s.length * (x - line().left()) / line().width();
        dragTo(std::clamp(t, 0.0, std::max(0.0, s.length - 0.3)));
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        QPoint p = e->position().toPoint();
        if (line().adjusted(-8, -4, 8, 4).contains(p) && s.on && s.length > 0) { drag = true; dragBegan(); slide(p.x()); }
        else down = over(p);
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        QPoint p = e->position().toPoint();
        if (drag) { slide(p.x()); return; }
        int h = over(p);
        if (h != hot) { hot = h; update(); }
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        int b = down;
        down = -1;
        if (drag) { drag = false; dragEnded(); }
        else if (b >= 0 && b == over(e->position().toPoint())) press(b);
        update();
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override { mousePressEvent(e); }
    void leaveEvent(QEvent *) override { hot = -1; update(); }
    bool event(QEvent *e) override {
        if (e->type() != QEvent::ToolTip) return QWidget::event(e);
        static const char *t[] = { "Shuffle (S)", "Previous (P)", "Back 10 seconds (Left)", "Play or pause (Space)",
                                   "Forward 10 seconds (Right)", "Next (N)" };
        static const char *loops[] = { "Loop: off (L)", "Loop: list (L)", "Loop: one (L)" };
        QHelpEvent *h = (QHelpEvent *)e;
        int b = over(h->pos());
        if (b < 0) QToolTip::hideText(); else QToolTip::showText(h->globalPos(), b == B_LOOP ? loops[s.loop] : t[b], this, button(b));
        return true;
    }

private:
    int hot = -1, down = -1;
};

// ---------------------------------------------------------------- the list

struct Item { QString path; bool missing = false, played = false; };   // played: by shuffle, in this round

class Items : public QAbstractListModel {
public:
    QVector<Item> v;
    std::function<void(QStringList, int)> move;     // these go before that row
    QStringList moving;

    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : v.size(); }
    QVariant data(const QModelIndex &i, int role) const override {
        if (i.row() >= v.size()) return {};
        if (role == Qt::DisplayRole) return nameOf(v[i.row()].path);
        if (role == Qt::ToolTipRole) return v[i.row()].path;
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &i) const override {
        return i.isValid() ? Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemNeverHasChildren : Qt::ItemIsDropEnabled;
    }
    Qt::DropActions supportedDropActions() const override { return Qt::MoveAction; }
    QStringList mimeTypes() const override { return { "application/x-plain-player-items" }; }
    QMimeData *mimeData(const QModelIndexList &l) const override {
        QVector<int> rows;
        for (auto &i : l) rows << i.row();
        std::sort(rows.begin(), rows.end());
        QStringList &m = const_cast<Items *>(this)->moving;
        m.clear();
        for (int r : rows) m << v[r].path;
        QMimeData *d = new QMimeData;
        d->setData(mimeTypes()[0], "1");
        return d;
    }
    bool dropMimeData(const QMimeData *, Qt::DropAction, int row, int, const QModelIndex &) override {
        QStringList m = moving;
        QMetaObject::invokeMethod(this, [this, m, row] { move(m, row < 0 ? v.size() : row); }, Qt::QueuedConnection);
        return false;               // the list is changed by move, not by the view
    }
    void show(const QVector<Item> &items) { beginResetModel(); v = items; endResetModel(); }
    void repaint() { if (v.size()) emit dataChanged(index(0), index(v.size() - 1)); }
};

class ListView : public QListView {
public:
    explicit ListView(QWidget *parent) : QListView(parent) {}

protected:
    void startDrag(Qt::DropActions) override {
        QModelIndexList l = selectedIndexes();
        if (l.isEmpty()) return;
        QDrag *d = new QDrag(this);
        d->setMimeData(model()->mimeData(l));
        QPixmap none(1, 1);             // only the line shows where it goes, nothing covers the names
        none.fill(Qt::transparent);
        d->setPixmap(none);
        d->exec(Qt::MoveAction);
        land(-1);
    }
    // Files from outside go to the window.
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->ignore(); else QListView::dragEnterEvent(e); }
    void dragMoveEvent(QDragMoveEvent *e) override {
        if (e->mimeData()->hasUrls()) { e->ignore(); return; }
        QListView::dragMoveEvent(e);    // it scrolls near the edges
        land(rowAt(e->position().toPoint()));
        e->setDropAction(Qt::MoveAction);
        e->accept();
    }
    void dragLeaveEvent(QDragLeaveEvent *e) override { QListView::dragLeaveEvent(e); land(-1); }
    void dropEvent(QDropEvent *e) override {
        model()->dropMimeData(e->mimeData(), Qt::MoveAction, rowAt(e->position().toPoint()), 0, {});
        e->accept();
        stopAutoScroll();
        setState(NoState);
    }
    void paintEvent(QPaintEvent *e) override {
        QListView::paintEvent(e);
        int n = model()->rowCount();
        if (to < 0 || !n) return;
        int y = to < n ? visualRect(model()->index(to, 0)).top() : visualRect(model()->index(n - 1, 0)).bottom() - 1;
        QPainter(viewport()).fillRect(0, y, viewport()->width(), 2, BLUE);
    }

private:
    int to = -1;                        // a dragged file would land before this one
    int rowAt(QPoint p) const {
        QModelIndex i = indexAt(p);
        return !i.isValid() ? model()->rowCount() : p.y() < visualRect(i).center().y() ? i.row() : i.row() + 1;
    }
    void land(int row) { if (row != to) { to = row; viewport()->update(); } }
};

class Row : public QStyledItemDelegate {
public:
    Items *items;
    const QString *now;
    const bool *shuffle;
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return QSize(50, 25); }
    void paint(QPainter *g, const QStyleOptionViewItem &o, const QModelIndex &i) const override {
        const Item &it = items->v[i.row()];
        QRect r = o.rect;
        QFont bold = o.font;
        bold.setBold(true);
        int num = 10 + QFontMetrics(bold).horizontalAdvance(QString(QString::number(items->v.size()).size(), '0'));
        g->save();
        // A missing file stays red when it is selected too.
        g->fillRect(r, o.state & QStyle::State_Selected ? QColor(205, 226, 247) : QColor(Qt::white));
        g->setFont(!now->isEmpty() && it.path == *now ? bold : o.font);
        g->setPen(it.missing ? RED : QColor(120, 120, 120));
        g->drawText(QRect(r.left(), r.top(), num, r.height()), Qt::AlignRight | Qt::AlignVCenter, QString::number(i.row() + 1));
        QRect t = r.adjusted(num + 10, 0, *shuffle ? -26 : -8, 0);
        g->setPen(it.missing ? RED : QColor(Qt::black));
        g->drawText(t, Qt::AlignLeft | Qt::AlignVCenter, g->fontMetrics().elidedText(nameOf(it.path), Qt::ElideRight, t.width()));
        if (*shuffle && it.played) {
            g->setRenderHint(QPainter::Antialiasing);
            g->setPen(QPen(BLUE, 2));
            double x = t.right() + 7, y = QRectF(r).center().y();
            g->drawPolyline(QPolygonF({ { x, y }, { x + 4, y + 4 }, { x + 11, y - 5 } }));
        }
        g->restore();
    }
};

// ---------------------------------------------------------------- the player

class Player : public QMainWindow {
public:
    Player();
    void start(const QStringList &files);

protected:
    void closeEvent(QCloseEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override {
        QStringList files;
        for (auto &u : e->mimeData()->urls()) if (u.isLocalFile()) files << u.toLocalFile();
        e->acceptProposedAction();
        QMetaObject::invokeMethod(this, [=, this] { activateWindow(); openFiles(files); }, Qt::QueuedConnection);
    }

private:
    mpv_handle *mpv = 0;
    QWidget *body;
    Video *video;
    Bar *bar;
    ListView *list;
    Items items;
    QAction *listAction;
    QTimer check, showTimer;
    QSettings keep{ "plain-player", "plain-player" };

    State s;
    bool listOn = false, full = false, wasMax = false, closing = false, shown = false;
    bool closeAtEnd = false;         // opened by a double-click: close when it ends
    bool sized = false;              // the window has taken the size of its first video
    QString now;                     // what is playing, empty if nothing
    QString last;                    // what played last, for the play button
    bool fromList = false;           // it was started from the list
    uint64_t request = 0;            // the newest loadfile
    int64_t entry = -1;              // mpv's number for what is playing
    int64_t wide = 0, high = 0;
    int cover = -1;                  // the picture is a song's cover, or -1 between two files
    bool seeking = false;            // mpv is still on its way to where it was sent
    double resume = 0;               // go here once the file is open
    double kept = -1;                // the time last written
    int at = -1;                     // the place on the list of what is playing
    QStringList past;                // what shuffle has played, in order
    int pastAt = 0, round = 0;       // where in that order we are, and where this round began
    QDateTime listSeen;
    bool checking = false;
    bool wasPaused = false, sent = false;
    double wanted = -1;              // where the slider wants to be next
    uint awake = 0;                  // the screen is being kept on

    // the list
    void showPaths(const QStringList &paths);
    void loadList();
    bool changeList(std::function<void(QStringList &)> change, bool allNew = false);
    void writePlayed();
    void startCheck();
    int find(const QString &p) const { for (int i = 0; i < items.v.size(); i++) if (items.v[i].path == p) return i; return -1; }
    QStringList selected() const;
    void select(const QStringList &paths);
    void moveItems(QStringList m, int to);
    void takeOff();

    // the window
    void layoutAll();
    void setBodySize(int w, int h);
    void reveal();
    void fitToVideo();
    void showList(bool on);
    void fullscreen(bool on);
    void mouseMoved();
    void cursorRest();
    void title(const QString &t) { setWindowTitle(t.isEmpty() ? "Plain Player" : t); }
    void refresh();
    void keepAwake();
    void warn(const QString &t) { QMessageBox::warning(this, "Plain Player", t); }

    // playing
    bool startMpv();
    void command(const char *a, const QByteArray &b = {}, const QByteArray &c = {}) {
        const char *cmd[] = { a, b.isNull() ? 0 : b.constData(), c.isNull() ? 0 : c.constData(), 0 };
        mpv_command_async(mpv, 0, cmd);
    }
    void say(const QString &t) { command("show-text", t.toUtf8(), "1200"); }    // on the picture, for a second or so
    void setPause(int on) { mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &on); }
    void keepPlace();
    bool listReady() const { return !items.v.isEmpty() && (listOn || fromList); }
    void play(const QString &path, bool fromTheList, double from = 0, bool paused = false);
    void remember(const QString &path);
    bool playItem(int i);
    bool shuffleOn(bool byItself, bool wrap);
    bool step(int way, bool wrap, bool byItself = false);
    void ended(bool failed);
    void drain();
    void timeMoved(double t);
    void sliderSend(double t);

    // keys, buttons, menu
    void doPlay();
    void doSkip(int seconds);
    void doStep(int way);
    void doLoop();
    void doShuffle();
    void press(int b);
    bool key(QKeyEvent *e);
    void openFiles(QStringList files);
    void fileOpen();
    bool listSave();
    void listLoad();
    void about();
};

Player::Player() {
    setWindowIcon(QIcon::fromTheme("plain-player", QIcon(":/plain-player.png")));
    title("");
    setAcceptDrops(true);
    body = new QWidget(this);
    body->setMinimumSize(300, 80 + BAR_HEIGHT);
    setCentralWidget(body);
    video = new Video(body);
    list = new ListView(body);
    bar = new Bar(s, body);

    Row *row = new Row(list);
    row->items = &items;
    row->now = &now;
    row->shuffle = &s.shuffle;
    list->setItemDelegate(row);
    list->setModel(&items);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setUniformItemSizes(true);
    list->setFrameShape(QFrame::NoFrame);
    list->setDragEnabled(true);
    list->setAcceptDrops(true);
    list->setDragDropMode(QAbstractItemView::DragDrop);
    list->setDefaultDropAction(Qt::MoveAction);
    list->setDragDropOverwriteMode(false);
    list->setDropIndicatorShown(false);
    list->hide();
    connect(list, &QListView::doubleClicked, this, [this](const QModelIndex &i) { if (!playItem(i.row())) QApplication::beep(); });
    items.move = [this](QStringList m, int to) { moveItems(m, to); };

    QMenu *file = menuBar()->addMenu("&File"), *view = menuBar()->addMenu("&View"), *help = menuBar()->addMenu("&Help");
    auto add = [this](QMenu *m, const char *text, QKeySequence k, std::function<void()> f) {
        QAction *a = m->addAction(text);
        a->setShortcut(k);
        connect(a, &QAction::triggered, this, f);
        addAction(a);                // so that its keys work in full screen too, where the menu is gone
        return a;
    };
    add(file, "&Open...", Qt::CTRL | Qt::Key_O, [this] { fileOpen(); });
    file->addSeparator();
    add(file, "&Load list...", {}, [this] { listLoad(); });
    add(file, "&Save list as...", Qt::CTRL | Qt::Key_S, [this] { listSave(); });
    file->addSeparator();
    add(file, "E&xit\tEsc", {}, [this] { close(); });
    listAction = add(view, "&List", Qt::CTRL | Qt::Key_L, [this] { fullscreen(false); showList(!listOn); });
    listAction->setCheckable(true);
    add(help, "&About Plain Player", {}, [this] { about(); });

    video->pressed = [this] { setFocus(); };
    video->doubled = [this] { fullscreen(!full); };
    video->mayDrag = [this] { return !full && !isMaximized(); };
    video->moved = [this] { mouseMoved(); };
    connect(&video->cursor, &QTimer::timeout, this, [this] { cursorRest(); });

    // Holding the slider pauses, so that the end is not run into. One move at a time goes to mpv.
    bar->press = [this](int b) { press(b); };
    bar->dragBegan = [this] { wasPaused = s.paused; setPause(1); };
    bar->dragTo = [this](double t) { s.time = t; if (sent) wanted = t; else sliderSend(t); bar->update(); };
    bar->dragEnded = [this] { if (now.isEmpty()) return; sliderSend(s.time); setPause(wasPaused); };

    check.setInterval(2000);
    connect(&check, &QTimer::timeout, this, [this] {
        if (listTime() != listSeen) loadList(); else startCheck();
    });
    showTimer.setSingleShot(true);
    connect(&showTimer, &QTimer::timeout, this, [this] { reveal(); });
    body->installEventFilter(this);
    qApp->installEventFilter(this);
    setFocusPolicy(Qt::StrongFocus);
}

// ---------------------------------------------------------------- the player: its list

void Player::writePlayed() {
    QStringList p;
    for (auto &i : items.v) if (i.played) p << i.path;
    writeFile(dataFile("played.txt"), listText(p));
}
void Player::showPaths(const QStringList &paths) {
    QHash<QString, bool> missing;
    for (auto &i : items.v) missing[i.path] = i.missing;
    QSet<QString> played = readPlayed();
    QVector<Item> v;
    for (auto &p : paths) v << Item{ p, missing.value(p), played.contains(p) };
    QStringList chosen = selected();
    int top = list->verticalScrollBar()->value();
    items.show(v);
    select(chosen);
    list->verticalScrollBar()->setValue(top);
    refresh();
    startCheck();
}
void Player::loadList() {
    QStringList p;
    QDateTime t = listTime();
    if (!readList(p)) return;
    listSeen = t;
    showPaths(p);
}
// Two windows can be open, so each change starts from what is saved now.
bool Player::changeList(std::function<void(QStringList &)> change, bool allNew) {
    QLockFile lock(dataFile("list.lock"));
    lock.tryLock(2000);
    QStringList p;
    bool ok = readList(p);
    if (ok) {
        change(p);
        p = once(p);
        ok = writeFile(dataFile("list.txt"), listText(p));
    }
    lock.unlock();
    if (!ok) { warn("The list couldn't be saved."); return false; }
    listSeen = listTime();
    showPaths(p);
    if (allNew) for (auto &i : items.v) i.played = false;
    writePlayed();                  // what left the list is forgotten, and comes back unplayed
    return true;
}
// Looking for a file on a sleeping or unplugged drive can take seconds, so it is done aside.
void Player::startCheck() {
    if (checking || !listOn || items.v.isEmpty()) return;
    QStringList paths;
    for (auto &i : items.v) paths << i.path;
    checking = true;
    QPointer<Player> self(this);
    std::thread([self, paths] {
        QHash<QString, bool> missing;
        for (auto &p : paths) missing[p] = !isFile(p);
        QMetaObject::invokeMethod(qApp, [self, missing] {
            if (!self) return;
            self->checking = false;
            bool all = true;
            for (auto &i : self->items.v)
                if (missing.contains(i.path)) i.missing = missing[i.path]; else all = false;
            self->items.repaint();
            if (!all) self->startCheck();
        }, Qt::QueuedConnection);
    }).detach();
}
QStringList Player::selected() const {
    QVector<int> rows;
    for (auto &i : list->selectionModel()->selectedIndexes()) rows << i.row();
    std::sort(rows.begin(), rows.end());
    QStringList p;
    for (int r : rows) if (r < items.v.size()) p << items.v[r].path;
    return p;
}
void Player::select(const QStringList &paths) {
    QItemSelectionModel *m = list->selectionModel();
    m->clearSelection();
    bool first = true;
    for (auto &p : paths) {
        int i = find(p);
        if (i < 0) continue;
        if (first) m->setCurrentIndex(items.index(i), QItemSelectionModel::Select);
        m->select(items.index(i), QItemSelectionModel::Select);
        first = false;
    }
}
void Player::moveItems(QStringList m, int to) {
    // It goes before the first file from there on that isn't moving itself.
    while (to < items.v.size() && m.contains(items.v[to].path)) to++;
    QString before = to < items.v.size() ? items.v[to].path : QString();
    changeList([&](QStringList &p) {
        QSet<QString> gone(m.begin(), m.end());
        p.removeIf([&](const QString &x) { return gone.contains(x); });
        int i = before.isEmpty() ? p.size() : p.indexOf(before);
        if (i < 0) i = p.size();
        for (int k = 0; k < m.size(); k++) p.insert(i + k, m[k]);
    });
    select(m);
}
void Player::takeOff() {
    QStringList gone = selected();
    if (gone.isEmpty()) return;
    int first = find(gone[0]);
    QSet<QString> g(gone.begin(), gone.end());
    changeList([&](QStringList &p) { p.removeIf([&](const QString &x) { return g.contains(x); }); });
    first = std::min(first, (int)items.v.size() - 1);
    if (first >= 0) select({ items.v[first].path });
}

// ---------------------------------------------------------------- the player: its window

void Player::layoutAll() {
    int W = body->width(), H = body->height();
    int w = listOn && !full ? std::max(0, std::min((int)LIST_WIDTH, W - 300)) : 0;
    list->setVisible(w > 0);
    if (w) list->setGeometry(W - w, 0, w, H);
    if (full) {
        // The controls float over the picture while the mouse moves.
        int bw = std::min(760, W);
        video->setGeometry(0, 0, W, H);
        bar->setGeometry((W - bw) / 2, H - BAR_HEIGHT - 24, bw, BAR_HEIGHT);
    } else {
        video->setGeometry(0, 0, W - w, std::max(0, H - BAR_HEIGHT));
        bar->setGeometry(0, H - BAR_HEIGHT, W - w, BAR_HEIGHT);
        bar->show();
    }
    bar->raise();
}
// Give the inside this size, kept on the screen around the same center.
void Player::setBodySize(int w, int h) {
    QRect wa = screen()->availableGeometry(), old = geometry();
    int extraW = frameGeometry().width() - width(), extraH = frameGeometry().height() - height();
    if (!shown) { extraW = 0; extraH = 37; }                // the title bar isn't there yet
    w = std::min(w, wa.width() - extraW);
    h = std::min(h + menuBar()->sizeHint().height(), wa.height() - extraH);
    int x = old.center().x() - w / 2, y = old.center().y() - h / 2;
    x = std::clamp(x, wa.left(), std::max(wa.left(), wa.right() + 1 - w));
    y = std::clamp(y, wa.top() + extraH, std::max(wa.top() + extraH, wa.bottom() + 1 - h));
    setGeometry(x, y, w, h);
}
// A double-clicked video opens at its own size at once, so the window waits for it a moment.
void Player::reveal() {
    if (shown) return;
    showTimer.stop();
    show();
    shown = true;
    raise();
    activateWindow();
}
void Player::fitToVideo() {
    if (sized || cover || wide <= 0 || high <= 0) return;
    sized = true;
    if (full || isMaximized()) return;
    QSize wa = screen()->availableSize();
    double dpr = devicePixelRatioF(), w = wide / dpr, h = high / dpr;
    int side = listOn ? LIST_WIDTH : 0;
    double k = std::min({ 1.0, (wa.width() * 0.9 - side) / w, (wa.height() * 0.9 - BAR_HEIGHT) / h });
    setBodySize(std::max((int)(w * k), 300) + side, std::max((int)(h * k), 120) + BAR_HEIGHT);
    reveal();
}
void Player::showList(bool on) {
    listAction->setChecked(on);
    if (listOn == on) return;
    listOn = on;
    if (on) loadList();
    if (!full && !isMaximized() && !isMinimized()) setBodySize(body->width() + (on ? LIST_WIDTH : -LIST_WIDTH), body->height());
    layoutAll();
    if (on) { check.start(); list->setFocus(); } else { check.stop(); setFocus(); }
    refresh();
}
void Player::fullscreen(bool on) {
    if (full == on) return;
    if (on) wasMax = isMaximized();
    full = on;
    menuBar()->setVisible(!on);
    if (on) { bar->hide(); setFocus(); showFullScreen(); }
    else if (wasMax) showMaximized();
    else showNormal();
    layoutAll();
    video->cursor.start(1800);
}
void Player::mouseMoved() {
    video->unsetCursor();
    video->cursor.start(full ? 1800 : 700);
    if (full) bar->show();
}
void Player::cursorRest() {
    if (full && (bar->underMouse() || bar->drag)) { video->cursor.start(1800); return; }     // stays while the mouse is on it
    if (full) bar->hide();
    if (!now.isEmpty() && video->underMouse() && isActiveWindow()) video->setCursor(Qt::BlankCursor);
}
void Player::refresh() {
    s.on = !now.isEmpty();
    s.steps = listReady();
    s.last = !last.isEmpty();
    bar->update();
    items.repaint();
    keepAwake();
}
// The screen stays on while a video plays.
void Player::keepAwake() {
    bool want = !now.isEmpty() && !s.paused && wide > 0 && !cover;
    if (want == (awake != 0)) return;
    QDBusMessage m = QDBusMessage::createMethodCall("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                                                    "org.freedesktop.ScreenSaver", want ? "Inhibit" : "UnInhibit");
    if (!want) {
        if (awake != 1) { m << awake; QDBusConnection::sessionBus().send(m); }
        awake = 0;
        return;
    }
    awake = 1;                      // asked for, or there is nobody to ask
    m << QString("Plain Player") << QString("Playing a video");
    auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, w] {
        QDBusPendingReply<uint> r = *w;
        w->deleteLater();
        if (r.isError()) return;
        if (awake == 1) awake = r.value();
        else {                      // it was stopped before the answer came
            QDBusMessage u = QDBusMessage::createMethodCall("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                                                            "org.freedesktop.ScreenSaver", "UnInhibit");
            u << r.value();
            QDBusConnection::sessionBus().send(u);
        }
    });
}

// ---------------------------------------------------------------- the player: playing

// The place on the list, so that the next start picks up there. A file opened by itself doesn't count.
void Player::keepPlace() {
    if (!fromList || now.isEmpty()) return;
    kept = s.time;
    keep.setValue("PlaceFile", now);
    keep.setValue("PlaceTime", QString::number(s.time, 'f', 3));
}
void Player::play(const QString &path, bool fromTheList, double from, bool paused) {
    if (!now.isEmpty() || fromTheList) closeAtEnd = false;
    now = last = path;
    fromList = fromTheList;
    at = fromList ? find(path) : -1;
    entry = -1;
    s.time = resume = from;
    s.length = 0;
    seeking = from > 0;
    s.paused = paused;
    setPause(paused);
    QByteArray p = QFile::encodeName(path);
    const char *cmd[] = { "loadfile", p.constData(), 0 };
    mpv_command_async(mpv, request += 10000, cmd);
    title(nameOf(path));
    if (listOn && at >= 0) list->scrollTo(items.index(at));
    keepPlace();
    refresh();
}
// Shuffle remembers its order, so that Previous goes back through it.
void Player::remember(const QString &path) {
    if (!past.isEmpty()) past.resize(pastAt + 1);
    round = std::min(round, (int)past.size());
    past << path;
    pastAt = past.size() - 1;
}
bool Player::playItem(int i) {
    if (i < 0 || i >= items.v.size()) return false;
    QString p = items.v[i].path;
    if (!isFile(p)) { items.v[i].missing = true; items.repaint(); return false; }
    if (s.shuffle) remember(p);
    play(p, true);
    return true;
}
// Only what shuffle plays by itself counts as played, never what the user picks or skips to.
bool Player::shuffleOn(bool byItself, bool wrap) {
    while (!byItself && pastAt + 1 < past.size()) {
        QString p = past[++pastAt];
        if (find(p) >= 0 && isFile(p)) { play(p, true); return true; }
    }
    QSet<QString> played = readPlayed();
    for (auto &i : items.v) i.played = played.contains(i.path);
    for (int turn = 0; turn < 2; turn++) {
        QSet<QString> heard;
        for (int i = round; i < past.size(); i++) heard << past[i];
        // First what wasn't heard at all, then what is still unplayed, then the one that just ended.
        QVector<int> group[3];
        for (int i = 0; i < items.v.size(); i++) {
            const Item &it = items.v[i];
            if (byItself && it.played) continue;
            group[it.path == last ? 2 : !it.played && !heard.contains(it.path) ? 0 : 1] << i;
        }
        for (int k = 0; k < (byItself ? 3 : 2); k++) {
            while (!group[k].isEmpty()) {
                int i = group[k].takeAt(QRandomGenerator::global()->bounded((int)group[k].size()));
                if (!playItem(i)) continue;
                if (byItself) { items.v[i].played = true; writePlayed(); items.repaint(); }
                return true;
            }
        }
        if (!byItself) return false;
        // Every one has been played: all start over.
        for (auto &i : items.v) i.played = false;
        writePlayed();
        round = past.size();
        if (!wrap) return false;
    }
    return false;
}
bool Player::step(int way, bool wrap, bool byItself) {
    if (!listReady()) return false;
    if (s.shuffle && way > 0) return shuffleOn(byItself, wrap);
    if (s.shuffle) {
        while (pastAt > 0) {
            QString p = past[--pastAt];
            if (find(p) >= 0 && isFile(p)) { play(p, true); return true; }
        }
        return false;
    }
    int n = items.v.size(), i = fromList ? find(last) : -1;
    if (i < 0) i = !fromList ? (way > 0 ? -1 : n) : way > 0 ? at - 1 : at;      // it was taken off the list
    for (int k = 0; k < n; k++) {
        i += way;
        if (i < 0 || i >= n) {
            if (!wrap) return false;
            i = i < 0 ? n - 1 : 0;
        }
        if (playItem(i)) return true;
    }
    return false;
}
void Player::ended(bool failed) {
    QString was = now;
    now.clear();
    if (fromList) {
        if (step(1, s.loop == LOOP_LIST, true)) return;
    } else if (s.loop == LOOP_LIST && !failed) {
        play(was, false);
        return;
    } else if (closeAtEnd && !listOn && !failed) {
        QMetaObject::invokeMethod(this, [this] { close(); }, Qt::QueuedConnection);
        return;
    }
    if (fromList) { keep.remove("PlaceFile"); keep.remove("PlaceTime"); }       // played to the end: next time starts fresh
    s.time = s.length = 0;
    reveal();
    title(failed ? "Can't play " + nameOf(was) : "");
    refresh();
}
void Player::timeMoved(double t) {
    // A repaint only when it would show.
    bool same = (int)t == (int)s.time && bar->sliderX(t) == bar->sliderX(s.time);
    s.time = t;
    if (std::fabs(t - kept) >= 5) keepPlace();      // now and then, in case the PC goes down
    if (!same) bar->update();
}
void Player::sliderSend(double t) {
    wanted = -1;
    seeking = sent = true;
    command("seek", QByteArray::number(t, 'f', 3), "absolute+exact");
}

void Player::drain() {
    while (!closing) {
        mpv_event *e = mpv_wait_event(mpv, 0);
        if (e->event_id == MPV_EVENT_NONE) return;
        if (e->event_id == MPV_EVENT_FILE_LOADED) {
            if (resume > 0) {
                seeking = true;
                command("seek", QByteArray::number(resume, 'f', 3), "absolute+exact");
                resume = 0;
            }
        } else if (e->event_id == MPV_EVENT_VIDEO_RECONFIG) {
            mpv_get_property_async(mpv, GOT_COVER, "current-tracks/video/albumart", MPV_FORMAT_FLAG);
            mpv_get_property_async(mpv, GOT_WIDTH, "dwidth", MPV_FORMAT_INT64);
            mpv_get_property_async(mpv, GOT_HEIGHT, "dheight", MPV_FORMAT_INT64);
        } else if (e->event_id == MPV_EVENT_GET_PROPERTY_REPLY) {
            void *d = e->error >= 0 ? ((mpv_event_property *)e->data)->data : 0;
            if (e->reply_userdata == GOT_COVER) cover = d ? *(int *)d : -1;
            if (e->reply_userdata == GOT_WIDTH) wide = d ? *(int64_t *)d : 0;
            if (e->reply_userdata == GOT_HEIGHT) { high = d ? *(int64_t *)d : 0; fitToVideo(); keepAwake(); }
        } else if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) {
            seeking = false;
            reveal();
            sent = false;
            if (bar->drag && wanted >= 0) sliderSend(wanted);
        } else if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            mpv_event_property *p = (mpv_event_property *)e->data;
            double v = p->format == MPV_FORMAT_DOUBLE ? *(double *)p->data : 0;
            if (e->reply_userdata == SEE_PAUSE) {
                if (p->format == MPV_FORMAT_FLAG && !bar->drag) { s.paused = *(int *)p->data; bar->update(); keepAwake(); }
            } else if (now.isEmpty()) {
                // nothing is playing
            } else if (e->reply_userdata == SEE_LENGTH) {
                s.length = v;
                bar->update();
            } else if (!seeking && !bar->drag && p->format == MPV_FORMAT_DOUBLE) {
                timeMoved(v);
            }
        } else if (e->event_id == MPV_EVENT_COMMAND_REPLY) {
            mpv_node &n = ((mpv_event_command *)e->data)->result;
            if (e->reply_userdata == request && e->error >= 0 && n.format == MPV_FORMAT_NODE_MAP)
                for (int i = 0; i < n.u.list->num; i++)
                    if (!strcmp(n.u.list->keys[i], "playlist_entry_id")) entry = n.u.list->values[i].u.int64;
        } else if (e->event_id == MPV_EVENT_END_FILE) {
            mpv_event_end_file *f = (mpv_event_end_file *)e->data;
            bool failed = f->reason == MPV_END_FILE_REASON_ERROR;
            if (f->playlist_entry_id == entry && !now.isEmpty() && (failed || f->reason == MPV_END_FILE_REASON_EOF)) ended(failed);
        }
    }
}
bool Player::startMpv() {
    mpv = mpv_create();
    if (!mpv) return false;
    static const char *opt[][2] = {
        { "config", "no" }, { "terminal", "no" }, { "idle", "yes" }, { "vo", "libmpv" }, { "keep-open", "no" },
        { "osc", "no" }, { "osd-level", "0" }, { "osd-bar", "no" }, { "osd-font-size", "38" }, { "ytdl", "no" }, { "load-scripts", "no" },
        { "load-stats-overlay", "no" }, { "load-osd-console", "no" }, { "load-console", "no" }, { "load-select", "no" },
        { "input-default-bindings", "no" }, { "hwdec", "auto-safe" }, { "video-timing-offset", "0" }, { "audio-client-name", "Plain Player" },
    };
    for (auto &o : opt) mpv_set_option_string(mpv, o[0], o[1]);     // one that this mpv doesn't have is left out
    QByteArray log = qgetenv("PLAINPLAYER_LOG");
    if (!log.isEmpty()) mpv_set_option_string(mpv, "log-file", log.constData());
    if (mpv_initialize(mpv) < 0) return false;
    mpv_observe_property(mpv, SEE_TIME, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, SEE_LENGTH, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, SEE_PAUSE, "pause", MPV_FORMAT_FLAG);
    mpv_set_wakeup_callback(mpv, [](void *p) {
        Player *self = (Player *)p;
        QMetaObject::invokeMethod(self, [self] { self->drain(); }, Qt::QueuedConnection);
    }, this);
    // The picture has to be ready before the first file is.
    video->mpv = mpv;
    return true;
}

// ---------------------------------------------------------------- the player: keys and buttons

void Player::doPlay() {
    if (now.isEmpty()) {
        QStringList sel = listOn ? selected() : QStringList();
        if (!sel.isEmpty() && playItem(find(sel[0]))) return;
        if (!last.isEmpty() && isFile(last)) play(last, fromList && find(last) >= 0);
        else step(1, false);
        return;
    }
    s.paused = !s.paused;
    setPause(s.paused);
    keepPlace();
    say(s.paused ? "Pause" : "Play");
    refresh();
}
void Player::doSkip(int seconds) {
    if (now.isEmpty()) return;
    QString text = QString("%1%2 s").arg(seconds < 0 ? "-" : "+").arg(std::abs(seconds));
    if (s.length > 0) {
        s.time = std::clamp(s.time + seconds, 0.0, s.length);
        text += "   " + clockText(s.time) + " / " + clockText(s.length);
    }
    seeking = true;
    command("seek", QByteArray::number(seconds), "relative+exact");
    say(text);
    bar->update();
}
void Player::doStep(int way) {
    bool on = !now.isEmpty();
    if (step(way, s.loop == LOOP_LIST)) say(nameOf(now));
    else if (way < 0 && on) {               // nothing before it: back to its start
        s.time = 0;
        seeking = true;
        command("seek", "0", "absolute+exact");
        say(nameOf(now));
    } else if (on && listReady()) say(way > 0 ? "Last one" : "First one");
    bar->update();
}
void Player::doLoop() {
    static const char *text[] = { "Loop off", "Loop list", "Loop one" };
    s.loop = (s.loop + 1) % 3;
    const char *one = s.loop == LOOP_ONE ? "inf" : "no";
    mpv_set_property_async(mpv, 0, "loop-file", MPV_FORMAT_STRING, &one);
    say(text[s.loop]);
    bar->update();
}
void Player::doShuffle() {
    s.shuffle = !s.shuffle;
    past.clear();
    pastAt = round = 0;
    if (s.shuffle && fromList && !now.isEmpty()) remember(now);
    int n = 0;
    for (auto &i : items.v) n += i.played;
    say(!s.shuffle ? "Shuffle off" : !n ? "Shuffle on" : QString("Shuffle on, %1 of %2 played").arg(n).arg(items.v.size()));
    refresh();
}
void Player::press(int b) {
    switch (b) {
    case B_SHUFFLE: doShuffle(); break;
    case B_PREV: if (listReady()) doStep(-1); break;
    case B_BACK: doSkip(-10); break;
    case B_PLAY: doPlay(); break;
    case B_FORWARD: doSkip(10); break;
    case B_NEXT: if (listReady()) doStep(1); break;
    case B_LOOP: doLoop(); break;
    }
}
bool Player::key(QKeyEvent *e) {
    if (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return false;
    bool onList = list->hasFocus();
    int k = e->key();
    if (e->isAutoRepeat() && (k == Qt::Key_Space || k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_F || k == Qt::Key_L || k == Qt::Key_S))
        return true;
    switch (k) {
    case Qt::Key_Escape: close(); return true;
    case Qt::Key_Space: doPlay(); return true;
    case Qt::Key_Left: doSkip(-10); return true;
    case Qt::Key_Right: doSkip(10); return true;
    case Qt::Key_P: press(B_PREV); return true;
    case Qt::Key_N: press(B_NEXT); return true;
    case Qt::Key_L: doLoop(); return true;
    case Qt::Key_S: doShuffle(); return true;
    case Qt::Key_F: fullscreen(!full); return true;
    case Qt::Key_Return: case Qt::Key_Enter:
        if (onList && !playItem(list->currentIndex().row())) QApplication::beep();
        return true;
    case Qt::Key_Delete: if (onList) takeOff(); return true;
    }
    return false;
}
bool Player::eventFilter(QObject *o, QEvent *e) {
    if (o == body && e->type() == QEvent::Resize) layoutAll();
    // The keys are the player's wherever the focus is, but not in a menu, a question or a file window.
    if (e->type() == QEvent::KeyPress && o->isWidgetType() && ((QWidget *)o)->window() == this && !QApplication::activePopupWidget() &&
        !QApplication::activeModalWidget() && !menuBar()->activeAction() && key((QKeyEvent *)e)) return true;
    return QMainWindow::eventFilter(o, e);
}
void Player::closeEvent(QCloseEvent *e) {
    e->ignore();
    if (closing) return;
    keepPlace();
    keep.sync();
    closing = true;
    signal(SIGALRM, [](int) { _exit(1); });     // never left hanging in the background
    alarm(3);
    hide();
    video->stop();
    mpv_terminate_destroy(mpv);
    QCoreApplication::exit(0);
}

// ---------------------------------------------------------------- the player: its menu

// With the list showing, files go on the list. One file without the list just plays.
void Player::openFiles(QStringList files) {
    files.removeIf([](const QString &p) { return !isFile(p); });
    if (files.isEmpty()) return;
    if (files.size() > 1) showList(true);
    if (listOn) changeList([&](QStringList &p) { p += files; });
    if (!listOn || !playItem(find(files[0]))) play(files[0], false);
}
void Player::fileOpen() {
    static const char *types = "mp4 m4v mov mkv webm avi wmv mpg mpeg m2ts mts ts vob flv 3gp ogv mp3 wav flac m4a aac ogg opus wma aif aiff";
    QStringList filter;
    for (auto &t : QString(types).split(' ')) filter << "*." + t << "*." + t.toUpper();
    QStringList files = QFileDialog::getOpenFileNames(this, "Open", keep.value("Folder").toString(),
                                                      "Videos and songs (" + filter.join(' ') + ");;All files (*)");
    if (files.isEmpty()) return;
    keep.setValue("Folder", QFileInfo(files[0]).absolutePath());
    openFiles(files);
}
// The list can be named and kept, as text or as JSON.
bool Player::listSave() {
    QStringList p;
    if (!readList(p)) return false;
    QFileDialog d(this, "Save list as", QFileInfo(keep.value("LastPlaylist").toString()).absolutePath());
    d.setAcceptMode(QFileDialog::AcceptSave);
    d.setNameFilters({ "Text (*.txt)", "JSON (*.json)" });
    d.setDefaultSuffix("txt");
    connect(&d, &QFileDialog::filterSelected, &d, [&d](const QString &f) { d.setDefaultSuffix(f.startsWith("JSON") ? "json" : "txt"); });
    if (!d.exec() || d.selectedFiles().isEmpty()) return false;
    QString file = d.selectedFiles()[0];
    if (!writeFile(file, isJsonName(file) ? listJson(p) : listText(p))) { warn("Couldn't save " + nameOf(file) + "."); return false; }
    keep.setValue("LastPlaylist", file);        // the one last saved or loaded
    return true;
}
void Player::listLoad() {
    QStringList fresh, old, saved;
    QString file = QFileDialog::getOpenFileName(this, "Load list", QFileInfo(keep.value("LastPlaylist").toString()).absolutePath(),
                                                "Playlists (*.txt *.json);;All files (*)");
    if (file.isEmpty()) return;
    if (!readPlaylist(file, fresh)) { warn(nameOf(file) + " isn't a list Plain Player can read."); return; }
    // The list that is there now is only asked about when it isn't saved.
    if (readList(old) && !old.isEmpty() && old != fresh && !(readPlaylist(keep.value("LastPlaylist").toString(), saved) && saved == old)) {
        auto a = QMessageBox::question(this, "Plain Player", "The list you have now isn't saved. Save it first?",
                                       QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);
        if (a == QMessageBox::Cancel || (a == QMessageBox::Yes && !listSave())) return;
    }
    if (!changeList([&](QStringList &p) { p = fresh; }, true)) return;
    keep.setValue("LastPlaylist", file);
    fullscreen(false);
    showList(true);
    list->setFocus();
    list->scrollToTop();
    if (!items.v.isEmpty()) select({ items.v[0].path });
}
// The About window: name, keys, license.
void Player::about() {
    static const char *keys[][2] = {
        { "Space", "Play or pause" }, { "Left|Right", "Skip 10 seconds" }, { "P|N", "Previous, next" }, { "L", "Loop: list, one, off" },
        { "S", "Shuffle" }, { "F", "Full screen" }, { "Esc", "Close" }, { "", "On the list" }, { "Drag", "Move a file" }, { "Delete", "Take a file off" },
    };
    QDialog d(this);
    d.setWindowTitle("About Plain Player");
    d.setStyleSheet("QDialog { background: white; } QLabel { color: #202020; } QLabel[soft=\"true\"] { color: #696969; }"
                    "QLabel[key=\"true\"] { background: #f7f7f7; border: 1px solid #bebebe; border-radius: 3px; padding: 2px 6px; }"
                    "QFrame[rule=\"true\"] { background: #e1e1e1; }");
    QVBoxLayout *v = new QVBoxLayout(&d);
    v->setContentsMargins(24, 24, 24, 24);
    v->setSpacing(10);
    v->setSizeConstraint(QLayout::SetFixedSize);
    auto label = [&](const QString &t, const char *kind = 0) { QLabel *l = new QLabel(t); if (kind) l->setProperty(kind, true); return l; };
    auto rule = [&] { QFrame *f = new QFrame; f->setProperty("rule", true); f->setFixedHeight(1); v->addWidget(f); };
    QHBoxLayout *top = new QHBoxLayout;
    top->setSpacing(16);
    QLabel *pic = new QLabel;
    pic->setPixmap(windowIcon().pixmap(64, 64));
    QVBoxLayout *names = new QVBoxLayout;
    QLabel *big = label("Plain Player");
    QFont f = big->font();
    f.setPointSizeF(f.pointSizeF() * 1.9);
    f.setWeight(QFont::DemiBold);
    big->setFont(f);
    names->addWidget(big);
    names->addWidget(label(QString("Version %1").arg(VERSION), "soft"));
    top->addWidget(pic);
    top->addLayout(names);
    top->addStretch();
    v->addLayout(top);
    v->addWidget(label("Plays a video or a song. Nothing else."));
    rule();
    QGridLayout *g = new QGridLayout;
    g->setVerticalSpacing(6);
    g->setColumnMinimumWidth(0, 126);
    g->setColumnStretch(1, 1);
    int row = 0;
    for (auto &k : keys) {
        if (!*k[0]) {
            QLabel *h = label(QString("<b>%1</b>").arg(k[1]));
            h->setContentsMargins(0, 8, 0, 0);
            g->addWidget(h, row++, 0, 1, 2);
            continue;
        }
        QHBoxLayout *h = new QHBoxLayout;
        h->setSpacing(6);
        for (auto &t : QString(k[0]).split('|')) { QLabel *l = label(t, "key"); l->setMinimumWidth(26); l->setAlignment(Qt::AlignCenter); h->addWidget(l); }
        h->addStretch();
        g->addLayout(h, row, 0);
        g->addWidget(label(k[1]), row++, 1);
    }
    v->addLayout(g);
    rule();
    QHBoxLayout *end = new QHBoxLayout;
    end->addWidget(label("Free software under the GPL.\nMade with mpv (mpv.io).", "soft"));
    end->addStretch();
    QPushButton *ok = new QPushButton("OK");
    ok->setFixedSize(80, 28);
    connect(ok, &QPushButton::clicked, &d, &QDialog::accept);
    end->addWidget(ok, 0, Qt::AlignBottom);
    v->addLayout(end);
    d.exec();
}

void Player::start(const QStringList &files) {
    if (!startMpv()) { QMessageBox::critical(0, "Plain Player", "The player couldn't start."); _exit(1); }
    QRect wa = screen()->availableGeometry();
    setGeometry(QRect(wa.center(), QSize(1, 1)));
    setBodySize(640, 360 + BAR_HEIGHT);
    winId();
    body->resize(width(), height() - menuBar()->sizeHint().height());
    layoutAll();
    video->grabFramebuffer();       // makes the picture's surface now, before the window shows
    if (video->failed) { QMessageBox::critical(0, "Plain Player", "The player needs OpenGL, and it didn't start."); _exit(1); }
    // Without a graphics card (a virtual machine, say), mpv's fine scaling is slow and at times all black.
    // Nothing plays yet, so here mpv can be waited for.
    if (video->noCard) for (const char *o : { "scale", "dscale", "cscale" }) mpv_set_property_string(mpv, o, "bilinear");
    const char *yes = "yes";        // a picture for songs too, for the words on it
    mpv_set_property_async(mpv, 0, "force-window", MPV_FORMAT_STRING, &yes);
    if (files.size() == 1) {
        play(files[0], false);
        closeAtEnd = true;
        showTimer.start(800);
        return;
    }
    QStringList p;
    if (readList(p) && !p.isEmpty() && files.isEmpty()) showList(true);
    if (!files.isEmpty()) { openFiles(files); showTimer.start(800); return; }
    // Back to the same file and time, paused, so that nothing starts by itself.
    int i = find(keep.value("PlaceFile").toString());
    if (i >= 0) select({ items.v[i].path });
    if (i >= 0 && isFile(items.v[i].path)) {
        showTimer.start(800);
        play(items.v[i].path, true, std::max(0.0, keep.value("PlaceTime").toString().toDouble()), true);
    } else {
        if (i >= 0) list->scrollTo(items.index(i));
        reveal();
    }
}

int main(int argc, char **argv) {
    // X11 first: there a window can open in the middle of the screen, and every desktop draws its frame.
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "xcb;wayland");
    QApplication app(argc, argv);
    setlocale(LC_NUMERIC, "C");     // mpv needs it
    app.setApplicationName("Plain Player");
    app.setDesktopFileName("plain-player");
    app.setQuitOnLastWindowClosed(false);
    app.setStyle("Fusion");
    QPalette light(QColor(240, 240, 240));
    light.setColor(QPalette::Base, Qt::white);
    light.setColor(QPalette::Highlight, BLUE);
    app.setPalette(light);

    QStringList files;
    for (auto &a : app.arguments().mid(1)) {
        if (a.startsWith("--")) continue;
        QUrl u(a);
        files << (u.isLocalFile() ? u.toLocalFile() : fullPath(a));
    }
    Player p;
    p.start(files);
    int r = app.exec();
    _exit(r);
}
