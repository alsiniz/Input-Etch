#include <QtWidgets>
#include <QtDBus>
#include <QtMath>
#include <QDesktopServices>
#include "permissions.h"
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
bool inputetch_icon(uchar *, uint32_t);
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
    std::function<void()> resized;

    Preview() {
        setFrameStyle(QFrame::StyledPanel | QFrame::Sunken);
        setMinimumHeight(88);
        setMaximumHeight(220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setAccessibleName(tr("Live overlay preview"));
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
    explicit KeyboardDiagram(bool editor = false) : editor_(editor) {
        setAccessibleName(editor ? tr("Custom overlay layout. Use arrow keys to move the selected key.")
            : tr("Physical keyboard diagram. A searchable key list is below."));
        if (editor_) setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (editor_) setMinimumHeight(210);
    }

    void setKeys(QVector<KeyCap> keys) {
        const bool holdView = editor_ && viewAdjusted_ && !original_.isEmpty() && !keys.isEmpty();
        const auto anchor = toUnits({});
        const auto oldStep = step_;
        original_ = std::move(keys);
        arrange();
        if (holdView) {
            zoom_ *= oldStep / step_;
            fit();
            translation_ -= toPixels(anchor);
        }
    }

    void setCurrent(int id) { current_ = id; update(); }
    void setSpacingFraction(double spacing) { spacing_ = spacing; update(); }
    void resetView() {
        viewAdjusted_ = false;
        zoom_ = 1.;
        translation_ = {};
        fit();
    }
    bool labelsFit() const {
        return std::all_of(keys_.cbegin(), keys_.cend(), [this](const KeyCap &key) { return fitLabel(key).fits; });
    }
    bool hasHeightForWidth() const override { return !editor_; }
    int heightForWidth(int width) const override {
        if (editor_) return 280;
        const auto unit = qBound(10., (width - 10.) / (split(width) ? 15. : 23.), 56.);
        return qCeil(unit * (split(width) ? 12. : 6.5)) + 10;
    }
    QSize sizeHint() const override { return {720, heightForWidth(width())}; }
    QSize minimumSizeHint() const override { return {180, editor_ ? 210 : 80}; }

protected:
    void changeEvent(QEvent *event) override {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            updateGeometry();
            arrange();
        } else if (event->type() == QEvent::PaletteChange) {
            update();
        }
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        arrange();
    }

    void leaveEvent(QEvent *event) override {
        QWidget::leaveEvent(event);
        hovered_ = 0;
        update();
    }

    void wheelEvent(QWheelEvent *event) override {
        if (!editor_) { QWidget::wheelEvent(event); return; }
        const auto angle = event->angleDelta().y();
        const auto pixels = event->pixelDelta().y();
        if (angle == 0 && pixels == 0) { event->ignore(); return; }
        if (grabbed_) { event->accept(); return; }
        viewAdjusted_ = true;
        const auto at = toUnits(event->position());
        zoom_ = qBound(0.45, zoom_ * std::pow(1.17, angle ? angle / 120. : pixels / 40.), 12.);
        fit();
        translation_ += event->position() - toPixels(at);
        update();
        event->accept();
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (editor_) {
            const auto canvas = palette().color(QPalette::Base);
            const auto edge = readable(canvas, {palette().color(QPalette::Text), palette().color(QPalette::WindowText)}, 3.);
            p.fillRect(rect(), canvas);
            p.setPen(QPen(blend(canvas, edge, 0.33), 1, Qt::DotLine));
            const auto first = toUnits({});
            const auto last = toUnits(QPointF(width(), height()));
            if (step_ >= 6.) {
                for (int x = qCeil(first.x()); x <= qFloor(last.x()); ++x) {
                    const auto line = toPixels(QPointF(x, 0)).x();
                    p.drawLine(QPointF(line, 0), QPointF(line, height()));
                }
                for (int y = qCeil(first.y()); y <= qFloor(last.y()); ++y) {
                    const auto line = toPixels(QPointF(0, y)).y();
                    p.drawLine(QPointF(0, line), QPointF(width(), line));
                }
            }
            p.setPen(blend(canvas, edge, 0.62));
            p.drawRect(rect().adjusted(0, 0, -1, -1));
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
                paintKey(p, ghost, true, true, true);
            }
        }
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
        if (const auto *key = hit(event->position())) {
            choose(key->id);
            if (editor_) {
                grabbed_ = key->id;
                press_ = event->position();
                offset_ = press_ - toPixels(key->units.topLeft());
                setFocus(Qt::MouseFocusReason);
            }
        } else if (editor_) {
            panning_ = true;
            press_ = event->position();
            setCursor(Qt::ClosedHandCursor);
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (panning_) {
            viewAdjusted_ = true;
            translation_ += event->position() - press_;
            press_ = event->position();
            update();
            return;
        }
        if (!grabbed_ || !(event->buttons() & Qt::LeftButton)) {
            const auto *key = hit(event->position());
            const int next = key ? key->id : 0;
            if (hovered_ != next) { hovered_ = next; update(); }
            return;
        }
        if (!moving_ && (event->position() - press_).manhattanLength() < QApplication::startDragDistance())
            return;
        moving_ = true;
        candidate_ = snap(grabbed_, toUnits(event->position() - offset_));
        setCursor(candidate_.valid ? Qt::ClosedHandCursor : Qt::ForbiddenCursor);
        update();
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
        panning_ = false;
        const auto id = std::exchange(grabbed_, 0);
        const auto wasMoving = std::exchange(moving_, false);
        unsetCursor();
        if (id && wasMoving && candidate_.valid) {
            viewAdjusted_ = true;
            move(id, candidate_);
        }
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
        if (point.valid) { viewAdjusted_ = true; move(key->id, point); }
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
    const KeyCap *hit(QPointF point) const {
        for (auto it = keys_.crbegin(); it != keys_.crend(); ++it)
            if (shape(*it).contains(point)) return &*it;
        return nullptr;
    }
    bool split(int width) const {
        return !editor_ && width < qMax(605, fontMetrics().horizontalAdvance(tr("Backspace")) * 11);
    }
    void arrange() {
        keys_ = original_;
        if (split(width())) {
            for (auto &key : keys_) {
                if (key.units.x() >= 15.5) key.units.translate(-15.5, 6.25);
            }
        }
        bounds_ = {};
        for (const auto &key : keys_) bounds_ = bounds_.united(key.units);
        if (bounds_.isEmpty()) bounds_ = {0, 0, 7, 3};
        if (editor_) bounds_ = bounds_.adjusted(-0.8, -0.65, 0.8, 0.65);
        fit();
    }
    void fit() {
        const auto widthScale = qMax(1., width() - 10.) / bounds_.width();
        const auto heightScale = qMax(1., height() - 10.) / bounds_.height();
        step_ = qMin(qMin(widthScale, heightScale), editor_ ? 68. : 56.) * zoom_;
        origin_ = QPointF(qMax(5., (width() - bounds_.width() * step_) / 2.),
                          qMax(5., (height() - bounds_.height() * step_) / 2.));
        update();
    }
    QPointF toPixels(QPointF u) const { return (u - bounds_.topLeft()) * step_ + origin_ + translation_; }
    QPointF toUnits(QPointF p) const { return (p - origin_ - translation_) / step_ + bounds_.topLeft(); }
    QRectF area(const KeyCap &key) const {
        const auto box = QRectF(toPixels(key.units.topLeft()), key.units.size() * step_);
        const double gap = editor_ ? qMin(spacing_ * step_, box.width() * (0.45 + 0.55 * spacing_)) / 2.
            : qMin(1.5, box.width() / 4.);
        const double vertical = editor_ ? spacing_ * step_ / 2. : 1.5;
        return box.adjusted(gap, vertical, -gap, -vertical);
    }
    double notch(const KeyCap &key) const {
        return key.notched ? qMin(qMin(0.25, key.units.width() / 3.) * step_, area(key).width() / 3.) : 0.;
    }
    QPainterPath shape(const KeyCap &key) const {
        const QRectF box = area(key);
        QPainterPath path;
        const auto r = qMin(5., qMin(box.width(), box.height()) / 3.);
        if (!key.notched) {
            path.addRoundedRect(box, r, r);
            return path;
        }
        const auto margin = box.top() - toPixels(key.units.topLeft()).y();
        const auto middle = box.top() + step_ - 2. * margin;
        const auto left = box.left(), right = box.right(), top = box.top(), bottom = box.bottom();
        const auto inside = left + notch(key);
        const std::array<QPointF, 6> points{{{left, top}, {right, top}, {right, bottom},
            {inside, bottom}, {inside, middle}, {left, middle}}};
        for (size_t i = 0; i < points.size(); ++i) {
            const auto point = points[i];
            const auto prev = points[(i + points.size() - 1) % points.size()] - point;
            const auto next = points[(i + 1) % points.size()] - point;
            const auto radius = qMin(r, qMin(prev.manhattanLength(), next.manhattanLength()) / 2.);
            const auto a = prev * (radius / qMax(0.01, prev.manhattanLength()));
            const auto b = next * (radius / qMax(0.01, next.manhattanLength()));
            if (i == 0) path.moveTo(point + a);
            else path.lineTo(point + a);
            path.cubicTo(point + a * 0.447715, point + b * 0.447715, point + b);
        }
        path.closeSubpath();
        return path;
    }

    static QColor blend(const QColor &a, const QColor &b, double fraction) {
        return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * fraction,
            a.greenF() + (b.greenF() - a.greenF()) * fraction,
            a.blueF() + (b.blueF() - a.blueF()) * fraction);
    }
    static double contrast(const QColor &a, const QColor &b) {
        const auto luminance = [](const QColor &color) {
            const auto linear = [](double x) { return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); };
            return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
        };
        const auto first = luminance(a), second = luminance(b);
        return (qMax(first, second) + 0.05) / (qMin(first, second) + 0.05);
    }
    static QColor readable(const QColor &background, std::initializer_list<QColor> colors, double target) {
        for (const auto &color : colors)
            if (contrast(color, background) >= target) return color;
        return contrast(Qt::black, background) > contrast(Qt::white, background) ? Qt::black : Qt::white;
    }
    void paintKey(QPainter &p, const KeyCap &key, bool checked, bool current, bool ghost = false) const {
        const auto box = area(key);
        const auto outline = shape(key);
        const auto theme = palette();
        auto ink = theme.color(QPalette::ButtonText);
        if (editor_ || key.notched) {
            const auto canvas = theme.color(editor_ ? QPalette::Base : QPalette::Window);
            const bool hover = hovered_ == key.id;
            const auto contrastInk = readable(canvas, {theme.color(QPalette::Text), ink}, 3.);
            const auto accent = readable(canvas, {theme.color(QPalette::Highlight), contrastInk}, 3.);
            auto fill = theme.color(QPalette::Button);
            if (editor_) {
                if (contrast(fill, canvas) < 1.18) fill = blend(canvas, contrastInk, 0.16);
                if (current || ghost) fill = blend(canvas, accent, 0.32);
                else if (hover) fill = blend(canvas, accent, 0.18);
            } else if (checked) {
                fill = theme.color(QPalette::Highlight);
            }
            const auto edge = current || ghost ? accent : contrastInk;
            const auto boundary = contrast(edge, fill) >= 1.5 ? edge
                : readable(fill, {contrastInk, theme.color(QPalette::Text)}, 3.);
            p.setPen(QPen(boundary, ghost || current ? 2. : hover ? 1.6 : 1.2, ghost ? Qt::DashLine : Qt::SolidLine));
            p.setBrush(fill);
            p.drawPath(outline);
            ink = readable(fill, {theme.color(!editor_ && checked ? QPalette::HighlightedText : QPalette::ButtonText),
                theme.color(QPalette::Text)}, 4.5);
        } else {
            QStyleOptionButton option;
            option.initFrom(this);
            option.rect = box.toAlignedRect();
            option.state &= ~QStyle::State_MouseOver;
            if (hovered_ == key.id) option.state |= QStyle::State_MouseOver;
            option.state |= checked ? QStyle::State_On | QStyle::State_Sunken : QStyle::State_Raised;
            style()->drawControl(QStyle::CE_PushButtonBevel, &option, &p, this);
        }

        const auto label = fitLabel(key);
        p.save();
        p.setClipPath(outline);
        p.setFont(label.font);
        p.setPen(ink);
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
        for (; size >= 5; --size) {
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
        // Very narrow custom caps can use a horizontal transform rather than eliding the label.
        fitted.setPixelSize(5);
        const QFontMetricsF metrics(fitted);
        fitted.setStretch(qBound(1, qFloor(100. * labelBox.width() / qMax(1., metrics.horizontalAdvance(key.name) + 1.)), 100));
        return {fitted, one, labelBox, labelBox.width() > 0 && labelBox.height() >= metrics.height()};
    }

    QVector<KeyCap> original_, keys_;
    QRectF bounds_{0, 0, 20, 6.5};
    double step_ = 37., zoom_ = 1.;
    double spacing_ = 0.;
    const bool editor_;
    int current_ = 0, grabbed_ = 0, hovered_ = 0;
    bool moving_ = false, panning_ = false, viewAdjusted_ = false;
    QPointF press_, offset_, origin_, translation_;
    SnapPoint candidate_{};
};

class ResponsivePage final : public QScrollArea {
public:
    ResponsivePage() {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        auto *body = new QWidget;
        layout_ = new QGridLayout(body);
        layout_->setAlignment(Qt::AlignTop);
        layout_->setColumnStretch(0, 1);
        setWidget(body);
    }

    void addSection(QWidget *section, bool fullWidth = false) {
        sections_.append({section, fullWidth});
        columns_ = 0;
        reflow();
    }

protected:
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::Resize && layout_) reflow();
        return QScrollArea::viewportEvent(event);
    }

private:
    void reflow() {
        int minimum = 320;
        for (const auto &section : sections_) {
            if (!section.fullWidth)
                minimum = qMax(minimum, section.widget->minimumSizeHint().width());
        }
        const int columns = viewport()->width() >= minimum * 2 + 36 ? 2 : 1;
        if (columns_ == columns) return;
        columns_ = columns;
        for (const auto &section : sections_) layout_->removeWidget(section.widget);
        layout_->setColumnStretch(1, columns == 2 ? 1 : 0);
        int row = 0, column = 0;
        for (const auto &section : sections_) {
            if (section.fullWidth) {
                if (column) { ++row; column = 0; }
                layout_->addWidget(section.widget, row++, 0, 1, columns, Qt::AlignTop);
            } else {
                layout_->addWidget(section.widget, row, column, Qt::AlignTop);
                if (++column == columns) { ++row; column = 0; }
            }
        }
    }

    struct Section { QWidget *widget; bool fullWidth; };
    QVector<Section> sections_;
    QGridLayout *layout_ = nullptr;
    int columns_ = 0;
};

template<class Picker>
static int execPicker(Picker &picker) {
    const auto *screen = picker.parentWidget()->screen();
    if (!screen) return picker.exec();
    picker.ensurePolished();
    const auto limit = screen->availableGeometry().size() - QSize(22, 52);
    const auto preferred = picker.sizeHint().expandedTo(picker.minimumSizeHint());
    if (preferred.width() <= limit.width() && preferred.height() <= limit.height())
        return picker.exec();

    // Keep the native Qt controls usable on screens smaller than the picker.
    picker.setOption(Picker::DontUseNativeDialog);
    picker.setOption(Picker::NoButtons);
    QDialog frame(picker.parentWidget());
    frame.setWindowTitle(picker.windowTitle());
    auto *layout = new QVBoxLayout(&frame);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    layout->addWidget(scroll);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &picker, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &picker, &QDialog::reject);
    QObject::connect(&picker, &QDialog::finished, &frame, &QDialog::done);
    picker.setParent(scroll, Qt::Widget);
    scroll->setWidget(&picker);
    const auto bar = frame.style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    frame.resize((preferred + QSize(bar + 28, 48)).boundedTo(limit));
    const int result = frame.exec();
    scroll->takeWidget();
    return result;
}

class CaptureButton final : public QPushButton {
public:
    using QPushButton::QPushButton;

    void setCapturing(bool capturing) {
        active_ = capturing;
        setText(capturing ? tr("Stop") : tr("Start"));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButtonBevel, option);

        const auto contents = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
        QColor fill(active_ ? "#d3869b" : "#b8bb26");
        QColor text("#282828");
        if (!isEnabled()) {
            fill = option.palette.color(QPalette::Disabled, QPalette::Button);
            text = option.palette.color(QPalette::Disabled, QPalette::ButtonText);
        } else if (isDown()) {
            fill = fill.darker(110);
        } else if (underMouse()) {
            fill = fill.lighter(115);
        }
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRoundedRect(contents, 3, 3);
        option.palette.setColor(QPalette::ButtonText, text);
        painter.drawControl(QStyle::CE_PushButtonLabel, option);
        if (hasFocus()) {
            QStyleOptionFocusRect focus;
            focus.initFrom(this);
            focus.rect = style()->subElementRect(QStyle::SE_PushButtonFocusRect, &option, this);
            focus.backgroundColor = fill;
            painter.drawPrimitive(QStyle::PE_FrameFocusRect, focus);
        }
    }

private:
    bool active_ = false;
};

class Settings final : public QWidget {
public:
    explicit Settings(App *app) : app_(app) {
        setWindowTitle(tr("Input Etch"));
        const auto *primary = QGuiApplication::primaryScreen();
        const auto screen = primary ? primary->availableGeometry() : QRect(0, 0, 1060, 830);
        resize(qBound(260, screen.width()-24, 1060), qBound(220, screen.height()-42, 830));
        auto *main = new QVBoxLayout(this);

        auto *header = new QHBoxLayout;
        status_ = new QLabel;
        status_->setWordWrap(true);
        status_->setTextFormat(Qt::PlainText);
        start_ = new CaptureButton(tr("Start"));
        start_->setMinimumWidth(fontMetrics().horizontalAdvance(tr("Stop")) + 24);
        connect(start_, &QPushButton::clicked, this, [this] {
            const bool starting = !snapshot_.value("capture_active").toBool();
            if (starting && config_.value("devices").toArray().isEmpty()) {
                QMessageBox error(QMessageBox::Warning, tr("Cannot start"), tr(
                    "No input devices selected. Select at least one keyboard or mouse in the Capture tab before starting."),
                    QMessageBox::Close, this);
                auto *go = error.addButton(tr("Go to Capture"), QMessageBox::ActionRole);
                error.setDefaultButton(go);
                error.exec();
                if (error.clickedButton() == go) {
                    tabs_->setCurrentIndex(0);
                    devices_->setFocus();
                }
                return;
            }
            if (starting) {
                inputetch_event(app_, 1);
                refresh();
                if (!deniedDevices().isEmpty()) {
                    tabs_->setCurrentIndex(0);
                    permissionMessage_ = tr("Permission needed. Request access to the selected devices before starting.");
                    permissionControls();
                    requestPermissions_->setFocus();
                    return;
                }
            }
            demo(0, false);
            inputetch_toggle(app_, starting);
            pending();
        });
        header->addWidget(status_, 1);
        about_ = new QPushButton(tr("About"));
        connect(about_, &QPushButton::clicked, this, &Settings::showAbout);
        header->addWidget(about_);
        header->addWidget(start_);
        main->addLayout(header);
        warning_ = new QLabel;
        warning_->setTextFormat(Qt::PlainText);
        warning_->setWordWrap(true);
        main->addWidget(warning_);
        preview_ = new Preview;
        preview_->resized = [this] { pending(); };
        auto *previewToggle = new QToolButton;
        previewToggle->setText(tr("Live preview"));
        previewToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        previewToggle->setCheckable(true);
        auto *previewPanel = new QWidget;
        auto *previewLayout = new QVBoxLayout(previewPanel);
        previewLayout->setContentsMargins(0, 0, 0, 0);
        previewLayout->addWidget(preview_);
        connect(previewToggle, &QToolButton::toggled, this, [this, previewToggle, previewPanel](bool visible) {
            previewToggle->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
            previewPanel->setVisible(visible);
            if (!visible) clearLocalInput();
        });
        previewToggle->setChecked(screen.height() >= 560);
        previewToggle->setArrowType(previewToggle->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        previewPanel->setVisible(previewToggle->isChecked());
        header->insertWidget(2, previewToggle);
        main->addWidget(previewPanel);
        const std::array<QString, 7> actions{tr("Left"), tr("Right"), tr("Middle"), tr("Scroll up"), tr("Scroll down"), tr("M4"), tr("M5")};
        tabs_ = new QTabWidget;
        main->addWidget(tabs_, 1);
        captureTab();
        keyboardTab();
        gridTab();
        appearanceTab(actions);
        outputsTab();

        auto *bottom = new QHBoxLayout;
        auto *reset = new QPushButton(tr("Reset preferences"));
        connect(reset, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, tr("Reset preferences"), tr("Restore the default Input Etch settings?")) == QMessageBox::Yes)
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
        qApp->installEventFilter(this);
        connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) clearLocalInput();
        });
        connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *window) {
            if (window != windowHandle()) clearLocalInput();
        });
        pending();
    }

    ~Settings() override {
        timer_.stop();
        qApp->removeEventFilter(this);
        preview_->resized = {};
        for (auto *child : findChildren<QObject *>())
            QObject::disconnect(child, nullptr, this, nullptr);
    }

    void smoke() {
        demo(17, true);
        demo(1000, true);
        QTimer::singleShot(80, this, [this] {demo(17, false); demo(1000, false); demo(1003, true);});
        for (int index = 0; index < tabs_->count(); ++index) {
            QTimer::singleShot(180 + index * 140, this, [this, index] {
                tabs_->setCurrentIndex(index);
                if (index == 2) applySmokePalette(qEnvironmentVariable("INPUTETCH_SMOKE_PALETTE_CHANGE"));
                QTimer::singleShot(30, this, [this, index] {
                    auto *page = static_cast<ResponsivePage *>(tabs_->widget(index));
                    const auto *screen = windowHandle()->screen();
                    if (page->horizontalScrollBar()->maximum() > 0
                        || (index == 1 && !diagram_->labelsFit())
                        || (screen && (width() > screen->availableGeometry().width()
                                    || height() > screen->availableGeometry().height()))) {
                        qWarning() << "UI smoke check failed on" << tabs_->tabText(index)
                            << "window" << size() << "viewport" << page->viewport()->size()
                            << "horizontal overflow" << page->horizontalScrollBar()->maximum();
                        QApplication::exit(2);
                    }
                    qInfo() << "UI smoke" << tabs_->tabText(index) << size() << "scale" << devicePixelRatioF()
                        << "font" << QFontInfo(font()).family() << QFontInfo(font()).pointSizeF()
                        << "style" << style()->objectName() << "canvas" << palette().base().color().name();
                });
            });
        }
        QTimer::singleShot(900, this, [this] {
            if (qEnvironmentVariableIsSet("INPUTETCH_SMOKE_PICKERS")) {
                const auto check = [](auto &picker) {
                    bool fits = false;
                    QTimer::singleShot(30, &picker, [&fits] {
                        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                        if (!dialog) { QApplication::exit(2); return; }
                        const auto room = dialog->screen()->availableGeometry().size();
                        fits = dialog->width() <= room.width() && dialog->height() <= room.height();
                        dialog->reject();
                    });
                    execPicker(picker);
                    if (!fits) {
                        qWarning() << "Picker exceeds the screen" << picker.windowTitle();
                        QApplication::exit(2);
                    }
                    return fits;
                };
                QColorDialog color(Qt::white, this);
                color.setWindowTitle(tr("Color picker"));
                color.setOption(QColorDialog::ShowAlphaChannel);
                if (!check(color)) return;
                QFontDialog font(QApplication::font(), this);
                font.setWindowTitle(tr("Label font"));
                if (!check(font)) return;
            }
            bool aboutFits = false;
            QTimer inspect;
            inspect.setSingleShot(true);
            connect(&inspect, &QTimer::timeout, this, [this, &aboutFits] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                const auto room = screen()->availableGeometry().size();
                aboutFits = dialog->windowTitle() == tr("About Input Etch")
                    && dialog->width() <= room.width() && dialog->height() <= room.height();
                dialog->reject();
            });
            inspect.start(30);
            about_->click();
            if (!aboutFits) {
                qWarning("About dialog failed to open or exceeded the screen");
                QApplication::exit(2);
            }
        });
    }
    static void applySmokePalette(const QString &scheme) {
        if (scheme.isEmpty()) return;
        std::array<const char *, 6> colors;
        if (scheme == "breeze-light")
            colors = {"#eff0f1", "#fcfcfc", "#eff0f1", "#232629", "#3daee9", "#232629"};
        else if (scheme == "breeze-dark")
            colors = {"#2a2e32", "#1b1e20", "#31363b", "#eff0f1", "#3daee9", "#232629"};
        else if (scheme == "gruvbox")
            colors = {"#282828", "#282828", "#3c3836", "#ebdbb2", "#d79921", "#282828"};
        else return;
        QPalette palette;
        palette.setColor(QPalette::Window, QColor(colors[0]));
        palette.setColor(QPalette::Base, QColor(colors[1]));
        palette.setColor(QPalette::Button, QColor(colors[2]));
        for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
            palette.setColor(role, QColor(colors[3]));
        palette.setColor(QPalette::Highlight, QColor(colors[4]));
        palette.setColor(QPalette::HighlightedText, QColor(colors[5]));
        QApplication::setPalette(palette);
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
    void hideEvent(QHideEvent *event) override {
        QWidget::hideEvent(event);
        clearLocalInput();
        pending();
    }

    void closeEvent(QCloseEvent *event) override {
        if (permissionBusy_) {
            event->ignore();
            return;
        }
        if (!quitting_ && config_.value("close_to_tray").toBool()
            && QSystemTrayIcon::isSystemTrayAvailable()) {
            if (!tray_) makeTray();
            tray_->show();
            hide();
            event->ignore();
            return;
        }
        if (tray_) tray_->hide();
        QWidget::closeEvent(event);
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        // On native platforms QWindow receives each spontaneous event before QWidget dispatch.
        // Listening there avoids counting the same event again as it propagates to parents.
        if (watched != windowHandle()) return false;
        const auto type = event->type();
        if (type == QEvent::WindowDeactivate) clearLocalInput();
        if (!event->spontaneous() || !isActiveWindow() || !isVisible()
            || snapshot_.value("capture_active").toBool() || !preview_->isVisible())
            return false;
        if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (const auto id = physical(key); id && !key->isAutoRepeat())
                localInput(id, type == QEvent::KeyPress);
        } else if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease
                   || type == QEvent::MouseButtonDblClick) {
            const auto button = static_cast<QMouseEvent *>(event)->button();
            const auto id = button == Qt::LeftButton ? 1000 : button == Qt::RightButton ? 1001
                : button == Qt::MiddleButton ? 1002 : button == Qt::BackButton ? 1005
                : button == Qt::ForwardButton ? 1006 : 0;
            if (id) localInput(id, type != QEvent::MouseButtonRelease);
        } else if (type == QEvent::Wheel) {
            const auto *wheel = static_cast<QWheelEvent *>(event);
            const auto delta = wheel->angleDelta().isNull() ? wheel->pixelDelta().y() : wheel->angleDelta().y();
            if (delta) localInput(delta > 0 ? 1003 : 1004, true);
        }
        return false;
    }

private:
    using Sync = std::function<void(const QJsonValue &)>;
    void pending() { timer_.start(0); }
    void demo(int id, bool down) { inputetch_demo(app_, uint16_t(id), down); pending(); }
    void localInput(int id, bool down) {
        localInputSeen_ = true;
        demo(id, down);
    }
    void clearLocalInput() {
        if (std::exchange(localInputSeen_, false)) demo(0, false);
    }

    void showAbout() {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("About Input Etch"));
        dialog.setWindowIcon(windowIcon());
        auto *layout = new QVBoxLayout(&dialog);

        auto *header = new QHBoxLayout;
        auto *logo = new QLabel;
        logo->setPixmap(windowIcon().pixmap(QSize(56, 56), dialog.devicePixelRatioF()));
        header->addWidget(logo);
        auto *heading = new QLabel(tr("%1  ·  %2").arg(
            QApplication::applicationDisplayName(), QApplication::applicationVersion()));
        heading->setTextFormat(Qt::PlainText);
        heading->setWordWrap(true);
        auto font = heading->font();
        font.setBold(true);
        if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() + 1);
        heading->setFont(font);
        header->addWidget(heading, 1);
        layout->addLayout(header);

        auto *details = new QTextBrowser;
        details->setAccessibleName(tr("About Input Etch details"));
        details->setOpenExternalLinks(true);
        details->document()->setDefaultStyleSheet(QStringLiteral("a { color: %1; }")
            .arg(details->palette().link().color().name()));
        details->setHtml(tr(R"(
            <p>A lightweight keyboard and mouse input visualizer for Linux.</p>
            <p><b>Features</b><br>
            Selected-input overlays for the desktop and OBS Browser Source, live preview,
            magnetic key layout editing, and customizable colors and animations.</p>
            <p><b>Development</b><br>
            <a href="https://github.com/alsiniz">alsiniz</a> (project creator and maintainer),
            with implementation and troubleshooting assistance from
            <a href="https://openai.com/">OpenAI ChatGPT</a>.</p>
            <p><b>Open-source components</b></p>
            <ul>
                <li><a href="https://www.qt.io/">Qt %1</a> for settings and Linux desktop integration.</li>
                <li><a href="https://github.com/linebender/resvg">resvg</a> for vector rendering.</li>
                <li><a href="https://github.com/tokio-rs/axum">Axum</a> for the local OBS server.</li>
                <li><a href="https://dejavu-fonts.github.io/">DejaVu Sans</a> for overlay labels.</li>
            </ul>
            <p>Input Etch is shared under the <a href="https://github.com/alsiniz/Input-Etch/blob/main/LICENSE"><b>GNU GPL v3.0 only</b></a>.
            Upstream components keep their own licenses.</p>
            <p><b>Keep your OBS Browser Source URL private.</b> It contains the access token
            for your local overlay.</p>
        )").arg(QString::fromLatin1(qVersion())));
        layout->addWidget(details, 1);

        auto *support = new QPushButton(tr("Support on Ko-fi"));
        support->setToolTip(tr("Opens the project's Ko-fi page in your default browser"));
        connect(support, &QPushButton::clicked, &dialog, [] {
            QDesktopServices::openUrl(QUrl(QStringLiteral("https://ko-fi.com/alsiniz")));
        });
        layout->addWidget(support, 0, Qt::AlignHCenter);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);

        dialog.ensurePolished();
        const auto metrics = dialog.fontMetrics();
        const auto room = screen()->availableGeometry().size() - QSize(16, 48);
        dialog.resize(QSize(metrics.horizontalAdvance(QLatin1Char('0')) * 72, metrics.lineSpacing() * 32)
            .expandedTo(dialog.minimumSizeHint()).boundedTo(room));
        dialog.exec();
    }

    void makeTray() {
        tray_ = new QSystemTrayIcon(QApplication::windowIcon(), this);
        tray_->setToolTip(tr("Input Etch"));
        auto *menu = new QMenu(this);
        const auto restore = [this] {
            showNormal();
            raise();
            activateWindow();
        };
        menu->addAction(tr("Open Input Etch"), this, restore);
        menu->addAction(tr("Quit"), this, [this] {
            if (permissionBusy_) return;
            quitting_ = true;
            tray_->hide();
            qApp->quit();
        });
        tray_->setContextMenu(menu);
        connect(tray_, &QSystemTrayIcon::activated, this, [restore](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) restore();
        });
    }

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

    ResponsivePage *tab(const QString &name) {
        auto *page = new ResponsivePage;
        tabs_->addTab(page, name);
        return page;
    }

    static QFormLayout *formFor(QGroupBox *body) {
        auto *form = new QFormLayout(body);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFormAlignment(Qt::AlignTop | Qt::AlignLeft);
        return form;
    }

    static QFormLayout *group(ResponsivePage *page, const QString &name, bool fullWidth = false) {
        auto *body = new QGroupBox(name);
        auto *form = formFor(body);
        page->addSection(body, fullWidth);
        return form;
    }

    static QVBoxLayout *column(ResponsivePage *page) {
        auto *body = new QWidget;
        auto *stack = new QVBoxLayout(body);
        stack->setContentsMargins(0, 0, 0, 0);
        stack->setAlignment(Qt::AlignTop);
        page->addSection(body);
        return stack;
    }

    static QFormLayout *group(QVBoxLayout *stack, const QString &name) {
        auto *body = new QGroupBox(name);
        auto *form = formFor(body);
        stack->addWidget(body);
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
    QLineEdit *colorControl(QFormLayout *form, const QString &label,
        std::function<QString()> get, std::function<void(const QString &)> store) {
        auto *value = new QLineEdit;
        value->setAccessibleName(label);
        value->setMaxLength(7);
        value->setPlaceholderText(tr("rrggbb"));
        value->setMinimumWidth(value->fontMetrics().horizontalAdvance("#000000") + 16);
        auto *pick = new QPushButton(tr("Choose…"));
        pick->setAccessibleName(tr("Choose %1").arg(label));
        auto *row = new QHBoxLayout;
        row->addWidget(value, 1);
        row->addWidget(pick);
        form->addRow(label, row);
        connect(value, &QLineEdit::textEdited, this, [store](const QString &text) {
            static const QRegularExpression hex(QStringLiteral("^#?([0-9a-fA-F]{6})$"));
            const auto match = hex.match(text);
            if (match.hasMatch()) store("#" + match.captured(1).toLower() + "FF");
        });
        connect(value, &QLineEdit::editingFinished, this, [value, get] {
            value->setText(get().mid(1, 6));
        });
        connect(pick, &QPushButton::clicked, this, [this, get, store, label] {
            const auto old = get();
            QColorDialog dialog(rgba(old), this);
            dialog.setWindowTitle(label);
            dialog.setOption(QColorDialog::ShowAlphaChannel);
            connect(&dialog, &QColorDialog::currentColorChanged, this, [store](const QColor &chosen) {
                if (chosen.isValid())
                    store(chosen.name(QColor::HexRgb) + QString("%1").arg(chosen.alpha(), 2, 16, QLatin1Char('0')));
            });
            if (execPicker(dialog) != QDialog::Accepted) store(old);
        });
        return value;
    }

    static void syncColor(QLineEdit *field, const QString &color) {
        if (!field->hasFocus()) field->setText(color.mid(1, 6));
    }

    void color(QFormLayout *form, const QString &key, const QString &label) {
        auto *field = colorControl(form, label,
            [this, key] {return config_.value(key).toString();},
            [this, key](const QString &hex) {set(key, hex);});
        fields_.insert(key, [field](const QJsonValue &v) {syncColor(field, v.toString());});
    }

    void activePalette(QVBoxLayout *stack) {
        auto *form = group(stack, tr("Active fill mode"));
        auto *mode = new QComboBox;
        mode->setAccessibleName(tr("Active fill mode"));
        mode->addItems({tr("Fixed"), tr("Randomized")});
        form->addRow(mode);
        connect(mode, &QComboBox::activated, this, [this](int i) {set("randomize_fill", i == 1);});
        auto *palettePanel = new QWidget;
        auto *paletteForm = new QFormLayout(palettePanel);
        paletteForm->setContentsMargins(0, 0, 0, 0);
        paletteForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
        paletteForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        std::array<QLineEdit *, 5> entries{};
        for (int i = 0; i < int(entries.size()); ++i) {
            entries[i] = colorControl(paletteForm, tr("Color %1").arg(i + 1),
                [this, i] {return config_.value("active_palette").toArray().at(i).toString();},
                [this, i](const QString &hex) {
                    auto colors = config_.value("active_palette").toArray();
                    if (i < colors.size()) { colors.replace(i, hex); set("active_palette", colors); }
                });
        }
        auto *buttons = new FlowLayout;
        auto *add = new QPushButton(tr("Add color"));
        auto *remove = new QPushButton(tr("Remove last color"));
        buttons->addWidget(add);
        buttons->addWidget(remove);
        paletteForm->addRow(buttons);
        form->addRow(palettePanel);
        connect(add, &QPushButton::clicked, this, [this] {
            auto colors = config_.value("active_palette").toArray();
            if (colors.size() < 5) { colors.append(config_.value("active_fill")); set("active_palette", colors); }
        });
        connect(remove, &QPushButton::clicked, this, [this] {
            auto colors = config_.value("active_palette").toArray();
            if (colors.size() > 2) { colors.removeLast(); set("active_palette", colors); }
        });
        fields_.insert("randomize_fill", [mode, palettePanel](const QJsonValue &v) {
            mode->setCurrentIndex(v.toBool() ? 1 : 0);
            palettePanel->setVisible(v.toBool());
        });
        fields_.insert("active_palette", [entries, paletteForm, add, remove](const QJsonValue &v) {
            const auto colors = v.toArray();
            for (int i = 0; i < int(entries.size()); ++i) {
                // Keep the label, entry and picker together when the row is hidden.
                paletteForm->setRowVisible(i, i < colors.size());
                if (i < colors.size()) syncColor(entries[i], colors.at(i).toString());
            }
            add->setEnabled(colors.size() < 5);
            remove->setEnabled(colors.size() > 2);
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

    static QString hostTool(const QString &name) {
        // Do not elevate any program from the AppImage, PATH or a writable directory.
        for (const auto &dir : {QStringLiteral("/usr/bin/"), QStringLiteral("/bin/")}) {
            const auto path = dir + name;
            const QFileInfo info(path);
            if (info.isFile() && info.isExecutable() && info.ownerId() == 0
                && !(info.permissions() & (QFileDevice::WriteGroup | QFileDevice::WriteOther)))
                return path;
        }
        return {};
    }

    QJsonArray deniedDevices() const {
        QJsonArray denied;
        const auto selected = config_.value("devices").toArray();
        for (const auto &value : snapshot_.value("devices").toArray()) {
            const auto device = value.toObject();
            if (selected.contains(device.value("id")) && !device.value("readable").toBool())
                denied.append(device);
        }
        return denied;
    }

    void permissionControls() {
        const bool capture = snapshot_.value("capture_active").toBool();
        const auto session = snapshot_.value("session").toInt();
        const bool available = !permissionBusy_ && !capture && session != 2 && session != 3;
        const auto count = deniedDevices().size();
        requestPermissions_->setEnabled(available && count > 0);
        revokePermissions_->setEnabled(available && !permissionGrants_.isEmpty());
        devices_->setEnabled(!permissionBusy_);
        start_->setEnabled(!permissionBusy_ && (capture || (session != 2 && session != 3)));
        permissionStatus_->setText(!permissionMessage_.isEmpty() ? permissionMessage_
            : count > 0 ? tr("%1 selected device(s) need permission.").arg(count)
            : tr("No selected devices are waiting for permission."));
    }

    using PermissionResult = std::function<void(bool, QString)>;
    void permissionCommand(const QString &program, const QStringList &args, bool privileged,
                           PermissionResult result) {
        auto *process = new QProcess(this);
        auto env = QProcessEnvironment::systemEnvironment();
        for (const auto &name : {"LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"})
            env.remove(QString::fromLatin1(name));
        env.insert("LC_ALL", "C");
        process->setProcessEnvironment(env);
        process->setStandardInputFile(QProcess::nullDevice());
        connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [process, result](int code, QProcess::ExitStatus status) {
                const bool ok = code == 0 && status == QProcess::NormalExit;
                const auto output = QString::fromLocal8Bit(ok ? process->readAllStandardOutput()
                    : process->readAllStandardError()).trimmed().left(4096);
                process->deleteLater();
                result(ok, output);
            });
        connect(process, &QProcess::errorOccurred, this, [process, result](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            const auto message = process->errorString();
            process->deleteLater();
            result(false, message);
        });
        if (!privileged)
            QTimer::singleShot(5000, process, [process] {
                if (process->state() != QProcess::NotRunning) process->kill();
            });
        process->start(program, args);
    }

    void finishPermissions(const QString &message) {
        permissionQueue_.clear();
        permissionBusy_ = false;
        permissionMessage_ = message;
        inputetch_event(app_, 1);
        refresh();
        permissionControls();
        pending();
    }

    void nextPermission() {
        if (permissionQueue_.isEmpty()) {
            finishPermissions(permissionRevoke_
                ? tr("Revocation finished. Review device access before starting.")
                : tr("Permission request finished. Review device access, then click Start."));
            return;
        }
        const auto device = permissionQueue_.takeFirst();
        if (!device->current()) {
            finishPermissions(tr("A device was disconnected or replaced. Refresh and try again."));
            return;
        }
        permissionMessage_ = tr("Checking access for %1…").arg(device->name);
        permissionControls();
        const auto uid = QString::number(::getuid());
        permissionCommand(getfacl_, {"-a", "-c", "-n", "-E", "--", device->target()}, false,
            [this, device, uid](bool ok, const QString &output) {
                if (!ok || !device->current()) {
                    finishPermissions(tr("Could not inspect %1. %2").arg(device->name, output.left(250)));
                    return;
                }
                const auto acl = parsePermissionAcl(output);
                const auto grant = permissionGrant(acl, uid);
                if ((!permissionRevoke_ && grant.isEmpty())
                    || (permissionRevoke_ && !permissionCanRevoke(acl, uid))) {
                    finishPermissions(tr("Existing access rules for %1 cannot be safely changed here. Use device access help.").arg(device->name));
                    return;
                }
                permissionMessage_ = tr("Waiting for administrator authentication for %1…").arg(device->name);
                permissionControls();
                const QStringList args{ "--disable-internal-agent", setfacl_, "--no-mask",
                    permissionRevoke_ ? "--remove" : "--modify",
                    permissionRevoke_ ? "u:" + uid : grant, "--", device->target() };
                permissionCommand(pkexec_, args, true, [this, device](bool success, const QString &error) {
                    if (!success) {
                        finishPermissions(tr("Authentication cancelled, denied, or permission change failed for %1. %2")
                            .arg(device->name, error.left(250)));
                        return;
                    }
                    if (permissionRevoke_) permissionGrants_.removeAll(device);
                    else permissionGrants_.append(device);
                    if (!device->current()) {
                        finishPermissions(tr("Device changed during authentication. Refresh device access."));
                        return;
                    }
                    if (!permissionRevoke_ && ::access(QFile::encodeName(device->path).constData(), R_OK) != 0) {
                        finishPermissions(tr("Read access to %1 is still blocked by host policy. You may revoke the ACL or use device access help.").arg(device->name));
                        return;
                    }
                    nextPermission();
                });
            });
    }

    void changePermissions(bool revoke) {
        if (permissionBusy_ || snapshot_.value("capture_active").toBool()) return;
        inputetch_event(app_, 1);
        refresh();
        const auto session = snapshot_.value("session").toInt();
        if (session == 2 || session == 3) return;
        if (::getuid() == 0) {
            finishPermissions(tr("Run Input Etch as your regular desktop user, not root."));
            return;
        }
        pkexec_ = hostTool("pkexec");
        getfacl_ = hostTool("getfacl");
        setfacl_ = hostTool("setfacl");
        if (pkexec_.isEmpty() || getfacl_.isEmpty() || setfacl_.isEmpty()) {
            finishPermissions(tr("Host Polkit or ACL tools are missing. Install pkexec and the acl package or use device access help."));
            return;
        }
        QList<std::shared_ptr<PermissionDevice>> targets;
        if (revoke) {
            // Disconnected devices must never be replaced by their newly assigned eventN.
            for (const auto &device : std::as_const(permissionGrants_))
                if (device->current()) targets.append(device);
            permissionGrants_ = targets;
        } else {
            for (const auto &value : deniedDevices()) {
                const auto device = PermissionDevice::pin(value.toObject());
                if (!device) {
                    finishPermissions(tr("Could not verify a selected input device. Refresh and try again."));
                    return;
                }
                targets.append(device);
            }
        }
        if (targets.isEmpty()) {
            finishPermissions(tr("No connected devices require this permission change."));
            return;
        }
        const auto question = revoke
            ? tr("Remove the read ACL entries added by Input Etch during this run? Other existing access may remain.")
            : tr("Grant your account read access to %1 selected input device(s)? Other applications running as your account could also read their events. Access may remain until revoked, disconnected or rebooted. Administrator authentication is required.").arg(targets.size());
        if (QMessageBox::question(this, tr("Input device permissions"), question) != QMessageBox::Yes) return;
        permissionQueue_ = targets;
        permissionRevoke_ = revoke;
        permissionBusy_ = true;
        permissionControls();
        nextPermission();
    }

    void captureTab() {
        auto *page = tab(tr("Capture"));
        auto *form = group(page, tr("Input devices"));
        form->addRow(note(tr("Start opens the devices you select. Pause before entering passwords or other private information. Input Etch cannot identify secure fields. Only selected controls appear in the overlay or go to OBS.")));
        session_ = note({});
        form->addRow(session_);
        devices_ = new QListWidget;
        devices_->setMinimumHeight(135);
        devices_->setAccessibleName(tr("Select input devices"));
        devices_->setTextElideMode(Qt::ElideMiddle);
        form->addRow(devices_);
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
                tr("Select your devices and use Request permissions while capture is stopped. Polkit requests administrator authentication. If host policy blocks this, the README explains manual grants and revocation. Run Input Etch as your regular user."));
        });
        row->addWidget(refresh);
        row->addWidget(help);
        row->addStretch();
        form->addRow(row);
        form = group(page, tr("Input capture permissions"));
        permissionStatus_ = note({});
        permissionStatus_->setTextFormat(Qt::PlainText);
        form->addRow(permissionStatus_);
        requestPermissions_ = new QPushButton(QIcon::fromTheme("dialog-password"), tr("Request permissions"));
        revokePermissions_ = new QPushButton(tr("Revoke permissions"));
        connect(requestPermissions_, &QPushButton::clicked, this, [this] { changePermissions(false); });
        connect(revokePermissions_, &QPushButton::clicked, this, [this] { changePermissions(true); });
        form->addRow(requestPermissions_);
        form->addRow(revokePermissions_);
        form->addRow(note(tr("Read access applies to your account, not just Input Etch. Revoke grants before quitting if you no longer need them.")));
        auto *settings = column(page);
        form = group(settings, tr("Window"));
        checkbox(form, "close_to_tray", tr("Close to system tray"));
        form->addRow(note(tr("While stopped, the preview responds to keyboard and mouse input when this window has focus.")));
        form = group(settings, tr("Mouse side buttons"));
        number(form, "side_back", tr("M4 evdev button code (0 for automatic)"), 0, 287);
        number(form, "side_forward", tr("M5 evdev button code (0 for automatic)"), 0, 287);
    }

    void keyboardTab() {
        auto *page = tab(tr("Keyboard"));
        auto *form = group(page, tr("Physical keyboard"), true);
        checkbox(form, "keyboard", tr("Show keyboard"));
        choice(form, "key_layout", tr("Physical keyboard"), {tr("US ANSI"), tr("ISO")});
        diagram_ = new KeyboardDiagram;
        diagram_->choose = [this](int id) {selectKey(id); toggleKey(id);};
        form->addRow(diagram_);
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

        form = group(page, tr("Key selection"));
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
        form = group(page, tr("Selected key"));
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
        form->addRow(tr("Width of current key"), width);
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

        form->addRow(note(tr("Key identification uses physical device codes.")));
    }

    void gridTab() {
        auto *page = tab(tr("Custom Grid"));
        auto *form = group(page, tr("Overlay layout"), true);
        auto *modes = new FlowLayout;
        auto *buttons = new QButtonGroup(this);
        const QStringList labels{tr("Compact"), tr("Physical positions"), tr("Custom grid")};
        for (int i = 0; i < labels.size(); ++i) {
            auto *mode = new QRadioButton(labels[i]);
            buttons->addButton(mode, i);
            modes->addWidget(mode);
        }
        connect(buttons, &QButtonGroup::idClicked, this, [this](int id) {set("layout_mode", id);});
        layoutModes_ = buttons;
        form->addRow(modes);
        form->addRow(note(tr("Drag keys to arrange them, or select one and use the arrow keys. Drag empty space to pan and scroll to zoom. Editing switches to Custom grid.")));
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
            if (!config_.value("custom_layout").toBool()) set("layout_mode", 2);
        };
        form->addRow(editor_);
        auto *reset = new QPushButton(tr("Reset grid positions"));
        connect(reset, &QPushButton::clicked, this, [this] {
            editor_->resetView();
            set("reset_layout", QJsonValue());
        });
        auto *tools = new FlowLayout;
        auto *fit = new QPushButton(tr("Fit grid"));
        connect(fit, &QPushButton::clicked, editor_, &KeyboardDiagram::resetView);
        tools->addWidget(fit);
        tools->addWidget(reset);
        form->addRow(tools);
    }

    void appearanceTab(const std::array<QString, 7> &actions) {
        auto *page = tab(tr("Appearance"));
        auto *geometryColumn = column(page);
        auto *colorsColumn = column(page);
        auto *form = group(geometryColumn, tr("Mouse and arrangement"));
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
        auto *geometry = group(geometryColumn, tr("Keycaps and labels"));
        number(geometry, "key_size", tr("Key size"), 24, 72, " px");
        number(geometry, "key_spacing", tr("Key spacing"), 0, 24, " px");
        number(geometry, "key_radius", tr("Key corner radius"), 0, 36, " px");
        number(geometry, "outline", tr("Outline thickness"), 0, 12, " px");
        font_ = new QPushButton;
        geometry->addRow(tr("Label font"), font_);
        connect(font_, &QPushButton::clicked, this, [this] {
            QFont old(config_.value("font_family").toString());
            old.setStyleName(config_.value("font_style").toString());
            QFontDialog dialog(old, this);
            dialog.setWindowTitle(tr("Label font"));
            if (execPicker(dialog) == QDialog::Accepted) {
                const auto picked = dialog.selectedFont();
                set("font_family", picked.family());
                set("font_style", picked.styleName());
            }
        });
        number(geometry, "font_size", tr("Font size"), 8, 42, " px");
        auto *fills = group(colorsColumn, tr("Colors"));
        color(fills, "inactive_fill", tr("Inactive fill"));
        color(fills, "inactive_stroke", tr("Inactive outline"));
        color(fills, "inactive_text", tr("Inactive key text"));
        color(fills, "active_fill", tr("Active fill"));
        color(fills, "active_stroke", tr("Active outline"));
        color(fills, "active_text", tr("Active key text"));
        color(fills, "background", tr("Overlay background"));
        auto *motion = group(colorsColumn, tr("Animation"));
        number(motion, "key_fade", tr("Keyboard fade"), 0, 2000, " ms", true);
        number(motion, "mouse_fade", tr("Mouse fade"), 0, 2000, " ms", true);
        number(motion, "scroll_hold", tr("Scroll pulse hold"), 0, 500, " ms", true);

        activePalette(colorsColumn);
    }

    void outputsTab() {
        auto *page = tab(tr("Outputs"));
        auto *form = group(page, tr("Desktop overlay"));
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

        form = group(page, tr("OBS Browser Source"));
        checkbox(form, "obs", tr("Enable OBS Browser Source"));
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
        start_->setCapturing(capture);
        if (capture != previous.value("capture_active").toBool()) clearLocalInput();
        if (tray_ && !config_.value("close_to_tray").toBool()) tray_->hide();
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

        permissionControls();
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
            if (positions != previous.value("keyboard_layout")
                || labels != previous.value("config").toObject().value("labels").toObject()) {
                QVector<KeyCap> keys;
                for (const auto &value : positions.toArray()) {
                    const auto key = value.toObject();
                    const auto id = key.value("id").toInt();
                    keys.append(keyCap(key, labels.value(QString::number(id)).toString(keyNames_.value(id))));
                }
                editor_->setKeys(std::move(keys));
            }
            const auto gap = config_.value("key_spacing").toDouble();
            editor_->setSpacingFraction(gap / qMax(1., gap + config_.value("key_size").toDouble()));
            layoutModes_->button(custom ? 2 : config_.value("physical").toBool() ? 1 : 0)->setChecked(true);
            syncLabel();
        }
    }

    App *app_;
    QTimer timer_;
    QJsonObject snapshot_, config_;
    bool permissionBusy_ = false, permissionRevoke_ = false;
    QString permissionMessage_, pkexec_, getfacl_, setfacl_;
    QList<std::shared_ptr<PermissionDevice>> permissionQueue_, permissionGrants_;
    QLabel *permissionStatus_{};
    QPushButton *requestPermissions_{}, *revokePermissions_{};
    QHash<QString, Sync> fields_;
    std::array<QSocketNotifier *, 3> notifiers_{};
    std::array<QCheckBox *, 7> mouseActions_{};
    uint64_t uiRevision_ = 0;
    bool screenConnected_ = false, quitting_ = false, localInputSeen_ = false;
    QSystemTrayIcon *tray_{};
    QLabel *status_{}, *warning_{}, *session_{}, *overlay_{}, *obs_{}, *dimensions_{};
    CaptureButton *start_{};
    QPushButton *about_{}, *copy_{}, *font_{};
    QTabWidget *tabs_{};
    Preview *preview_{};
    KeyboardDiagram *diagram_{}, *editor_{};
    QButtonGroup *layoutModes_{};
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
        QApplication::setApplicationName("inputetch");
        QApplication::setApplicationDisplayName("Input Etch");
        QApplication::setApplicationVersion(QStringLiteral(INPUTETCH_VERSION));
        QApplication::setOrganizationName("Input Etch");
        QApplication::setDesktopFileName("io.github.alsiniz.InputEtch");
        const bool smoke = qt.arguments().contains("--smoke-test");
        if (smoke) {
            Settings::applySmokePalette(qEnvironmentVariable("INPUTETCH_SMOKE_PALETTE"));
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
        QIcon icon;
        for (const int size : {22, 32, 48, 64, 128}) {
            QImage image(size, size, QImage::Format_RGBA8888_Premultiplied);
            if (inputetch_icon(image.bits(), uint32_t(size))) icon.addPixmap(QPixmap::fromImage(image));
        }
        QApplication::setWindowIcon(icon);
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
