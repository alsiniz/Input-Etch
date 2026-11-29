#include <QtWidgets>
#include <QtDBus>
#include <array>
#include <cmath>
#include <functional>
#include <memory>

extern "C" {
struct App;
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
        setMinimumHeight(154);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(tr("Overlay preview. Focus here to test selected keyboard controls."));
    }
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

class KeyboardDiagram final : public QWidget {
public:
    QJsonArray catalog;
    QSet<int> selected;
    std::function<void(int)> toggle;

    KeyboardDiagram() {
        setMinimumHeight(148);
        setAccessibleName(tr("Keyboard diagram. A searchable list is available below."));
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        for (const auto &key : catalog) {
            const auto entry = key.toObject();
            const auto position = entry.value("position").toObject();
            if (position.isEmpty()) continue;
            QStyleOptionButton option;
            option.initFrom(this);
            option.rect = area(position);
            option.text = fontMetrics().elidedText(entry.value("name").toString(), Qt::ElideRight, option.rect.width()-4);
            option.state |= selected.contains(entry.value("id").toInt()) ? QStyle::State_On : QStyle::State_Off;
            style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        }
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
        for (const auto &key : catalog) {
            const auto entry = key.toObject();
            const auto position = entry.value("position").toObject();
            if (!position.isEmpty() && area(position).contains(event->position().toPoint())) {
                toggle(entry.value("id").toInt());
                return;
            }
        }
    }
private:
    QRect area(const QJsonObject &p) const {
        const auto step = std::min(width()/23.5, height()/6.5);
        return QRectF(p.value("x").toDouble()*step, p.value("y").toDouble()*step,
                      p.value("w").toDouble()*step-2, p.value("h").toDouble()*step-2).toAlignedRect();
    }
};

class Settings final : public QWidget {
public:
    explicit Settings(App *app) : app_(app) {
        setWindowTitle(tr("InputEtch"));
        resize(900, 760);
        setMinimumSize(680, 540);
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
        main->addWidget(preview_);
        auto *test = new QHBoxLayout;
        test->addWidget(new QLabel(tr("Preview mouse")));
        const std::array<QString, 7> actions{tr("Left"), tr("Right"), tr("Middle"), tr("Scroll up"), tr("Scroll down"), tr("M4"), tr("M5")};
        for (int i = 0; i < int(actions.size()); ++i) {
            auto *button = new QPushButton(actions[i]);
            connect(button, &QPushButton::pressed, this, [this, i] { demo(1000+i, true); });
            connect(button, &QPushButton::released, this, [this, i] { demo(1000+i, false); });
            test->addWidget(button);
        }
        test->addStretch();
        main->addLayout(test);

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
        QTimer::singleShot(250, this, [this] {tabs_->setCurrentIndex(1);});
        QTimer::singleShot(350, this, [this] {tabs_->setCurrentIndex(2);});
        QTimer::singleShot(450, this, [this] {tabs_->setCurrentIndex(3);});
    }
protected:
    void showEvent(QShowEvent *event) override { QWidget::showEvent(event); pending(); }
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
        auto *physicalChoice = new QComboBox;
        physicalChoice->addItems({tr("Compact"), tr("Physical positions")});
        form->addRow(tr("Keycap arrangement"), physicalChoice);
        connect(physicalChoice, &QComboBox::currentIndexChanged, this, [this](int i) {set("physical", i == 1);});
        fields_.insert("physical", [physicalChoice](const QJsonValue &v) {
            const QSignalBlocker guard(physicalChoice);
            physicalChoice->setCurrentIndex(v.toBool() ? 1 : 0);
        });
        diagram_ = new KeyboardDiagram;
        diagram_->toggle = [this](int id) {toggleKey(id);};
        form->addRow(diagram_);
        auto *presets = new QHBoxLayout;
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
            for (const auto &key : diagram_->catalog) all.append(key.toObject().value("id"));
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
        form->addRow(note(tr("The overlay uses physical device codes. Your compositor's key remaps and composed text may differ.")));
    }

    void appearanceTab(const std::array<QString, 7> &actions) {
        auto *form = tab(tr("Appearance"));
        checkbox(form, "mouse", tr("Show mouse"));
        choice(form, "mouse_design", tr("Mouse design"), {tr("Minimal"), tr("Ergonomic"), tr("Gaming")});
        auto *mouseActions = new QHBoxLayout;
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
        auto *controls = new QHBoxLayout;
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
    void syncLabel() {
        const auto *item = keyList_->currentItem();
        label_->setEnabled(item != nullptr);
        if (item && !label_->hasFocus()) {
            const auto number = QString::number(item->data(Qt::UserRole).toInt());
            label_->setText(config_.value("labels").toObject().value(number).toString());
        }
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
            if (catalog != diagram_->catalog) {
                diagram_->catalog = catalog;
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
    QLabel *status_{}, *warning_{}, *session_{}, *overlay_{}, *obs_{}, *dimensions_{};
    QPushButton *start_{}, *copy_{}, *font_{};
    QTabWidget *tabs_{};
    Preview *preview_{};
    KeyboardDiagram *diagram_{};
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
        const auto icon = qEnvironmentVariable("INPUTETCH_ICON");
        if (!icon.isEmpty()) QApplication::setWindowIcon(QIcon(icon));
        std::unique_ptr<App, decltype(&inputetch_destroy)> app(inputetch_create(), &inputetch_destroy);
        if (!app) return 1;
        Settings settings(app.get());
        settings.show();
        if (qt.arguments().contains("--smoke-test")) {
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
