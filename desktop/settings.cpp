#include <QtWidgets>
#include <QtDBus>
#include <QtMath>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

extern "C" {
struct App;
struct SnapPoint { int32_t x, y; bool valid; };
SnapPoint inputetch_snap(App *, uint16_t, float, float);
struct PreviewFrame { const uchar *pixels; uint32_t width, height; uint64_t revision; };
App *inputetch_create();
void inputetch_destroy(App *);
int inputetch_fd(App *, uint8_t);
void inputetch_event(App *, uint8_t);
void inputetch_toggle(App *, bool);
void inputetch_set(App *, const char *, const char *);
void inputetch_session(App *, uint8_t);
int inputetch_tick(App *, uint32_t, uint32_t);
void inputetch_demo(App *, uint16_t, bool);
uint64_t inputetch_ui_revision(App *);
const char *inputetch_view(App *);
PreviewFrame inputetch_preview(App *);
}

class SessionGuard final : public QObject {
    Q_OBJECT
public:
    SessionGuard(App *app, std::function<void()> changed, QObject *parent)
        : QObject(parent), app_(app), changed_(std::move(changed)), bus_(QDBusConnection::systemBus()) {
        if (!bus_.isConnected()) return;
        bus_.connect(service(), "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
                     "PrepareForSleep", this, SLOT(sleep(bool)));
        auto *watcher = new QDBusServiceWatcher(service(), bus_, QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this](const QString &, const QString &old, const QString &now) {
            if (!old.isEmpty()) report(2);
            if (!now.isEmpty()) lookup();
            else report(0);
        });
        lookup();
    }
private:
    static QString service() { return "org.freedesktop.login1"; }
    static QString interface() { return "org.freedesktop.login1.Session"; }
    void report(uint8_t state) {
        inputetch_session(app_, state);
        changed_();
    }
    void evaluate() {
        if (sleeping_ || locked_ || (known_ && !active_)) report(2);
        else report(known_ ? 1 : 0);
    }
    void lookup() {
        report(3);
        const auto id = qEnvironmentVariable("XDG_SESSION_ID");
        auto msg = QDBusMessage::createMethodCall(service(), "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager", id.isEmpty() ? "GetSessionByPID" : "GetSession");
        msg.setArguments({id.isEmpty() ? QVariant(uint(QCoreApplication::applicationPid())) : QVariant(id)});
        auto *call = new QDBusPendingCallWatcher(bus_.asyncCall(msg, 2000), this);
        connect(call, &QDBusPendingCallWatcher::finished, this, [this, call] {
            QDBusPendingReply<QDBusObjectPath> reply = *call;
            call->deleteLater();
            if (reply.isError()) { known_ = false; evaluate(); return; }
            const auto path = reply.value().path();
            if (path != path_) {
                path_ = path;
                bus_.connect(service(), path_, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                             this, SLOT(properties(QString,QVariantMap,QStringList)));
                bus_.connect(service(), path_, interface(), "Lock", this, SLOT(lock()));
                bus_.connect(service(), path_, interface(), "Unlock", this, SLOT(unlock()));
            }
            query();
        });
    }
    void query() {
        if (path_.isEmpty()) { evaluate(); return; }
        auto msg = QDBusMessage::createMethodCall(service(), path_, "org.freedesktop.DBus.Properties", "GetAll");
        msg.setArguments({interface()});
        auto *call = new QDBusPendingCallWatcher(bus_.asyncCall(msg, 2000), this);
        connect(call, &QDBusPendingCallWatcher::finished, this, [this, call] {
            QDBusPendingReply<QVariantMap> reply = *call;
            call->deleteLater();
            if (!reply.isError()) {
                const auto props = reply.value();
                known_ = props.contains("Active") && props.contains("LockedHint");
                active_ = props.value("Active").toBool();
                locked_ = props.value("LockedHint").toBool();
            } else { known_ = false; }
            evaluate();
        });
    }
private slots:
    void sleep(bool requested) {
        sleeping_ = requested;
        if (!requested) query();
        else evaluate();
    }
    void lock() { locked_ = true; evaluate(); }
    void unlock() { locked_ = false; query(); }
    void properties(const QString &iface, const QVariantMap &props, const QStringList &invalid) {
        if (iface != interface()) return;
        if (props.contains("Active")) active_ = props.value("Active").toBool();
        if (props.contains("LockedHint")) locked_ = props.value("LockedHint").toBool();
        evaluate();
        if (invalid.contains("Active") || invalid.contains("LockedHint")) query();
    }
private:
    App *app_;
    std::function<void()> changed_;
    QDBusConnection bus_;
    QString path_;
    bool known_ = false, active_ = false, locked_ = false, sleeping_ = false;
};

static int physical(QKeyEvent *event) {
    const auto scan = event->nativeScanCode();
    return scan > 8 && scan <= 256 ? int(scan - 8) : 0;
}

class Preview final : public QFrame {
public:
    std::function<void(int, bool)> demo;
    std::function<void()> resized;

    Preview() {
        setFrameStyle(QFrame::StyledPanel | QFrame::Sunken);
        setMinimumHeight(88);
        setMaximumHeight(220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(tr("Overlay preview. Focus here to test selected keyboard controls."));
    }
    QSize sizeHint() const override { return {360, 146}; }
    void updateFrame(PreviewFrame frame) {
        if (!frame.pixels || frame.revision == revision_) return;
        revision_ = frame.revision;
        image_ = QImage(frame.pixels, frame.width, frame.height, frame.width*4,
                        QImage::Format_RGBA8888_Premultiplied).copy();
        image_.setDevicePixelRatio(devicePixelRatioF());
        update();
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        QFrame::paintEvent(event);
        QPainter p(this);
        const auto r = contentsRect();
        p.setClipRect(r);
        p.fillRect(r, palette().brush(QPalette::Base));
        for (int y = r.top(); y < r.bottom(); y += 12)
            for (int x = r.left(); x < r.right(); x += 12)
                if (((y-r.top())/12+(x-r.left())/12)%2)
                    p.fillRect(x, y, 12, 12, palette().brush(QPalette::AlternateBase));
        if (!image_.isNull()) {
            const auto size = image_.deviceIndependentSize();
            p.drawImage(QPointF((width()-size.width())/2, (height()-size.height())/2), image_);
        }
        if (hasFocus()) {
            QStyleOptionFocusRect outline;
            outline.initFrom(this);
            outline.rect = contentsRect().adjusted(2, 2, -2, -2);
            style()->drawPrimitive(QStyle::PE_FrameFocusRect, &outline, &p, this);
        }
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (const auto id = physical(event); demo && id && !event->isAutoRepeat()) demo(id, true);
    }
    void keyReleaseEvent(QKeyEvent *event) override {
        if (const auto id = physical(event); demo && id && !event->isAutoRepeat()) demo(id, false);
    }
    void focusOutEvent(QFocusEvent *event) override {
        if (demo) demo(0, false);
        QFrame::focusOutEvent(event);
        update();
    }
    void focusInEvent(QFocusEvent *event) override {
        QFrame::focusInEvent(event);
        update();
    }
    void resizeEvent(QResizeEvent *event) override {
        QFrame::resizeEvent(event);
        if (resized) resized();
    }
private:
    QImage image_;
    uint64_t revision_ = 0;
};

class Identification final : public QLineEdit {
public:
    std::function<void(int)> found;
protected:
    void keyPressEvent(QKeyEvent *event) override {
        if (const auto id = physical(event); id && !event->isAutoRepeat()) found(id);
    }
    void inputMethodEvent(QInputMethodEvent *) override {}
};

class FlowLayout final : public QLayout {
public:
    FlowLayout() { setContentsMargins(0, 0, 0, 0); setSpacing(6); }
    ~FlowLayout() override { while (auto *item = takeAt(0)) delete item; }
    void addItem(QLayoutItem *item) override { items_.append(item); }
    int count() const override { return items_.size(); }
    QLayoutItem *itemAt(int i) const override { return items_.value(i); }
    QLayoutItem *takeAt(int i) override {
        return i >= 0 && i < items_.size() ? items_.takeAt(i) : nullptr;
    }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override {
        QSize size;
        for (const auto *item : items_) size = size.expandedTo(item->minimumSize());
        return size;
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    void setGeometry(const QRect &rect) override {
        QLayout::setGeometry(rect);
        arrange(rect, true);
    }
private:
    int arrange(const QRect &rect, bool place) const {
        int x = rect.x(), y = rect.y(), row = 0;
        for (auto *item : items_) {
            const auto size = item->sizeHint();
            if (row && x + size.width() > rect.x() + rect.width()) {
                x = rect.x();
                y += row + spacing();
                row = 0;
            }
            if (place) item->setGeometry(QRect(QPoint(x, y), size));
            x += size.width() + spacing();
            row = qMax(row, size.height());
        }
        return y + row - rect.y();
    }
    QList<QLayoutItem *> items_;
};

struct KeyCap {
    int id;
    QString name;
    QRectF units;
    bool notched;
};

class KeyboardDiagram final : public QWidget {
public:
    QSet<int> selected;
    std::function<void(int)> choose;
    std::function<SnapPoint(int, QPointF)> snap;
    std::function<void(int, SnapPoint)> move;
    std::function<QPointF(QPointF)> pan;
    std::function<void()> metricsChanged;

    explicit KeyboardDiagram(bool editor = false) : editor_(editor) {
        setAccessibleName(editor ? tr("Custom overlay layout. Use arrow keys to move the selected key.")
            : tr("Physical keyboard diagram. A searchable key list is below."));
        if (editor_) setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
    }

    void setKeys(QVector<KeyCap> keys) {
        keys_ = std::move(keys);
        bounds_ = {};
        for (const auto &key : keys_) bounds_ = bounds_.united(key.units);
        if (bounds_.isEmpty()) bounds_ = {0, 0, 7, 3};
        if (editor_) bounds_ = bounds_.adjusted(-3, -2, 6, 4);
    }

    void fit(int viewportWidth) {
        const double minUnit = qMax(37., fontMetrics().height() * 1.95);
        step_ = qBound(minUnit, (viewportWidth - 10.) / bounds_.width(), qMax(minUnit, 57.));
        resize(qCeil(bounds_.width() * step_) + 10, qCeil(bounds_.height() * step_) + 10);
        update();
    }

    void setCurrent(int id) { current_ = id; update(); }
    void setSpacingFraction(double spacing) { spacing_ = spacing; update(); }
    bool labelsFit() const {
        return std::all_of(keys_.cbegin(), keys_.cend(), [this](const KeyCap &key) { return fitLabel(key).fits; });
    }

    QSize sizeHint() const override { return size(); }

protected:
    void changeEvent(QEvent *event) override {
        QWidget::changeEvent(event);
        if ((event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) && metricsChanged)
            metricsChanged();
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (editor_) {
            p.fillRect(rect(), palette().base());
            p.setPen(QPen(palette().color(QPalette::Mid), 1, Qt::DotLine));
            for (int x = qCeil(bounds_.left()); x <= qFloor(bounds_.right()); ++x) {
                const auto line = toPixels(QPointF(x, 0)).x();
                p.drawLine(QPointF(line, 0), QPointF(line, height()));
            }
            for (int y = qCeil(bounds_.top()); y <= qFloor(bounds_.bottom()); ++y) {
                const auto line = toPixels(QPointF(0, y)).y();
                p.drawLine(QPointF(0, line), QPointF(width(), line));
            }
        }
        for (const auto &key : keys_) {
            p.save();
            if (moving_ && key.id == grabbed_) p.setOpacity(0.35);
            paintKey(p, key, selected.contains(key.id), key.id == current_);
            p.restore();
        }
        if (moving_ && candidate_.valid) {
            if (const auto *key = lookup(grabbed_)) {
                auto ghost = *key;
                ghost.units.moveTopLeft(QPointF(candidate_.x / 4., candidate_.y / 4.));
                p.setOpacity(0.88);
                paintKey(p, ghost, true, true);
            }
        }
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
        for (auto it = keys_.crbegin(); it != keys_.crend(); ++it) {
            if (!shape(*it).contains(event->position())) continue;
            choose(it->id);
            if (editor_) {
                grabbed_ = it->id;
                press_ = event->position();
                offset_ = press_ - toPixels(it->units.topLeft());
                setFocus(Qt::MouseFocusReason);
            }
            return;
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (!grabbed_ || !(event->buttons() & Qt::LeftButton)) return;
        if (!moving_ && (event->position() - press_).manhattanLength() < QApplication::startDragDistance())
            return;
        moving_ = true;
        const auto at = pan ? pan(event->position()) : event->position();
        candidate_ = snap(grabbed_, toUnits(at - offset_));
        setCursor(candidate_.valid ? Qt::ClosedHandCursor : Qt::ForbiddenCursor);
        update();
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (!grabbed_ || event->button() != Qt::LeftButton) return;
        const auto id = std::exchange(grabbed_, 0);
        const auto wasMoving = std::exchange(moving_, false);
        unsetCursor();
        if (wasMoving && candidate_.valid) move(id, candidate_);
        update();
    }

    void keyPressEvent(QKeyEvent *event) override {
        const auto *key = lookup(current_);
        const QPoint delta = event->key() == Qt::Key_Left ? QPoint(-1, 0)
            : event->key() == Qt::Key_Right ? QPoint(1, 0)
            : event->key() == Qt::Key_Up ? QPoint(0, -1)
            : event->key() == Qt::Key_Down ? QPoint(0, 1) : QPoint();
        if (!editor_ || !key || delta.isNull()) { QWidget::keyPressEvent(event); return; }
        const auto point = snap(key->id, key->units.topLeft() + QPointF(delta));
        if (point.valid) move(key->id, point);
        event->accept();
    }

    bool event(QEvent *event) override {
        if (event->type() == QEvent::ToolTip) {
            auto *help = static_cast<QHelpEvent *>(event);
            for (const auto &key : keys_) {
                if (!shape(key).contains(help->pos())) continue;
                QToolTip::showText(help->globalPos(), key.name, this);
                return true;
            }
            QToolTip::hideText();
        }
        return QWidget::event(event);
    }

private:
    const KeyCap *lookup(int id) const {
        const auto it = std::find_if(keys_.cbegin(), keys_.cend(), [id](const KeyCap &key) { return key.id == id; });
        return it != keys_.cend() ? &*it : nullptr;
    }
    QPointF toPixels(QPointF u) const { return (u - bounds_.topLeft()) * step_ + QPointF(5, 5); }
    QPointF toUnits(QPointF p) const { return (p - QPointF(5, 5)) / step_ + bounds_.topLeft(); }
    QRectF area(const KeyCap &key) const {
        const auto box = QRectF(toPixels(key.units.topLeft()), key.units.size() * step_);
        const double gap = editor_ ? qMin(spacing_ * step_, box.width() * 0.45) / 2. : 1.5;
        const double vertical = editor_ ? spacing_ * step_ / 2. : 1.5;
        return box.adjusted(gap, vertical, -gap, -vertical);
    }
    double notch(const KeyCap &key) const {
        return key.notched ? qMin(0.25, key.units.width() / 3.) * step_ : 0.;
    }
    QPainterPath shape(const KeyCap &key) const {
        const QRectF box = area(key);
        QPainterPath path;
        const auto r = qMin(5., qMin(box.width(), box.height()) / 3.);
        if (key.notched) {
            QPainterPath upper, lower;
            upper.addRoundedRect(QRectF(box.left(), box.top(), box.width(), box.height()/2 + r/2), r, r);
            lower.addRoundedRect(QRectF(box.left() + notch(key), box.top() + box.height()/2 - r/2,
                box.width() - notch(key), box.height()/2 + r/2), r, r);
            return upper.united(lower);
        }
        path.addRoundedRect(box, r, r);
        return path;
    }
    void paintKey(QPainter &p, const KeyCap &key, bool checked, bool current) const {
        const auto box = area(key);
        const auto outline = shape(key);
        if (editor_ || key.notched) {
            p.setPen(palette().color(current ? QPalette::Highlight : QPalette::Mid));
            p.setBrush(palette().brush(checked ? QPalette::Highlight : QPalette::Button));
            p.drawPath(outline);
        } else {
            QStyleOptionButton option;
            option.initFrom(this);
            option.rect = box.toAlignedRect();
            option.state |= checked ? QStyle::State_On | QStyle::State_Sunken : QStyle::State_Raised;
            style()->drawControl(QStyle::CE_PushButtonBevel, &option, &p, this);
        }

        const auto label = fitLabel(key);
        p.save();
        p.setClipPath(outline);
        p.setFont(label.font);
        p.setPen(palette().color((editor_ || key.notched) && checked
            ? QPalette::HighlightedText : QPalette::ButtonText));
        const QFontMetricsF metrics(label.font);
        double y = label.box.center().y() - label.lines.size() * metrics.height()/2;
        for (const auto &line : label.lines) {
            p.drawText(QRectF(label.box.left(), y, label.box.width(), metrics.height()), Qt::AlignCenter, line);
            y += metrics.height();
        }
        p.restore();
    }

    struct LabelFit { QFont font; QStringList lines; QRectF box; bool fits; };
    LabelFit fitLabel(const KeyCap &key) const {
        const auto box = area(key);
        const double padding = qMin(4., box.width() * 0.13);
        const auto labelBox = box.adjusted(notch(key) + padding, 2, -padding, -2);
        const QStringList one{key.name};
        const int breakpoint = key.name.indexOf(' ');
        const QStringList two = breakpoint > 0
            ? QStringList{key.name.left(breakpoint), key.name.mid(breakpoint + 1)} : one;
        auto fitted = font();
        int size = qBound(6, QFontInfo(fitted).pixelSize(), 34);
        for (; size >= 6; --size) {
            fitted.setPixelSize(size);
            const QFontMetricsF metrics(fitted);
            const auto fits = [&](const QStringList &candidate) {
                return metrics.height() * candidate.size() <= labelBox.height()
                    && std::all_of(candidate.cbegin(), candidate.cend(), [&](const QString &line) {
                        return qMax(metrics.horizontalAdvance(line), metrics.tightBoundingRect(line).width() + 1)
                            <= labelBox.width();
                    });
            };
            if (fits(one)) return {fitted, one, labelBox, true};
            if (fits(two)) return {fitted, two, labelBox, true};
        }
        return {fitted, one, labelBox, false};
    }

    QVector<KeyCap> keys_;
    QRectF bounds_{0, 0, 20, 6.5};
    double step_ = 37.;
    double spacing_ = 0.;
    const bool editor_;
    int current_ = 0, grabbed_ = 0;
    bool moving_ = false;
    QPointF press_, offset_;
    SnapPoint candidate_{};
};

class KeyboardScroll final : public QScrollArea {
public:
    explicit KeyboardScroll(KeyboardDiagram *diagram, bool editor) : diagram_(diagram), editor_(editor) {
        setWidget(diagram);
        setFrameShape(editor ? QFrame::StyledPanel : QFrame::NoFrame);
        setVerticalScrollBarPolicy(editor ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
        diagram_->metricsChanged = [this] { fit(); };
        if (editor_) {
            diagram_->pan = [this](QPointF point) {
                const auto mouse = diagram_->mapTo(viewport(), point.toPoint());
                const auto advance = [](QScrollBar *bar, int distance, int size) {
                    const auto before = bar->value();
                    if (distance < 22) bar->setValue(before - 16);
                    else if (distance > size - 22) bar->setValue(before + 16);
                    return bar->value() - before;
                };
                return point + QPointF(advance(horizontalScrollBar(), mouse.x(), viewport()->width()),
                    advance(verticalScrollBar(), mouse.y(), viewport()->height()));
            };
        }
    }
    void fit() {
        diagram_->fit(viewport()->width());
        const auto bar = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
        const auto full = diagram_->height() + bar + 2*frameWidth();
        const auto height = editor_ ? qMin(full, 290) : full;
        if (height != minimumHeight()) setFixedHeight(height);
    }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        fit();
    }
private:
    KeyboardDiagram *diagram_;
    bool editor_;
};

class Settings final : public QWidget {
public:
    explicit Settings(App *app) : app_(app) {
        setWindowTitle(tr("InputEtch"));
        const auto *primary = QGuiApplication::primaryScreen();
        const auto screen = primary ? primary->availableGeometry() : QRect(0, 0, 1060, 830);
        resize(qBound(260, screen.width()-24, 1060), qBound(220, screen.height()-42, 830));
        auto *main = new QVBoxLayout(this);

        auto *header = new QHBoxLayout;
        status_ = new QLabel;
        status_->setWordWrap(true);
        status_->setTextFormat(Qt::PlainText);
        start_ = new QPushButton(tr("Start capture"));
        connect(start_, &QPushButton::clicked, this, [this] {
            inputetch_toggle(app_, !snapshot_.value("capture_active").toBool());
            pending();
        });
        header->addWidget(status_, 1);
        header->addWidget(start_);
        main->addLayout(header);
        warning_ = new QLabel;
        warning_->setTextFormat(Qt::PlainText);
        warning_->setWordWrap(true);
        main->addWidget(warning_);
        preview_ = new Preview;
        preview_->demo = [this](int id, bool down) { demo(id, down); };
        preview_->resized = [this] { pending(); };
        auto *previewToggle = new QToolButton;
        previewToggle->setText(tr("Live preview"));
        previewToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        previewToggle->setCheckable(true);
        auto *previewPanel = new QWidget;
        auto *previewLayout = new QVBoxLayout(previewPanel);
        previewLayout->setContentsMargins(0, 0, 0, 0);
        previewLayout->addWidget(preview_);
        connect(previewToggle, &QToolButton::toggled, this, [=](bool visible) {
            previewToggle->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
            previewPanel->setVisible(visible);
        });
        previewToggle->setChecked(screen.height() >= 560);
        previewToggle->setArrowType(previewToggle->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        previewPanel->setVisible(previewToggle->isChecked());
        main->addWidget(previewToggle, 0, Qt::AlignLeft);
        main->addWidget(previewPanel);
        auto *test = new FlowLayout;
        test->addWidget(new QLabel(tr("Preview mouse")));
        const std::array<QString, 7> actions{tr("Left"), tr("Right"), tr("Middle"), tr("Scroll up"), tr("Scroll down"), tr("M4"), tr("M5")};
        for (int i = 0; i < int(actions.size()); ++i) {
            auto *button = new QPushButton(actions[i]);
            connect(button, &QPushButton::pressed, this, [this, i] { demo(1000+i, true); });
            connect(button, &QPushButton::released, this, [this, i] { demo(1000+i, false); });
            test->addWidget(button);
        }
        previewLayout->addLayout(test);

        tabs_ = new QTabWidget;
        main->addWidget(tabs_, 1);
        captureTab();
        keyboardTab();
        appearanceTab(actions);
        outputsTab();

        auto *bottom = new QHBoxLayout;
        auto *reset = new QPushButton(tr("Reset preferences"));
        connect(reset, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, tr("Reset preferences"), tr("Restore the default InputEtch settings?")) == QMessageBox::Yes)
                set("reset", QJsonValue());
        });
        bottom->addStretch();
        bottom->addWidget(reset);
        main->addLayout(bottom);

        timer_.setSingleShot(true);
        timer_.setTimerType(Qt::PreciseTimer);
        connect(&timer_, &QTimer::timeout, this, [this] { tick(); });
        auto *guard = new SessionGuard(app_, [this] { pending(); }, this);
        Q_UNUSED(guard);
        refresh();
        watch();
        pending();
    }

    ~Settings() override {
        timer_.stop();
        preview_->demo = {};
        preview_->resized = {};
        for (auto *child : findChildren<QObject *>())
            QObject::disconnect(child, nullptr, this, nullptr);
    }

    void smoke() {
        demo(17, true);
        demo(1000, true);
        QTimer::singleShot(80, this, [this] {demo(17, false); demo(1000, false); demo(1003, true);});
        QTimer::singleShot(250, this, [this] {
            tabs_->setCurrentIndex(1);
            const auto *screen = windowHandle()->screen();
            if (!diagram_->labelsFit() || (screen && screen->availableGeometry().size().expandedTo(size()) != screen->availableGeometry().size())) {
                qWarning("UI smoke check failed: keyboard labels or settings window exceed their available space");
                QApplication::exit(2);
            }
            qInfo() << "UI smoke" << size() << "scale" << devicePixelRatioF()
                << "font" << QFontInfo(font()).family() << QFontInfo(font()).pointSizeF()
                << "style" << style()->objectName();
        });
        QTimer::singleShot(350, this, [this] {tabs_->setCurrentIndex(2);});
        QTimer::singleShot(450, this, [this] {tabs_->setCurrentIndex(3);});
    }
protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        if (!screenConnected_ && windowHandle()) {
            connect(windowHandle(), &QWindow::screenChanged, this, [this] { pending(); });
            screenConnected_ = true;
        }
        pending();
    }
    bool event(QEvent *event) override {
        const auto type = event->type();
        if (preview_ && (type == QEvent::ScreenChangeInternal
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
            || type == QEvent::DevicePixelRatioChange
#endif
        )) pending();
        return QWidget::event(event);
    }
    void hideEvent(QHideEvent *event) override { QWidget::hideEvent(event); pending(); }

private:
    using Sync = std::function<void(const QJsonValue &)>;
    void pending() { timer_.start(0); }
    void demo(int id, bool down) { inputetch_demo(app_, uint16_t(id), down); pending(); }

    void set(const QString &key, const QJsonValue &value) {
        const auto bytes = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
        const auto field = key.toUtf8();
        inputetch_set(app_, field.constData(), bytes.constData());
        config_.insert(key, value);
        pending();
    }
    void tick() {
        const auto screenScale = preview_->devicePixelRatioF();
        const bool visible = preview_->isVisible() && !isMinimized();
        const int next = inputetch_tick(app_, visible ? uint32_t(preview_->width()*screenScale) : 0,
                                       visible ? uint32_t(preview_->height()*screenScale) : 0);
        if (visible) preview_->updateFrame(inputetch_preview(app_));
        refresh();
        watch();
        if (next >= 0) timer_.start(next);
    }
    void watch() {
        for (uint8_t i = 0; i < uint8_t(notifiers_.size()); ++i) {
            const int fd = inputetch_fd(app_, i);
            auto *notifier = notifiers_[i];
            if (notifier && notifier->socket() == fd) continue;
            if (notifier) {
                notifier->setEnabled(false);
                notifier->deleteLater();
                notifiers_[i] = nullptr;
            }
            if (fd < 0) continue;
            notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
            notifiers_[i] = notifier;
            connect(notifier, &QSocketNotifier::activated, this, [this, i] {
                inputetch_event(app_, i);
                watch();
                if (!timer_.isActive() || timer_.remainingTime() > 0) pending();
            });
        }
    }

    QFormLayout *tab(const QString &name) {
        auto *area = new QScrollArea;
        area->setWidgetResizable(true);
        area->setFrameShape(QFrame::NoFrame);
        auto *body = new QWidget;
        auto *form = new QFormLayout(body);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        area->setWidget(body);
        tabs_->addTab(area, name);
        return form;
    }

    static QLabel *note(const QString &text) {
        auto *label = new QLabel(text);
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        return label;
    }
    void checkbox(QFormLayout *form, const QString &key, const QString &label) {
        auto *field = new QCheckBox(label);
        form->addRow(field);
        connect(field, &QCheckBox::toggled, this, [this, key](bool v) {set(key, v);});
        fields_.insert(key, [field](const QJsonValue &v) {
            const QSignalBlocker guard(field);
            field->setChecked(v.toBool());
        });
    }
    void number(QFormLayout *form, const QString &key, const QString &label, int min, int max,
                const QString &suffix = {}, bool slider = false) {
        auto *field = new QSpinBox;
        field->setRange(min, max);
        field->setSuffix(suffix);
        field->setKeyboardTracking(false);
        field->setAccessibleName(label);
        if (!slider) {
            form->addRow(label, field);
        } else {
            auto *bar = new QSlider(Qt::Horizontal);
            bar->setAccessibleName(label);
            bar->setRange(min, max);
            auto *row = new QHBoxLayout;
            row->addWidget(bar);
            row->addWidget(field);
            form->addRow(label, row);
            connect(bar, &QSlider::valueChanged, field, &QSpinBox::setValue);
            connect(field, &QSpinBox::valueChanged, bar, &QSlider::setValue);
            fields_.insert(key, [field, bar](const QJsonValue &v) {
                const QSignalBlocker guard(field), guard2(bar);
                field->setValue(v.toInt());
                bar->setValue(v.toInt());
            });
        }
        connect(field, &QSpinBox::valueChanged, this, [this, key](int v) {set(key, v);});
        if (!slider) fields_.insert(key, [field](const QJsonValue &v) {
            const QSignalBlocker guard(field);
            field->setValue(v.toInt());
        });
    }
    void choice(QFormLayout *form, const QString &key, const QString &label, const QStringList &options) {
        auto *field = new QComboBox;
        field->addItems(options);
        form->addRow(label, field);
        connect(field, &QComboBox::currentIndexChanged, this, [this, key](int i) {set(key, i);});
        fields_.insert(key, [field](const QJsonValue &v) {
            const QSignalBlocker guard(field);
            field->setCurrentIndex(v.toInt());
        });
    }
    static QColor rgba(const QString &text) {
        QColor color(text.left(7));
        bool ok = false;
        const auto alpha = text.mid(7, 2).toInt(&ok, 16);
        if (color.isValid() && ok) color.setAlpha(alpha);
        return color;
    }
    void color(QFormLayout *form, const QString &key, const QString &label) {
        auto *value = new QLineEdit;
        value->setAccessibleName(label);
        value->setMaxLength(9);
        auto *pick = new QPushButton(tr("Choose…"));
        pick->setAccessibleName(label);
        auto *row = new QHBoxLayout;
        row->addWidget(value, 1);
        row->addWidget(pick);
        form->addRow(label, row);
        connect(value, &QLineEdit::editingFinished, this, [this, value, key] {set(key, value->text());});
        connect(pick, &QPushButton::clicked, this, [this, value, key, label] {
            QColorDialog dialog(rgba(value->text()), this);
            dialog.setWindowTitle(label);
            dialog.setOption(QColorDialog::ShowAlphaChannel);
            connect(&dialog, &QColorDialog::currentColorChanged, this, [this, key](const QColor &chosen) {
                if (chosen.isValid())
                    set(key, chosen.name(QColor::HexRgb) + QString("%1").arg(chosen.alpha(), 2, 16, QLatin1Char('0')));
            });
            const auto old = value->text();
            if (dialog.exec() != QDialog::Accepted) set(key, old);
        });
        fields_.insert(key, [value](const QJsonValue &v) {
            const QSignalBlocker guard(value);
            if (!value->hasFocus()) value->setText(v.toString());
        });
    }
    void rate(QFormLayout *form, const QString &key, const QString &label) {
        auto *mode = new QComboBox;
        mode->setAccessibleName(tr("%1 preset").arg(label));
        mode->addItems({tr("30 FPS"), tr("60 FPS"), tr("Custom")});
        auto *value = new QSpinBox;
        value->setRange(1, 240);
        value->setSuffix(tr(" FPS"));
        value->setKeyboardTracking(false);
        value->setAccessibleName(label);
        auto *row = new QHBoxLayout;
        row->addWidget(mode);
        row->addWidget(value);
        form->addRow(label, row);
        connect(mode, &QComboBox::activated, this, [this, key, value](int i) {
            value->setEnabled(i == 2);
            if (i == 2) {value->setFocus(); value->selectAll();}
            else set(key, i == 0 ? 30 : 60);
        });
        connect(value, &QSpinBox::valueChanged, this, [this, key](int v) {set(key, v);});
        fields_.insert(key, [mode, value](const QJsonValue &v) {
            const QSignalBlocker a(mode), b(value);
            const int fps = v.toInt();
            if (value->value() != fps || !mode->property("initialized").toBool()) {
                const bool custom = mode->property("initialized").toBool() && mode->currentIndex() == 2;
                mode->setCurrentIndex(custom || (fps != 30 && fps != 60) ? 2 : fps == 30 ? 0 : 1);
                mode->setProperty("initialized", true);
            }
            value->setValue(fps);
            value->setEnabled(mode->currentIndex() == 2);
        });
    }

    void captureTab() {
        auto *form = tab(tr("Capture"));
        form->addRow(note(tr("Start opens the devices you select. Pause before entering passwords or other private information. InputEtch cannot identify secure fields. Only selected controls appear in the overlay or go to OBS.")));
        session_ = note({});
        form->addRow(session_);
        devices_ = new QListWidget;
        devices_->setMinimumHeight(135);
        devices_->setAccessibleName(tr("Select input devices"));
        form->addRow(tr("Input devices"), devices_);
        connect(devices_, &QListWidget::itemChanged, this, [this] {
            QJsonArray selected;
            for (int i = 0; i < devices_->count(); ++i) {
                const auto *item = devices_->item(i);
                if (item->checkState() == Qt::Checked) selected.append(item->data(Qt::UserRole).toString());
            }
            set("devices", selected);
        });
        auto *row = new QHBoxLayout;
        auto *refresh = new QPushButton(tr("Refresh devices"));
        connect(refresh, &QPushButton::clicked, this, [this] {inputetch_event(app_, 1); pending();});
        auto *help = new QPushButton(tr("Device access help"));
        connect(help, &QPushButton::clicked, this, [this] {
            QMessageBox::information(this, tr("Device access"),
                tr("InputEtch uses the read permissions of your session. The README explains how to grant and remove temporary read access for an individually selected device. Run InputEtch as your regular user."));
        });
        row->addWidget(refresh);
        row->addWidget(help);
        row->addStretch();
        form->addRow(row);
        form->addRow(note(tr("Click the preview to try selected keyboard keys with capture paused. The mouse preview buttons work locally.")));
        number(form, "side_back", tr("M4 evdev button code (0 for automatic)"), 0, 287);
        number(form, "side_forward", tr("M5 evdev button code (0 for automatic)"), 0, 287);
    }

    void keyboardTab() {
        auto *form = tab(tr("Keyboard"));
        checkbox(form, "keyboard", tr("Show keyboard"));
        choice(form, "key_layout", tr("Physical keyboard"), {tr("US ANSI"), tr("ISO")});
        layoutMode_ = new QComboBox;
        layoutMode_->addItems({tr("Compact"), tr("Physical positions"), tr("Custom grid")});
        form->addRow(tr("Keycap arrangement"), layoutMode_);
        connect(layoutMode_, &QComboBox::activated, this, [this](int i) {set("layout_mode", i);});
        diagram_ = new KeyboardDiagram;
        diagram_->choose = [this](int id) {selectKey(id); toggleKey(id);};
        diagramScroll_ = new KeyboardScroll(diagram_, false);
        form->addRow(diagramScroll_);
        auto *presets = new FlowLayout;
        auto button = [this, presets](const QString &text, std::function<QJsonArray()> items) {
            auto *control = new QPushButton(text);
            connect(control, &QPushButton::clicked, this, [this, items] {set("selected", items());});
            presets->addWidget(control);
        };
        button(tr("WASD"), [] {return QJsonArray{17,30,31,32,42,57};});
        button(tr("Arrows"), [] {return QJsonArray{103,105,106,108};});
        button(tr("Modifiers"), [] {return QJsonArray{29,42,54,56,97,100,125,126};});
        button(tr("Select all"), [this] {
            QJsonArray all;
            for (const auto &key : catalog_) all.append(key.toObject().value("id"));
            return all;
        });
        button(tr("Clear"), [] {return QJsonArray{};});
        form->addRow(presets);

        auto *search = new QLineEdit;
        search->setPlaceholderText(tr("Search by key name or evdev code"));
        form->addRow(tr("Find a key"), search);
        keyList_ = new QListWidget;
        keyList_->setMinimumHeight(110);
        keyList_->setAccessibleName(tr("Keys"));
        form->addRow(keyList_);
        connect(search, &QLineEdit::textChanged, this, [this](const QString &filter) {
            for (int i = 0; i < keyList_->count(); ++i) {
                auto *item = keyList_->item(i);
                item->setHidden(!item->text().contains(filter, Qt::CaseInsensitive));
            }
        });
        connect(keyList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {toggleKey(item->data(Qt::UserRole).toInt());});
        auto *identify = new Identification;
        identify->setReadOnly(true);
        identify->setPlaceholderText(tr("Focus here and press one key"));
        form->addRow(tr("Identify physical key"), identify);
        identify->found = [this, identify](int id) {
            for (int i = 0; i < keyList_->count(); ++i) {
                auto *item = keyList_->item(i);
                if (item->data(Qt::UserRole).toInt() != id) continue;
                identify->setText(item->text());
                keyList_->setCurrentItem(item);
                keyList_->scrollToItem(item);
                return;
            }
        };
        label_ = new QLineEdit;
        label_->setMaxLength(32);
        label_->setPlaceholderText(tr("Leave blank to use the default"));
        label_->setEnabled(false);
        form->addRow(tr("Label for current key"), label_);
        connect(keyList_, &QListWidget::currentItemChanged, this, [this] {syncLabel();});
        connect(label_, &QLineEdit::editingFinished, this, [this] {
            const auto *item = keyList_->currentItem();
            if (!item) return;
            auto labels = config_.value("labels").toObject();
            const auto id = QString::number(item->data(Qt::UserRole).toInt());
            if (label_->text().isEmpty()) labels.remove(id);
            else labels.insert(id, label_->text());
            set("labels", labels);
        });
        keyWidth_ = new QDoubleSpinBox;
        keyWidth_->setRange(0.25, 12.);
        keyWidth_->setDecimals(2);
        keyWidth_->setSingleStep(0.25);
        keyWidth_->setSuffix(tr(" U"));
        keyWidth_->setKeyboardTracking(false);
        keyWidth_->setAccessibleName(tr("Width of current key"));
        widthReset_ = new QPushButton(tr("Reset width"));
        auto *width = new QHBoxLayout;
        width->addWidget(keyWidth_, 1);
        width->addWidget(widthReset_);
        form->insertRow(3, tr("Width of current key"), width);
        connect(keyWidth_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
            const auto id = currentKey();
            if (!id) return;
            const int quarters = qRound(value * 4);
            const auto name = QString::number(id);
            auto widths = config_.value("key_widths").toObject();
            const QSignalBlocker guard(keyWidth_);
            keyWidth_->setValue(quarters / 4.);
            widths.insert(name, quarters);
            set("key_widths", widths);
        });
        connect(widthReset_, &QPushButton::clicked, this, [this] {
            auto widths = config_.value("key_widths").toObject();
            widths.remove(QString::number(currentKey()));
            set("key_widths", widths);
        });

        editorPanel_ = new QWidget;
        auto *panel = new QVBoxLayout(editorPanel_);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->addWidget(note(tr("Drag selected keys to the grid. Nearby keys snap at their edges. Empty space snaps in 1U steps.")));
        editor_ = new KeyboardDiagram(true);
        editor_->choose = [this](int id) {selectKey(id);};
        editor_->snap = [this](int id, QPointF point) {
            return inputetch_snap(app_, uint16_t(id), float(point.x()), float(point.y()));
        };
        editor_->move = [this](int id, SnapPoint point) {
            // Save the positions actually shown, including any keys just added to the selection.
            auto positions = config_.value("key_positions").toObject();
            for (const auto &value : snapshot_.value("keyboard_layout").toArray()) {
                const auto item = value.toObject();
                const auto pos = item.value("position").toObject();
                const auto x = qRound(pos.value("x").toDouble()*4);
                const auto y = qRound(pos.value("y").toDouble()*4);
                if (qAbs(x) <= 256 && qAbs(y) <= 256) {
                    positions.insert(QString::number(item.value("id").toInt()), QJsonObject{{"x",x},{"y",y}});
                }
            }
            positions.insert(QString::number(id), QJsonObject{{"x",point.x},{"y",point.y}});
            set("key_positions", positions);
        };
        editorScroll_ = new KeyboardScroll(editor_, true);
        panel->addWidget(editorScroll_);
        auto *reset = new QPushButton(tr("Reset grid positions"));
        connect(reset, &QPushButton::clicked, this, [this] {set("reset_layout", QJsonValue());});
        panel->addWidget(reset, 0, Qt::AlignLeft);
        form->insertRow(4, editorPanel_);
        form->addRow(note(tr("The overlay uses physical device codes. Your compositor's key remaps and composed text may differ.")));
    }

    void appearanceTab(const std::array<QString, 7> &actions) {
        auto *form = tab(tr("Appearance"));
        checkbox(form, "mouse", tr("Show mouse"));
        auto *mouseActions = new FlowLayout;
        for (int i = 0; i < int(actions.size()); ++i) {
            auto *button = new QCheckBox(actions[i]);
            mouseActions->addWidget(button);
            mouseActions_[i] = button;
            connect(button, &QCheckBox::toggled, this, [this, i](bool checked) {
                int mask = config_.value("mouse_actions").toInt();
                mask = checked ? mask | (1 << i) : mask & ~(1 << i);
                set("mouse_actions", mask);
            });
        }
        form->addRow(mouseActions);
        fields_.insert("mouse_actions", [this](const QJsonValue &v) {
            for (int i = 0; i < int(mouseActions_.size()); ++i) {
                const QSignalBlocker guard(mouseActions_[i]);
                mouseActions_[i]->setChecked(v.toInt() & (1 << i));
            }
        });
        choice(form, "arrangement", tr("Keyboard and mouse"), {tr("Side by side"), tr("Stacked")});
        choice(form, "align", tr("Alignment"), {tr("Start"), tr("Center"), tr("End")});
        number(form, "scale", tr("Overall scale"), 25, 200, "%");
        number(form, "mouse_scale", tr("Mouse scale"), 25, 200, "%");
        number(form, "opacity", tr("Overlay opacity"), 0, 100, "%", true);
        number(form, "padding", tr("Padding"), 0, 64, " px");
        number(form, "key_size", tr("Key size"), 24, 72, " px");
        number(form, "key_spacing", tr("Key spacing"), 0, 24, " px");
        number(form, "key_radius", tr("Key corner radius"), 0, 36, " px");
        number(form, "outline", tr("Outline thickness"), 0, 12, " px");
        number(form, "key_fade", tr("Keyboard fade"), 0, 2000, " ms", true);
        number(form, "mouse_fade", tr("Mouse fade"), 0, 2000, " ms", true);
        number(form, "scroll_hold", tr("Scroll pulse hold"), 0, 500, " ms", true);

        font_ = new QPushButton;
        form->addRow(tr("Label font"), font_);
        connect(font_, &QPushButton::clicked, this, [this] {
            bool accepted = false;
            QFont old(config_.value("font_family").toString());
            old.setStyleName(config_.value("font_style").toString());
            const auto picked = QFontDialog::getFont(&accepted, old, this, tr("Label font"));
            if (accepted) {
                set("font_family", picked.family());
                set("font_style", picked.styleName());
            }
        });
        number(form, "font_size", tr("Font size"), 8, 42, " px");
        color(form, "inactive_fill", tr("Inactive key fill"));
        color(form, "inactive_stroke", tr("Inactive key outline"));
        color(form, "inactive_text", tr("Inactive key text"));
        color(form, "active_fill", tr("Active key fill"));
        color(form, "active_stroke", tr("Active key outline"));
        color(form, "active_text", tr("Active key text"));
        color(form, "mouse_base", tr("Mouse base"));
        color(form, "mouse_active", tr("Active mouse region"));
        color(form, "background", tr("Background"));
    }

    void outputsTab() {
        auto *form = tab(tr("Outputs"));
        checkbox(form, "desktop", tr("Desktop overlay"));
        overlay_ = note({});
        form->addRow(overlay_);
        rate(form, "desktop_fps", tr("Desktop overlay FPS"));
        monitor_ = new QComboBox;
        form->addRow(tr("Monitor"), monitor_);
        connect(monitor_, &QComboBox::activated, this, [this](int i) {set("monitor", monitor_->itemData(i).toString());});
        choice(form, "anchor", tr("Corner"), {tr("Top left"), tr("Top right"), tr("Bottom left"), tr("Bottom right")});
        number(form, "offset_x", tr("Horizontal offset"), 0, 4096, " px");
        number(form, "offset_y", tr("Vertical offset"), 0, 4096, " px");

        checkbox(form, "obs", tr("OBS Browser Source"));
        obs_ = note({});
        form->addRow(obs_);
        number(form, "obs_port", tr("OBS port"), 1024, 65535);
        rate(form, "obs_fps", tr("OBS output FPS"));
        dimensions_ = note({});
        form->addRow(tr("Recommended source size"), dimensions_);
        auto *controls = new FlowLayout;
        copy_ = new QPushButton(tr("Copy Browser Source URL"));
        connect(copy_, &QPushButton::clicked, this, [this] {
            QGuiApplication::clipboard()->setText(snapshot_.value("obs_url").toString());
            copy_->setText(tr("URL copied"));
            QTimer::singleShot(1600, copy_, [this] {copy_->setText(tr("Copy Browser Source URL"));});
        });
        auto *rotate = new QPushButton(tr("Rotate access token"));
        connect(rotate, &QPushButton::clicked, this, [this] {set("rotate", QJsonValue());});
        controls->addWidget(copy_);
        controls->addWidget(rotate);
        form->addRow(controls);
        form->addRow(note(tr("In OBS, add a Browser Source and paste the URL. Set its width and height, enable Use custom frame rate, and match the FPS. Check Settings → Video for the OBS rendering rate. Set larger source dimensions at the same aspect ratio for a larger native raster.")));
    }

    void toggleKey(int id) {
        QSet<int> selected;
        for (const auto &value : config_.value("selected").toArray()) selected.insert(value.toInt());
        if (!selected.remove(id)) selected.insert(id);
        QJsonArray result;
        for (const auto &v : selected) result.append(v);
        set("selected", result);
    }
    int currentKey() const {
        const auto *item = keyList_->currentItem();
        return item ? item->data(Qt::UserRole).toInt() : 0;
    }

    void selectKey(int id) {
        for (int i = 0; i < keyList_->count(); ++i) {
            auto *item = keyList_->item(i);
            if (item->data(Qt::UserRole).toInt() == id) {
                keyList_->setCurrentItem(item);
                if (!item->isHidden()) keyList_->scrollToItem(item);
                return;
            }
        }
    }

    static KeyCap keyCap(const QJsonObject &obj, const QString &name) {
        const auto p = obj.value("position").toObject();
        return {obj.value("id").toInt(), name,
            QRectF(p.value("x").toDouble(), p.value("y").toDouble(), p.value("w").toDouble(), p.value("h").toDouble()),
            obj.value("notched").toBool()};
    }

    void syncLabel() {
        const auto id = currentKey();
        const auto number = QString::number(id);
        label_->setEnabled(id != 0);
        keyWidth_->setEnabled(id != 0);
        const auto widths = config_.value("key_widths").toObject();
        widthReset_->setEnabled(widths.contains(number) && id != 0);
        editor_->setCurrent(id);
        diagram_->setCurrent(id);
        if (!id) {
            keyWidth_->clear();
            return;
        }
        if (!label_->hasFocus())
            label_->setText(config_.value("labels").toObject().value(number).toString());
        const QSignalBlocker guard(keyWidth_);
        keyWidth_->setValue(widths.value(number).toInt(standardWidths_.value(id, 4))/4.);
    }
    void refresh() {
        const auto revision = inputetch_ui_revision(app_);
        if (revision == uiRevision_) return;
        uiRevision_ = revision;
        const auto previous = snapshot_;
        snapshot_ = QJsonDocument::fromJson(inputetch_view(app_)).object();
        config_ = snapshot_.value("config").toObject();
        for (auto it = fields_.cbegin(); it != fields_.cend(); ++it) it.value()(config_.value(it.key()));
        const bool capture = snapshot_.value("capture_active").toBool();
        status_->setText(snapshot_.value("capture_status").toString());
        start_->setText(capture ? tr("Pause capture") : tr("Start capture"));
        const auto session = snapshot_.value("session").toInt();
        start_->setEnabled(capture || (session != 2 && session != 3));
        session_->setText(session == 1 ? tr("Session lock and activity are monitored.") :
            session == 2 ? tr("Session locked, suspended, or inactive.") :
            session == 3 ? tr("Checking session status…") :
            tr("Session lock detection is unavailable. Pause manually before locking or switching sessions."));
        warning_->setText(snapshot_.value("config_warning").toString());
        warning_->setVisible(!warning_->text().isEmpty());
        overlay_->setText(snapshot_.value("overlay_status").toString());
        obs_->setText(snapshot_.value("obs_status").toString());
        copy_->setEnabled(!snapshot_.value("obs_url").toString().isEmpty());
        const auto dimensions = snapshot_.value("dimensions").toArray();
        dimensions_->setText(dimensions.size() == 2
            ? tr("%1 × %2 pixels at %3 FPS").arg(dimensions[0].toInt()).arg(dimensions[1].toInt()).arg(config_.value("obs_fps").toInt())
            : QString{});
        const auto family = config_.value("font_family").toString();
        font_->setText(family.isEmpty() ? tr("DejaVu Sans (bundled)") : family + " " + config_.value("font_style").toString());

        const auto monitors = snapshot_.value("monitor_list").toArray();
        {
            const QSignalBlocker guard(monitor_);
            monitor_->clear();
            monitor_->addItem(tr("Default monitor"), QString());
            for (const auto &value : monitors) {
                const auto monitor = value.toObject();
                monitor_->addItem(monitor.value("label").toString(), monitor.value("id").toString());
            }
            const auto id = config_.value("monitor").toString();
            if (monitor_->findData(id) < 0) monitor_->addItem(tr("%1 (disconnected)").arg(id), id);
            monitor_->setCurrentIndex(monitor_->findData(id));
        }

        {
            const QSignalBlocker guard(devices_);
            const auto deviceList = snapshot_.value("devices");
            const auto selected = config_.value("devices").toArray();
            if (deviceList != previous.value("devices") || selected != previous.value("config").toObject().value("devices").toArray()) {
                devices_->clear();
                auto remaining = selected;
                for (const auto &value : deviceList.toArray()) {
                    const auto device = value.toObject();
                    const auto id = device.value("id").toString();
                    const bool keyboard = device.value("keyboard").toBool();
                    const bool mouse = device.value("mouse").toBool();
                    const bool readable = device.value("readable").toBool();
                    const auto type = keyboard && mouse ? tr("keyboard and mouse") : keyboard ? tr("keyboard") : tr("mouse");
                    auto *item = new QListWidgetItem(tr("%1 · %2 · %3").arg(device.value("name").toString(), type,
                        readable ? tr("readable") : tr("permission needed")), devices_);
                    item->setToolTip(id);
                    item->setData(Qt::UserRole, id);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                    item->setCheckState(selected.contains(id) ? Qt::Checked : Qt::Unchecked);
                    const auto found = std::find(remaining.begin(), remaining.end(), QJsonValue(id));
                    if (found != remaining.end()) remaining.erase(found);
                }
                for (const auto &id : remaining) {
                    auto *item = new QListWidgetItem(tr("%1 (disconnected)").arg(id.toString()), devices_);
                    item->setData(Qt::UserRole, id.toString());
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                    item->setCheckState(Qt::Checked);
                }
            }
        }

        {
            const QSignalBlocker guard(keyList_);
            const auto catalog = snapshot_.value("keyboard_catalog").toArray();
            if (catalog != catalog_) {
                catalog_ = catalog;
                standardWidths_.clear();
                keyNames_.clear();
                QVector<KeyCap> keys;
                for (const auto &value : catalog) {
                    const auto key = value.toObject();
                    const auto name = key.value("name").toString();
                    const auto id = key.value("id").toInt();
                    standardWidths_.insert(id, key.value("width").toInt());
                    keyNames_.insert(id, name);
                    if (key.value("position").isObject()) keys.append(keyCap(key, name));
                }
                diagram_->setKeys(std::move(keys));
                diagramScroll_->fit();
                const int current = keyList_->currentItem() ? keyList_->currentItem()->data(Qt::UserRole).toInt() : 0;
                keyList_->clear();
                for (const auto &value : catalog) {
                    const auto key = value.toObject();
                    const int id = key.value("id").toInt();
                    auto *entry = new QListWidgetItem(tr("%1 · %2").arg(key.value("name").toString()).arg(id), keyList_);
                    entry->setData(Qt::UserRole, id);
                    entry->setFlags(entry->flags() | Qt::ItemIsUserCheckable);
                    if (current == id) keyList_->setCurrentItem(entry);
                }
            }
            diagram_->selected.clear();
            for (const auto &value : config_.value("selected").toArray()) diagram_->selected.insert(value.toInt());
            for (int i = 0; i < keyList_->count(); ++i) {
                auto *item = keyList_->item(i);
                item->setCheckState(diagram_->selected.contains(item->data(Qt::UserRole).toInt()) ? Qt::Checked : Qt::Unchecked);
            }
            diagram_->update();
            const bool custom = config_.value("custom_layout").toBool();
            const auto positions = snapshot_.value("keyboard_layout");
            const auto labels = config_.value("labels").toObject();
            if (custom && (positions != previous.value("keyboard_layout")
                    || labels != previous.value("config").toObject().value("labels").toObject())) {
                QVector<KeyCap> keys;
                for (const auto &value : positions.toArray()) {
                    const auto key = value.toObject();
                    const auto id = key.value("id").toInt();
                    keys.append(keyCap(key, labels.value(QString::number(id)).toString(keyNames_.value(id))));
                }
                editor_->setKeys(std::move(keys));
                editorScroll_->fit();
            }
            const auto gap = config_.value("key_spacing").toDouble();
            editor_->setSpacingFraction(gap / qMax(1., gap + config_.value("key_size").toDouble()));
            editorPanel_->setVisible(custom);
            const QSignalBlocker modeGuard(layoutMode_);
            layoutMode_->setCurrentIndex(custom ? 2 : config_.value("physical").toBool() ? 1 : 0);
            syncLabel();
        }
    }

    App *app_;
    QTimer timer_;
    QJsonObject snapshot_, config_;
    QHash<QString, Sync> fields_;
    std::array<QSocketNotifier *, 3> notifiers_{};
    std::array<QCheckBox *, 7> mouseActions_{};
    uint64_t uiRevision_ = 0;
    bool screenConnected_ = false;
    QLabel *status_{}, *warning_{}, *session_{}, *overlay_{}, *obs_{}, *dimensions_{};
    QPushButton *start_{}, *copy_{}, *font_{};
    QTabWidget *tabs_{};
    Preview *preview_{};
    KeyboardDiagram *diagram_{}, *editor_{};
    KeyboardScroll *diagramScroll_{}, *editorScroll_{};
    QWidget *editorPanel_{};
    QComboBox *layoutMode_{};
    QDoubleSpinBox *keyWidth_{};
    QPushButton *widthReset_{};
    QJsonArray catalog_;
    QHash<int, int> standardWidths_;
    QHash<int, QString> keyNames_;
    QListWidget *devices_{}, *keyList_{};
    QLineEdit *label_{};
    QComboBox *monitor_{};
};

extern "C" int inputetch_qt_run(int argc, char **argv) noexcept {
    try {
        QApplication qt(argc, argv);
        QApplication::setApplicationName("InputEtch");
        QApplication::setApplicationVersion(QStringLiteral(INPUTETCH_VERSION));
        QApplication::setOrganizationName("InputEtch");
        QApplication::setDesktopFileName("io.github.alsiniz.InputEtch");
        const bool smoke = qt.arguments().contains("--smoke-test");
        if (smoke) {
            const auto value = qEnvironmentVariable("INPUTETCH_SMOKE_FONT");
            const auto delimiter = value.lastIndexOf(',');
            bool parsed = false;
            const auto size = value.mid(delimiter + 1).toDouble(&parsed);
            if (delimiter > 0 && parsed && size > 0) {
                const auto family = value.left(delimiter);
                QFont font(family);
                font.setPointSizeF(size);
                QApplication::setFont(font);
                if (QFontInfo(font).family() != family) {
                    qWarning() << "Test font unavailable" << family;
                    return 2;
                }
            }
        }
        const auto icon = qEnvironmentVariable("INPUTETCH_ICON");
        if (!icon.isEmpty()) QApplication::setWindowIcon(QIcon(icon));
        std::unique_ptr<App, decltype(&inputetch_destroy)> app(inputetch_create(), &inputetch_destroy);
        if (!app) return 1;
        Settings settings(app.get());
        settings.show();
        if (smoke) {
            QTimer::singleShot(120, &settings, [&settings] {settings.smoke();});
            const int duration = qBound(1300, qEnvironmentVariableIntValue("INPUTETCH_SMOKE_MS"), 30000);
            QTimer::singleShot(duration, &qt, &QApplication::quit);
        }
        return qt.exec();
    } catch (...) {
        return 1;
    }
}

#include "settings.moc"
