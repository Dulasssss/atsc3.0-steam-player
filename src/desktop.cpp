#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMimeData>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QProcess>
#include <QPushButton>
#include <QShortcut>
#include <QSlider>
#include <QSplitter>
#include <QTimer>
#include <optional>
#include <utility>
#include <QVBoxLayout>

#include <mpv/client.h>
#include <mpv/render_gl.h>
#include <algorithm>
#include <functional>
#include <fcntl.h>
#include <unistd.h>

namespace {

class VideoSurface final : public QOpenGLWidget {
public:
    explicit VideoSurface(QWidget* parent) : QOpenGLWidget(parent), player_(mpv_create()) {
        setMinimumSize(480, 280);
        if (!player_) return;
        mpv_set_option_string(player_, "vo", "libmpv");
        mpv_set_option_string(player_, "hwdec", "no");
        mpv_set_option_string(player_, "config", "no");
        mpv_set_option_string(player_, "cache", "yes");
        mpv_set_option_string(player_, "cache-secs", "2");
        mpv_set_option_string(player_, "demuxer-readahead-secs", "3");
        mpv_set_option_string(player_, "demuxer-max-bytes", "33554432");
        mpv_set_option_string(player_, "demuxer-max-back-bytes", "0");
        mpv_set_option_string(player_, "demuxer-lavf-format", "mov");
        mpv_set_option_string(player_, "keep-open", "yes");
        if (mpv_initialize(player_) < 0) {
            mpv_terminate_destroy(player_);
            player_ = nullptr;
            return;
        }
        mpv_set_wakeup_callback(player_, [](void* user) {
            auto* surface = static_cast<VideoSurface*>(user);
            QMetaObject::invokeMethod(surface, [surface] { surface->readEvents(); }, Qt::QueuedConnection);
        }, this);
        mpv_observe_property(player_, 2, "pause", MPV_FORMAT_FLAG);
        mpv_observe_property(player_, 3, "eof-reached", MPV_FORMAT_FLAG);
        mpv_observe_property(player_, 4, "time-pos", MPV_FORMAT_DOUBLE);
        mpv_observe_property(player_, 5, "audio-codec", MPV_FORMAT_STRING);
        mpv_observe_property(player_, 6, "volume", MPV_FORMAT_DOUBLE);
    }

    ~VideoSurface() override {
        if (player_) mpv_set_wakeup_callback(player_, nullptr, nullptr);
        if (render_) {
            mpv_render_context_set_update_callback(render_, nullptr, nullptr);
            makeCurrent();
            mpv_render_context_free(render_);
            doneCurrent();
        }
        if (player_) mpv_terminate_destroy(player_);
    }

    bool available() const { return render_ != nullptr; }

    bool load(int readFd) {
        if (!player_) return false;
        const QByteArray input = "fdclose://" + QByteArray::number(readFd);
        const char* args[]{"loadfile", input.constData(), "replace", nullptr};
        flag("pause", false);
        firstFrame_ = false;
        loaded_ = false;
        return mpv_command_async(player_, 1, args) >= 0;
    }

    void stop() {
        if (player_) {
            const char* args[]{"stop", nullptr};
            mpv_command_async(player_, 0, args);
        }
    }

    void setPaused(bool paused) { flag("pause", paused); }
    void setVolume(int percent) {
        int64_t volume = percent;
        if (player_) mpv_set_property_async(player_, 0, "volume", MPV_FORMAT_INT64, &volume);
    }

    std::function<void()> videoLoaded;
    std::function<void()> firstFrame;
    std::function<void(QString)> mediaError;
    std::function<void(bool)> pauseChanged;
    std::function<void()> mediaFinished;
    std::function<void(int)> timeChanged;
    std::function<void(bool)> audioChanged;
    std::function<void(double)> volumeChanged;

protected:
    void initializeGL() override {
        if (!player_) return;
        mpv_opengl_init_params opengl{};
        opengl.get_proc_address = [](void*, const char* name) -> void* {
            return reinterpret_cast<void*>(QOpenGLContext::currentContext()->getProcAddress(QByteArray(name)));
        };
        mpv_render_param params[] = {
            {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
            {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &opengl},
            {MPV_RENDER_PARAM_INVALID, nullptr},
        };
        if (mpv_render_context_create(&render_, player_, params) < 0) return;
        mpv_render_context_set_update_callback(render_, [](void* user) {
            auto* surface = static_cast<VideoSurface*>(user);
            QMetaObject::invokeMethod(surface, [surface] {
                if (surface->render_ && (mpv_render_context_update(surface->render_) & MPV_RENDER_UPDATE_FRAME)) {
                    surface->newFrame_ = true;
                    surface->update();
                }
            }, Qt::QueuedConnection);
        }, this);
    }

    void paintGL() override {
        if (!render_) {
            auto* gl = context()->functions();
            gl->glClearColor(0.025f, 0.035f, 0.047f, 1.0f);
            gl->glClear(GL_COLOR_BUFFER_BIT);
            return;
        }
        const auto scale = devicePixelRatioF();
        mpv_opengl_fbo fbo{int(defaultFramebufferObject()), qRound(width() * scale), qRound(height() * scale), 0};
        int flip = 1;
        mpv_render_param params[]{
            {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
            {MPV_RENDER_PARAM_FLIP_Y, &flip},
            {MPV_RENDER_PARAM_INVALID, nullptr},
        };
        mpv_render_context_render(render_, params);
        if (newFrame_ && loaded_ && !firstFrame_) {
            firstFrame_ = true;
            if (firstFrame) firstFrame();
        }
        newFrame_ = false;
    }

private:
    void flag(const char* property, bool value) {
        int setting = value;
        if (player_) mpv_set_property_async(player_, 0, property, MPV_FORMAT_FLAG, &setting);
    }

    void readEvents() {
        while (player_) {
            const auto* event = mpv_wait_event(player_, 0);
            if (event->event_id == MPV_EVENT_NONE) return;
            if (event->event_id == MPV_EVENT_START_FILE) loaded_ = false;
            if (event->event_id == MPV_EVENT_FILE_LOADED) {
                loaded_ = true;
                if (videoLoaded) videoLoaded();
            }
            if (event->event_id == MPV_EVENT_END_FILE) {
                loaded_ = false;
                const auto* end = static_cast<const mpv_event_end_file*>(event->data);
                if (end && end->reason == MPV_END_FILE_REASON_ERROR && mediaError) {
                    mediaError(QString::fromUtf8(mpv_error_string(end->error)));
                }
            }
            if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
                const auto* value = static_cast<const mpv_event_property*>(event->data);
                if (event->reply_userdata == 5 && audioChanged) audioChanged(value && value->data);
                if (!value || !value->data) continue;
                switch (event->reply_userdata) {
                case 2:
                    if (pauseChanged) pauseChanged(*static_cast<const int*>(value->data));
                    break;
                case 3:
                    if (mediaFinished && *static_cast<const int*>(value->data)) mediaFinished();
                    break;
                case 4:
                    if (loaded_ && timeChanged) timeChanged(std::max(0, int(*static_cast<const double*>(value->data))));
                    break;
                case 6:
                    if (volumeChanged) volumeChanged(*static_cast<const double*>(value->data));
                    break;
                }
            }
        }
    }

    mpv_handle* player_ = nullptr;
    mpv_render_context* render_ = nullptr;
    bool firstFrame_ = false;
    bool newFrame_ = false;
    bool loaded_ = false;
};

class PlayerWindow final : public QMainWindow {
public:
    PlayerWindow(QString backend, int autoplay) : backend_(std::move(backend)), autoplay_(autoplay) {
        setWindowTitle(tr("ATSC 3.0 Player"));
        resize(1060, 650);
        setMinimumSize(780, 480);
        setAcceptDrops(true);
        auto* main = new QWidget(this);
        auto* layout = new QVBoxLayout(main);
        layout->setContentsMargins(20, 17, 20, 16);
        layout->setSpacing(12);
        auto* toolbar = new QHBoxLayout;
        auto* open = new QPushButton(tr("Open capture…"), main);
        open->setObjectName("open");
        file_ = new QLabel(tr("No capture open"), main);
        file_->setTextFormat(Qt::PlainText);
        toolbar->addWidget(open);
        toolbar->addSpacing(8);
        toolbar->addWidget(file_, 1);
        layout->addLayout(toolbar);

        auto* panes = new QSplitter(Qt::Horizontal, main);
        auto* servicePane = new QWidget(panes);
        auto* serviceLayout = new QVBoxLayout(servicePane);
        serviceLayout->setContentsMargins(0, 0, 10, 0);
        auto* servicesTitle = new QLabel(tr("Services"), servicePane);
        servicesTitle->setObjectName("heading");
        serviceLayout->addWidget(servicesTitle);
        services_ = new QListWidget(servicePane);
        services_->setMinimumWidth(205);
        serviceLayout->addWidget(services_, 1);
        panes->addWidget(servicePane);
        video_ = new VideoSurface(panes);
        panes->addWidget(video_);
        panes->setStretchFactor(1, 1);
        panes->setSizes({240, 800});
        layout->addWidget(panes, 1);

        auto* footer = new QHBoxLayout;
        play_ = new QPushButton(tr("&Play"), main);
        play_->setObjectName("play");
        pause_ = new QPushButton(tr("Pause"), main);
        stop_ = new QPushButton(tr("Stop"), main);
        status_ = new QLabel(tr("Open or drop a PCAP file"), main);
        status_->setTextFormat(Qt::PlainText);
        elapsed_ = new QLabel("0:00", main);
        volume_ = new QSlider(Qt::Horizontal, main);
        volume_->setRange(0, 100);
        volume_->setValue(100);
        volume_->setFixedWidth(96);
        volume_->setAccessibleName(tr("Volume"));
        volume_->setToolTip(tr("Volume"));
        volume_->hide();
        footer->addWidget(play_);
        footer->addWidget(pause_);
        footer->addWidget(stop_);
        footer->addSpacing(10);
        footer->addWidget(status_, 1);
        footer->addWidget(volume_);
        footer->addWidget(elapsed_);
        layout->addLayout(footer);
        setCentralWidget(main);
        installEventFilter(this);
        main->setAcceptDrops(true);
        main->installEventFilter(this);
        for (auto* child : main->findChildren<QWidget*>()) {
            child->setAcceptDrops(true);
            child->installEventFilter(this);
        }
        buttons();

        connect(open, &QPushButton::clicked, this, [this] {
            const auto file = QFileDialog::getOpenFileName(this, tr("Open capture"), {},
                tr("Capture files (*.pcap *.pcapng *.cap);;All files (*)"));
            if (!file.isEmpty()) openCapture(file);
        });
        auto* openShortcut = new QShortcut(QKeySequence::Open, this);
        connect(openShortcut, &QShortcut::activated, open, &QPushButton::click);
        auto* quitShortcut = new QShortcut(QKeySequence::Quit, this);
        connect(quitShortcut, &QShortcut::activated, this, &QWidget::close);
        connect(services_, &QListWidget::currentItemChanged, this, [this] { buttons(); });
        connect(services_, &QListWidget::itemActivated, this, [this] { playCurrent(); });
        connect(services_, &QListWidget::itemClicked, this, [this] {
            if (playing_ && services_->currentRow() != activeRow_) playCurrent();
        });
        connect(play_, &QPushButton::clicked, this, [this] { playCurrent(); });
        connect(pause_, &QPushButton::clicked, this, [this] {
            paused_ = !paused_;
            video_->setPaused(paused_);
            pause_->setText(paused_ ? tr("Resume") : tr("Pause"));
        });
        connect(stop_, &QPushButton::clicked, this, [this] { stopPlayback(); status_->setText(tr("Stopped")); });
        connect(volume_, &QSlider::valueChanged, video_, &VideoSurface::setVolume);
        auto* pauseShortcut = new QShortcut(QKeySequence(Qt::Key_Space), this);
        connect(pauseShortcut, &QShortcut::activated, pause_, &QPushButton::click);
        auto* stopShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        connect(stopShortcut, &QShortcut::activated, stop_, &QPushButton::click);

        connect(&scanner_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
            if (!discardScan_) scanFinished(code);
        });
        connect(&scanner_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) status_->setText(tr("Cannot start atsc3-cli"));
        });
        connect(&producer_, &QProcess::started, this, [this] { closePendingWrite(); });
        connect(&producer_, &QProcess::readyReadStandardError, this, [this] {
            playbackLog_ += producer_.readAllStandardError();
            if (playbackLog_.size() > 24000) playbackLog_ = playbackLog_.right(24000);
        });
        connect(&producer_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            closePendingWrite();
            video_->stop();
            playing_ = false;
            buttons();
            status_->setText(tr("Cannot start playback backend"));
        });
        connect(&producer_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
            closePendingWrite();
            playbackLog_ += producer_.readAllStandardError();
            if (queuedService_) {
                const auto row = *queuedService_;
                queuedService_.reset();
                startPlayback(row);
            } else if (code && playing_) {
                playing_ = false;
                status_->setText(lastError(playbackLog_, tr("Playback backend stopped")));
                buttons();
            }
        });
        video_->videoLoaded = [this] {
            if (playing_) status_->setText(tr("Playing"));
        };
        video_->firstFrame = [this] {
            if (playing_) qInfo("ATSC 3.0 video frame rendered; backend_running=%d",
                                producer_.state() == QProcess::Running);
        };
        video_->mediaError = [this](const QString& error) {
            if (!playing_) return;
            playing_ = false;
            status_->setText(tr("Video error: %1").arg(error));
            buttons();
        };
        video_->pauseChanged = [this](bool paused) {
            if (!playing_) return;
            paused_ = paused;
            pause_->setText(paused ? tr("Resume") : tr("Pause"));
            qInfo("ATSC 3.0 pause=%d", paused);
        };
        video_->mediaFinished = [this] {
            if (playing_) status_->setText(tr("Playback finished"));
        };
        video_->timeChanged = [this](int seconds) {
            if (!playing_) return;
            if (presentationStart_ < 0) presentationStart_ = seconds;
            const int elapsed = std::max(0, seconds - presentationStart_);
            elapsed_->setText(QString("%1:%2").arg(elapsed / 60).arg(elapsed % 60, 2, 10, QLatin1Char('0')));
        };
        video_->audioChanged = [this](bool available) {
            volume_->setVisible(playing_ && available);
        };
        video_->volumeChanged = [this](double volume) {
            if (playing_ && volume_->isVisible()) qInfo("ATSC 3.0 volume=%.0f", volume);
        };
        applyStyle();
    }

    ~PlayerWindow() override {
        stopPlayback();
        if (producer_.state() != QProcess::NotRunning) {
            producer_.kill();
            producer_.waitForFinished(1000);
        }
        discardScan_ = true;
        if (scanner_.state() != QProcess::NotRunning) {
            scanner_.kill();
            scanner_.waitForFinished(1000);
        }
    }

    void openCapture(const QString& path) {
        stopPlayback();
        discardScan_ = true;
        if (scanner_.state() != QProcess::NotRunning) {
            scanner_.kill();
            scanner_.waitForFinished(1000);
        }
        discardScan_ = false;
        fullScan_ = false;
        services_->clear();
        source_ = QFileInfo(path).absoluteFilePath();
        file_->setText(QFileInfo(path).fileName());
        file_->setToolTip(source_);
        status_->setText(tr("Scanning for services…"));
        qInfo("ATSC 3.0 capture opened");
        scanner_.start(backend_, {"list", source_, "--json"});
        buttons();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::DragLeave) {
            draggedFile_.clear();
            return QMainWindow::eventFilter(watched, event);
        }
        if (event->type() != QEvent::DragEnter && event->type() != QEvent::DragMove && event->type() != QEvent::Drop) {
            return QMainWindow::eventFilter(watched, event);
        }
        auto* drop = static_cast<QDropEvent*>(event);
        const auto urls = drop->mimeData()->urls();
        const bool localFile = urls.size() == 1 && urls.front().isLocalFile();
        if (event->type() == QEvent::DragEnter) draggedFile_.clear();
        if (localFile) draggedFile_ = urls.front().toLocalFile();
        if (!urls.isEmpty() && !localFile) draggedFile_.clear();
        // Some X11 drag sources release the URL selection before Qt handles Drop.
        const bool accepted = drop->mimeData()->hasUrls() && !draggedFile_.isEmpty();
        if (accepted) {
            drop->acceptProposedAction();
        } else {
            drop->ignore();
        }
        if (event->type() == QEvent::Drop) {
            const auto file = std::exchange(draggedFile_, QString());
            if (accepted) openCapture(file);
        }
        return true;
    }

private:
    static QString lastError(QByteArray log, QString fallback) {
        const auto lines = QString::fromUtf8(log).split('\n', Qt::SkipEmptyParts);
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            if (it->startsWith("atsc3-cli:")) return it->mid(10).trimmed();
        }
        return fallback;
    }

    void scanFinished(int code) {
        const auto data = scanner_.readAllStandardOutput();
        const auto errors = scanner_.readAllStandardError();
        auto result = QJsonDocument::fromJson(data);
        if (code || !result.isObject()) {
            status_->setText(lastError(errors, tr("Could not read capture")));
            return;
        }
        const auto rows = result.object().value("services").toArray();
        for (const auto& row : rows) {
            const auto service = row.toObject();
            const auto id = service.value("serviceId").toInt(-1);
            const auto name = service.value("name").toString(tr("Service %1").arg(id));
            const auto major = service.value("major");
            const auto minor = service.value("minor");
            const auto channel = major.isDouble() && minor.isDouble()
                ? QString("%1.%2").arg(major.toInt()).arg(minor.toInt()) : QString::number(id);
            auto* item = new QListWidgetItem(QString("%1  %2\n%3  ·  %4").arg(channel, name,
                service.value("slsProtocol").toString(tr("Unknown")), tr("Service %1").arg(id)), services_);
            item->setData(Qt::UserRole, service);
        }
        if (rows.isEmpty() && !result.object().value("scanComplete").toBool() && !fullScan_) {
            status_->setText(tr("Scanning full capture…"));
            fullScan_ = true;
            scanner_.start(backend_, {"list", source_, "--json", "--full-scan"});
            return;
        }
        fullScan_ = false;
        status_->setText(rows.isEmpty() ? tr("No services found") : tr("Select a service"));
        if (!rows.isEmpty()) services_->setCurrentRow(0);
        if (autoplay_ >= 0) {
            for (int i = 0; i < services_->count(); ++i) {
                const auto service = services_->item(i)->data(Qt::UserRole).toJsonObject();
                if (service.value("serviceId").toInt(-1) == autoplay_) {
                    services_->setCurrentRow(i);
                    QTimer::singleShot(0, this, [this] { playCurrent(); });
                    break;
                }
            }
            autoplay_ = -1;
        }
        buttons();
    }

    void playCurrent() {
        if (services_->currentRow() < 0) return;
        if (producer_.state() != QProcess::NotRunning) {
            const auto row = services_->currentRow();
            stopPlayback();
            queuedService_ = row;
            return;
        }
        startPlayback(services_->currentRow());
    }

    void startPlayback(int row) {
        auto* item = services_->item(row);
        if (!item) return;
        if (!video_->available()) {
            status_->setText(tr("OpenGL video surface unavailable"));
            return;
        }
        const auto service = item->data(Qt::UserRole).toJsonObject();
        int pipeFds[2];
        if (pipe2(pipeFds, O_CLOEXEC)) {
            status_->setText(tr("Could not create video pipe"));
            return;
        }
        if (!video_->load(pipeFds[0])) {
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            status_->setText(tr("Could not open video stream"));
            return;
        }
        pendingWrite_ = pipeFds[1];
        producer_.setStandardOutputFile(QProcess::nullDevice());
        producer_.setChildProcessModifier([fd = pendingWrite_] {
            if (dup2(fd, STDOUT_FILENO) < 0) _exit(125);
        });
        QStringList args{"play", source_, "--service", QString::number(service.value("serviceId").toInt()), "--stdout"};
        if (service.value("bsid").isDouble()) args << "--bsid" << QString::number(service.value("bsid").toInt());
        playbackLog_.clear();
        playing_ = true;
        activeRow_ = row;
        presentationStart_ = -1;
        paused_ = false;
        ++run_;
        pause_->setText(tr("Pause"));
        elapsed_->setText("0:00");
        producer_.start(backend_, args);
        status_->setText(tr("Buffering %1…").arg(service.value("name").toString(tr("service"))));
        buttons();
    }

    void closePendingWrite() {
        if (pendingWrite_ < 0) return;
        ::close(pendingWrite_);
        pendingWrite_ = -1;
    }

    void stopPlayback() {
        queuedService_.reset();
        playing_ = false;
        activeRow_ = -1;
        volume_->hide();
        paused_ = false;
        pause_->setText(tr("Pause"));
        video_->stop();
        closePendingWrite();
        if (producer_.state() != QProcess::NotRunning) {
            producer_.terminate();
            QTimer::singleShot(1200, this, [this, run = run_] {
                if (run_ == run && producer_.state() != QProcess::NotRunning) producer_.kill();
            });
        }
        buttons();
    }

    void buttons() {
        play_->setEnabled(services_->currentRow() >= 0);
        pause_->setEnabled(playing_);
        stop_->setEnabled(playing_);
    }

    void applyStyle() {
        setStyleSheet(R"(
            QWidget { background: #111820; color: #eaf2f6; font-size: 14px; }
            QLabel#heading { color: #a9bfca; font-weight: 600; }
            QPushButton { background: #263440; border: 1px solid #3c4f5f; border-radius: 7px; padding: 7px 16px; }
            QPushButton:hover { background: #344958; }
            QPushButton#open, QPushButton#play { background: #b2e1db; color: #0a2423; border-color: #b2e1db; font-weight: 600; }
            QPushButton:disabled, QPushButton#play:disabled { background: #202b35; border-color: #263440; color: #718692; }
            QListWidget { background: #18232d; border: 1px solid #263440; border-radius: 8px; padding: 5px; }
            QListWidget::item { padding: 9px; margin: 2px; border-radius: 5px; }
            QListWidget::item:selected { background: #30535a; color: #f2ffff; }
            QSplitter::handle { background: #111820; width: 4px; }
        )");
    }

    QString backend_;
    QString source_;
    QString draggedFile_;
    QProcess scanner_;
    QProcess producer_;
    QLabel* file_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* elapsed_ = nullptr;
    QSlider* volume_ = nullptr;
    QListWidget* services_ = nullptr;
    QPushButton* play_ = nullptr;
    QPushButton* pause_ = nullptr;
    QPushButton* stop_ = nullptr;
    VideoSurface* video_ = nullptr;
    QByteArray playbackLog_;
    std::optional<int> queuedService_;
    bool playing_ = false;
    bool paused_ = false;
    bool discardScan_ = false;
    bool fullScan_ = false;
    int autoplay_ = -1;
    int pendingWrite_ = -1;
    int activeRow_ = -1;
    int presentationStart_ = -1;
    unsigned run_ = 0;
};

}

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    application.setApplicationName("ATSC 3.0 Player");
    QCommandLineParser parser;
    parser.setApplicationDescription("ATSC 3.0 PCAP player");
    parser.addHelpOption();
    parser.addPositionalArgument("capture", "PCAP capture to open", "[capture]");
    parser.addOption({"autoplay", "Start the specified service after opening the capture", "id"});
    parser.process(application);
    QString cli = QDir(QCoreApplication::applicationDirPath()).filePath("atsc3-cli");
    bool validId = false;
    const int autoplay = parser.value("autoplay").toInt(&validId);
    PlayerWindow window(cli, validId ? autoplay : -1);
    window.show();
    if (!parser.positionalArguments().isEmpty()) {
        QTimer::singleShot(0, &window, [&] { window.openCapture(parser.positionalArguments().front()); });
    }
    return application.exec();
}
