#include <QTimer>
#include <QMenu>
#include <QMenuBar>
#include <QFileDialog>
#include <QtWidgets>
#include <QtEvents>
#include <QGuiApplication>
#include <QStackedWidget>
#include <qguiapplication.h>
#include <qnamespace.h>
#include <qpa/qplatformnativeinterface.h>

#include "EmuMainWindow.hpp"
#include "EmuSettingsWindow.hpp"
#include "EmuApplication.hpp"
#include "EmuBinding.hpp"
#include "EmuCanvasVulkan.hpp"
#include "EmuCanvasOpenGL.hpp"
#include "EmuCanvasQt.hpp"
#include "CheatsDialog.hpp"
#include "snes9x.h"
#include "chat.h"
#include "memmap.h"
#include "movie.h"
#ifdef MOVIE_AVI_SUPPORT
#include "common/movie_avi.h"
#endif
#ifdef NATIVE_KAILLERA
#include "kaillera/native.h"
#include "kaillera/directory.h"
#endif
#ifdef NETPLAY_SUPPORT
#include "netplay.h"
#endif
#undef KeyPress

static EmuSettingsWindow *g_emu_settings_window = nullptr;

#ifdef NATIVE_KAILLERA
#include "KailleraDialog.hpp"
#include "net/desktop.h"

static void nativeOptions(QWidget *parent)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Netplay Options"));
    QGridLayout grid(&dialog);
    auto fields = s9desktop::options();
    std::vector<std::function<QString()>> read;
    int n = 0;
    for (const auto &field : fields)
    {
        int x = (n / 10) * 2, y = n % 10;
        ++n;
        grid.addWidget(new QLabel(QString::fromStdString(field.label)),y,x);
        if (field.choices.empty())
        {
            auto *item = new QLineEdit(QString::fromStdString(field.value));
            grid.addWidget(item,y,x+1);
            read.emplace_back([item] { return item->text(); });
        }
        else
        {
            auto *item = new QComboBox();
            for (const auto &value : field.choices) item->addItem(QString::fromStdString(value));
            item->setCurrentText(QString::fromStdString(field.value));
            grid.addWidget(item,y,x+1);
            read.emplace_back([item] { return item->currentText(); });
        }
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    grid.addWidget(buttons,10,0,1,4);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
        for (size_t i=0; i<fields.size(); ++i) fields[i].value = read[i]().toStdString();
        auto error = s9desktop::configure(fields);
        if (error.empty()) dialog.accept();
        else QMessageBox::warning(&dialog,dialog.windowTitle(),QString::fromStdString(error));
    });
    dialog.exec();
}

static void waitingGames(QWidget *parent)
{
    std::vector<snes9xpp::net::ListedGame> games;
    const auto title = QObject::tr("Waiting Games");
    auto error = s9desktop::waiting(games);
    if (!error.empty())
    {
        QMessageBox::information(parent,title,QString::fromStdString(error));
        return;
    }
    QStringList rows;
    for (const auto &game : games) rows << QString::fromStdString(s9desktop::describe(game));
    bool ok = false;
    auto row = QInputDialog::getItem(parent,title,QObject::tr("Game"),rows,0,false,&ok);
    if (ok && rows.contains(row)) s9desktop::join(games[rows.indexOf(row)]);
}

#include "matterbridge.h"

static MatterbridgeMode chat_bridge_mode()
{
    return S9xMatterbridgeGameMode(S9xKailleraConnected() || S9xKailleraIsActive());
}

static void show_chat_options(QWidget *parent, EmuApplication &app)
{
    auto mode = MatterbridgeMode::Off;
    app.emu_thread->runOnThread([&mode] { mode = chat_bridge_mode(); }, true);
    if (mode == MatterbridgeMode::Off)
        return;

    static QString session_token;
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Chat Options"));
    auto *form = new QFormLayout(&dialog);
    auto *enabled = new QCheckBox(QObject::tr("Enable Matterbridge for this session"), &dialog);
    enabled->setChecked(S9xMatterbridgeEnabled(mode));
    form->addRow(enabled);
    form->addRow(new QLabel(QObject::tr("Share in-game chat with the channels in this gateway."), &dialog));
    auto *url = new QLineEdit(QString::fromStdString(app.config->matterbridge_url), &dialog);
    auto *gateway = new QLineEdit(QString::fromStdString(app.config->matterbridge_gateway), &dialog);
    auto *token = new QLineEdit(session_token, &dialog);
    token->setEchoMode(QLineEdit::Password);
    form->addRow(QObject::tr("API URL"), url);
    form->addRow(QObject::tr("Gateway name"), gateway);
    form->addRow(QObject::tr("Token (optional)"), token);
    auto *status = new QLabel(QString::fromStdString(S9xMatterbridgeStatus()), &dialog);
    status->setWordWrap(true);
    form->addRow(status);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, &dialog);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, [&] {
        app.emu_thread->runOnThread([&mode] { mode = chat_bridge_mode(); }, true);
        if (mode == MatterbridgeMode::Off)
        {
            dialog.reject();
            return;
        }
        const MatterbridgeConfig config{url->text().toStdString(), gateway->text().toStdString(), token->text().toStdString()};
        if (enabled->isChecked() && !S9xMatterbridgeConfigure(config, mode))
        {
            QMessageBox::warning(&dialog, QObject::tr("Matterbridge"),
                                 QObject::tr("Enter an HTTP or HTTPS API URL and a gateway name. The optional token must contain no spaces."));
            return;
        }
        if (!enabled->isChecked())
            S9xMatterbridgeStop(mode);
        app.config->matterbridge_url = config.url;
        app.config->matterbridge_gateway = config.gateway;
        session_token = token->text();
    });
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &dialog, [status] { status->setText(QString::fromStdString(S9xMatterbridgeStatus())); });
    timer.start(250);
    dialog.exec();
}
#endif

EmuMainWindow::EmuMainWindow(EmuApplication *app)
    : app(app)
{
    createWidgets();
    recreateCanvas();
    setMouseTracking(true);

    app->qtapp->installEventFilter(this);
    mouse_timer.setTimerType(Qt::CoarseTimer);
    mouse_timer.setInterval(1000);
    mouse_timer.callOnTimeout([&] {
        if (cursor_visible && isActivelyDrawing())
        {
            if (canvas)
                canvas->setCursor(QCursor(Qt::BlankCursor));
            cursor_visible = false;
            mouse_timer.stop();
        }
    });
}

EmuMainWindow::~EmuMainWindow()
{
}

void EmuMainWindow::destroyCanvas()
{
    auto central_widget = centralWidget();
    if (!central_widget)
        return;

    if (using_stacked_widget)
    {
        auto stackwidget = (QStackedWidget *)central_widget;
        EmuCanvas *widget = (EmuCanvas *)stackwidget->widget(0);
        if (widget)
        {
            widget->deinit();
            stackwidget->removeWidget(widget);
        }

        delete takeCentralWidget();
    }
    else
    {
        EmuCanvas *widget = (EmuCanvas *)takeCentralWidget();
        widget->deinit();
        delete widget;
    }
}

bool EmuMainWindow::createCanvas()
{
    if (app->config->display_driver != "vulkan" &&
        app->config->display_driver != "opengl" &&
        app->config->display_driver != "qt")
        app->config->display_driver = "qt";

#ifndef _WIN32
    if (QGuiApplication::platformName() == "wayland" && app->config->display_driver != "qt")
    {
        auto central_widget = new QStackedWidget();
        setVisible(true);
        QGuiApplication::processEvents();

        if (app->config->display_driver == "vulkan")
        {
            canvas = new EmuCanvasVulkan(app->config.get(), central_widget, this);
            QGuiApplication::processEvents();
            if (!canvas->createContext())
            {
                delete canvas;
                return false;
            }
        }
        else if (app->config->display_driver == "opengl")
        {
            canvas = new EmuCanvasOpenGL(app->config.get(), central_widget, this);
            QGuiApplication::processEvents();
            app->emu_thread->runOnThread([&] { canvas->createContext(); }, true);
        }

        central_widget->addWidget(canvas);
        central_widget->setCurrentWidget(canvas);
        setCentralWidget(central_widget);
        using_stacked_widget = true;
        QGuiApplication::processEvents();

        return true;
    }
#endif

    if (app->config->display_driver == "vulkan")
    {
        canvas = new EmuCanvasVulkan(app->config.get(), this, this);
        QGuiApplication::processEvents();
        if (!canvas->createContext())
        {
            delete canvas;
            return false;
        }
    }
    else if (app->config->display_driver == "opengl")
    {
        canvas = new EmuCanvasOpenGL(app->config.get(), this, this);
        QGuiApplication::processEvents();
        app->emu_thread->runOnThread([&] { canvas->createContext(); }, true);
    }
    else
        canvas = new EmuCanvasQt(app->config.get(), this, this);

    setCentralWidget(canvas);
    using_stacked_widget = false;

    return true;
}

void EmuMainWindow::recreateCanvas()
{
    app->suspendThread();
    destroyCanvas();

    if (!createCanvas())
    {
        QMessageBox::warning(this,
            tr("Unable to Start Display Driver"),
            tr("Unable to create a %1 context. Attempting to use qt.").arg(QString::fromUtf8(app->config->display_driver)));
        app->config->display_driver = "qt";
        createCanvas();
    }

    app->unsuspendThread();
}

void EmuMainWindow::setCoreActionsEnabled(bool enable)
{
    for (auto &a : core_actions)
        a->setEnabled(enable);
}

void EmuMainWindow::createWidgets()
{
    setWindowTitle("Snes9x++ 0.3 (core 1.63)");
    setWindowIcon(QIcon(":/icons/snes9x.svg"));

    auto iconset = app->iconPrefix();

    // File menu
    auto file_menu = new QMenu(tr("&File"));
    auto open_item = file_menu->addAction(QIcon(iconset + "open.svg"), tr("&Open File..."));
    open_item->connect(open_item, &QAction::triggered, this, [&] {
        openFile();
    });
    auto save_rom = file_menu->addAction(tr("Save Current ROM…"), this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Save Current ROM"), {}, tr("SNES ROM (*.sfc)"));
        if (path.isEmpty())
            return;
        bool saved = false;
        app->emu_thread->runOnThread([&] { saved = Memory.SaveROM(path.toUtf8().constData()); }, true);
        if (!saved)
            QMessageBox::warning(this, tr("Save Current ROM"), tr("Unable to save the ROM."));
    });
    core_actions.push_back(save_rom);
    // File->Recent Files submenu
    recent_menu = new QMenu("Recent Files");
    file_menu->addMenu(recent_menu);
    populateRecentlyUsed();

    file_menu->addSeparator();

    // File->Load/Save State submenus
    load_state_menu = new QMenu(tr("&Load State"));
    save_state_menu = new QMenu(tr("&Save State"));
    for  (size_t i = 0; i < state_items_size; i++)
    {
        auto action = load_state_menu->addAction(tr("Slot &%1").arg(i));
        connect(action, &QAction::triggered, [&, i] {
            app->loadState(i);
        });
        core_actions.push_back(action);

        action = save_state_menu->addAction(tr("Slot &%1").arg(i));
        connect(action, &QAction::triggered, [&, i] {
            app->saveState(i);
        });
        core_actions.push_back(action);
    }

    load_state_menu->addSeparator();

    auto load_state_file_item = load_state_menu->addAction(QIcon(iconset + "open.svg"), tr("From &File..."));
    connect(load_state_file_item, &QAction::triggered, [&] {
        this->chooseState(false);
    });
    core_actions.push_back(load_state_file_item);

    load_state_menu->addSeparator();

    auto load_state_undo_item = load_state_menu->addAction(QIcon(iconset + "refresh.svg"), tr("&Undo Load State"));
    connect(load_state_undo_item, &QAction::triggered, [&] {
        app->loadUndoState();
    });
    core_actions.push_back(load_state_undo_item);

    file_menu->addMenu(load_state_menu);

    save_state_menu->addSeparator();
    auto save_state_file_item = save_state_menu->addAction(QIcon(iconset + "save.svg"), tr("To &File..."));
    connect(save_state_file_item, &QAction::triggered, [&] {
        this->chooseState(true);
    });
    core_actions.push_back(save_state_file_item);
    file_menu->addMenu(save_state_menu);

    auto exit_item = new QAction(QIcon(iconset + "exit.svg"), tr("E&xit"));
    exit_item->connect(exit_item, &QAction::triggered, this, [&](bool checked) {
        close();
    });

    file_menu->addAction(exit_item);
    menuBar()->addMenu(file_menu);

    auto movie_menu = menuBar()->addMenu(tr("&Movie"));
    auto play_movie = movie_menu->addAction(tr("Play Movie…"), this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Play Movie"), {}, tr("SNES Movie (*.smv)"));
        if (!path.isEmpty())
            app->emu_thread->runOnThread([path] { S9xMovieOpen(path.toUtf8().constData(), true); });
    });
    auto record_movie = movie_menu->addAction(tr("Record Movie…"), this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Record Movie"), {}, tr("SNES Movie (*.smv)"));
        if (!path.isEmpty())
            app->emu_thread->runOnThread([path] { S9xMovieCreate(path.toUtf8().constData(), 0xff, MOVIE_OPT_FROM_SNAPSHOT, nullptr, 0); });
    });
    auto stop_movie = movie_menu->addAction(tr("Stop Movie"), this, [this] {
        app->emu_thread->runOnThread([] { S9xMovieStop(false); });
    });
#ifdef MOVIE_AVI_SUPPORT
    auto export_movie = movie_menu->addAction(tr("Export SMV to AVI…"), this, [this] {
        const auto movie = QFileDialog::getOpenFileName(this, tr("Select SNES Movie"), {}, tr("SNES Movie (*.smv)"));
        if (movie.isEmpty())
            return;
        QDialog options(this);
        options.setWindowTitle(tr("AVI Compression"));
        QVBoxLayout layout(&options);
        QCheckBox compress_video(tr("Compress video (PNG)"));
        QCheckBox compress_audio(tr("Compress audio (IMA ADPCM)"));
        compress_video.setChecked(true);
        compress_audio.setChecked(true);
        layout.addWidget(&compress_video);
        layout.addWidget(&compress_audio);
        QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        layout.addWidget(&buttons);
        connect(&buttons, &QDialogButtonBox::accepted, &options, &QDialog::accept);
        connect(&buttons, &QDialogButtonBox::rejected, &options, &QDialog::reject);
        if (options.exec() != QDialog::Accepted)
            return;
        const MovieAviOptions compression{compress_video.isChecked(), compress_audio.isChecked()};
        const auto path = QFileDialog::getSaveFileName(this, tr("Export SMV to AVI"), {}, tr("AVI Video (*.avi)"));
        if (path.isEmpty())
            return;
        bool exporting = false;
        app->emu_thread->runOnThread([&] {
            exporting = S9xMovieExportAVI(movie.toUtf8().constData(), path.toUtf8().constData(), compression);
        }, true);
        if (!exporting)
            QMessageBox::warning(this, tr("Export SMV to AVI"), tr("Unable to start AVI export."));
    });
    core_actions.push_back(export_movie);
#endif
    for (auto *action : {play_movie, record_movie, stop_movie})
        core_actions.push_back(action);
    auto add_option = [this](QMenu *menu, const QString &name, bool &option) {
        auto *action = menu->addAction(name);
        action->setCheckable(true);
        action->setChecked(option);
        connect(action, &QAction::toggled, this, [this, &option](bool checked) {
            option = checked;
            app->updateSettings();
        });
    };
    add_option(movie_menu, tr("Record Chat Subtitles"), app->config->record_movie_chat);
    add_option(movie_menu, tr("Play Chat Subtitles"), app->config->play_movie_chat);
    add_option(movie_menu, tr("Record Automatically on ROM Load"), app->config->auto_record_movie);

#ifdef NATIVE_KAILLERA
    auto netplay_menu = menuBar()->addMenu(tr("&Netplay"));
    netplay_menu->addAction(tr("Connect to Server..."), this, [this] {
        auto address = QInputDialog::getText(this,tr("Connect to Server"),tr("Server address or host:port")).trimmed();
        if (!address.isEmpty()) s9desktop::submit("join "+address.toStdString());
    });
    netplay_menu->addAction(tr("Disconnect from Server"), this, [] { s9desktop::submit("leave"); });
    netplay_menu->addAction(tr("Act as Server"), this, [] { s9desktop::submit("host"); });
    netplay_menu->addAction(tr("Waiting Games..."), this, [this] { waitingGames(this); });
    netplay_menu->addAction(tr("Start Game"), this, [] { s9desktop::submit("start"); });
    netplay_menu->addAction(tr("Session..."), this, [this] {
        QMessageBox::information(this,tr("Netplay Session"),QString::fromStdString(s9desktop::status()));
    });
    netplay_menu->addAction(tr("Options..."), this, [this] { nativeOptions(this); });
    netplay_menu->addSeparator();
    netplay_menu->addAction(tr("Kaillera Client…"), this, [this] { openKaillera(this, *app); });
    netplay_menu->addAction(tr("Disconnect Kaillera"), this, [this] {
        app->emu_thread->runOnThread([] { S9xKailleraDisconnect(); });
    });
    auto chat = netplay_menu->addAction(tr("Send Chat…"), this, [this] {
        bool accepted = false;
        const auto text = QInputDialog::getText(this, tr("Netplay Chat"), tr("Message"),
                                               QLineEdit::Normal, {}, &accepted).toUtf8();
        if (accepted && !text.isEmpty())
            app->emu_thread->runOnThread([text] {
#ifdef NETPLAY_SUPPORT
                if (NetPlay.ChatActive)
                    S9xNPSendChat(text.constData());
                else
#endif
                if (chat_bridge_mode() == MatterbridgeMode::Offline)
                    S9xChatSubmitOffline(text.constData());
                else
                    S9xKailleraSendChat(text.toStdString());
            });
    });
    chat->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    auto *chat_options = netplay_menu->addAction(tr("Chat Options…"), this, [this] { show_chat_options(this, *app); });
    connect(netplay_menu, &QMenu::aboutToShow, this, [this, chat_options] {
        bool can_configure = false;
        app->emu_thread->runOnThread([&can_configure] { can_configure = chat_bridge_mode() != MatterbridgeMode::Off; }, true);
        chat_options->setEnabled(can_configure);
    });
    auto *bridge_timer = new QTimer(this);
    connect(bridge_timer, &QTimer::timeout, this, [this] {
        if (S9xMatterbridgeEnabled(MatterbridgeMode::Offline))
            app->emu_thread->runOnThread([] {
                if (chat_bridge_mode() == MatterbridgeMode::Offline)
                    S9xChatReceiveOffline();
                else
                    S9xMatterbridgeStop(MatterbridgeMode::Offline);
            });
    });
    bridge_timer->start(100);
    add_option(netplay_menu, tr("Hide Chat"), app->config->hide_netplay_chat);
    add_option(netplay_menu, tr("Transfer Kaillera SRAM"), app->config->kaillera_transfer_sram);
    add_option(netplay_menu, tr("Disable Kaillera Savestate Transfers"), app->config->kaillera_disable_state_transfer);
    add_option(netplay_menu, tr("Allow Client SRAM Saves"), app->config->allow_client_sram_save);
    add_option(netplay_menu, tr("Record Netplay Movies"), app->config->auto_record_netplay_movie);
    add_option(netplay_menu, tr("Stop Recording on Disconnect"), app->config->auto_stop_netplay_movie);
#endif

    // Emulation Menu
    auto emulation_menu = new QMenu(tr("&Emulation"));

    auto run_item = emulation_menu->addAction(tr("&Run"));
    connect(run_item, &QAction::triggered, [&] {
        if (manual_pause)
        {
            manual_pause = false;
            app->unpause();
        }
    });
    core_actions.push_back(run_item);

    auto pause_item = emulation_menu->addAction(QIcon(iconset + "pause.svg"), tr("&Pause"));
    connect(pause_item, &QAction::triggered, [&] {
        if (!manual_pause)
        {
            manual_pause = true;
            app->pause();
        }
    });
    core_actions.push_back(pause_item);

    emulation_menu->addSeparator();

    auto reset_item = emulation_menu->addAction(QIcon(iconset + "refresh.svg"), tr("Rese&t"));
    connect(reset_item, &QAction::triggered, [&] {
        app->reset();
        if (manual_pause)
        {
            manual_pause = false;
            app->unpause();
        }
    });
    core_actions.push_back(reset_item);

    auto hard_reset_item = emulation_menu->addAction(QIcon(iconset + "reset.svg"), tr("&Hard Reset"));
    connect(hard_reset_item, &QAction::triggered, [&] {
        app->powerCycle();
        if (manual_pause)
        {
            manual_pause = false;
            app->unpause();
        }
    });
    core_actions.push_back(hard_reset_item);

    emulation_menu->addSeparator();

    add_option(emulation_menu, tr("Save Cheats in the Legacy Format"), app->config->use_old_cheats_format);
    auto cheats_item = emulation_menu->addAction(tr("&Cheats"));
    connect(cheats_item, &QAction::triggered, [&] {
        if (!cheats_dialog)
            cheats_dialog = std::make_unique<CheatsDialog>(this, app);
        cheats_dialog->show();
    });
    core_actions.push_back(cheats_item);

    menuBar()->addMenu(emulation_menu);

    // View Menu
    auto view_menu = new QMenu(tr("&View"));

    // Set Size Menu
    auto set_size_menu = new QMenu(tr("&Set Size"));
    for (size_t i = 1; i <= 10; i++)
    {
        auto string = (i == 10) ? tr("1&0x") : tr("&%1x").arg(i);
        auto item = set_size_menu->addAction(string);
        item->connect(item, &QAction::triggered, this, [&, i](bool checked) {
            resizeToMultiple(i);
        });
    }
    view_menu->addMenu(set_size_menu);

    view_menu->addSeparator();

    auto fullscreen_item = new QAction(QIcon(iconset + "fullscreen.svg"), tr("&Fullscreen"));
    view_menu->addAction(fullscreen_item);
    fullscreen_item->connect(fullscreen_item, &QAction::triggered, [&](bool checked) {
        toggleFullscreen();
    });

    menuBar()->addMenu(view_menu);

    // Options Menu
    auto options_menu = new QMenu(tr("&Options"));



    std::array<QString, 7> setting_panels = { tr("&General..."),
                                              tr("&Display..."),
                                              tr("&Sound..."),
                                              tr("&Emulation..."),
                                              tr("&Controllers..."),
                                              tr("Shortcu&ts..."),
                                              tr("&Files...") };
    const char *setting_icons[] = { "settings.svg",
                                    "display.svg",
                                    "sound.svg",
                                    "emulation.svg",
                                    "joypad.svg",
                                    "keyboard.svg",
                                    "folders.svg" };

    for (int i = 0; i < setting_panels.size(); i++)
    {
        auto action = options_menu->addAction(QIcon(iconset + setting_icons[i]), setting_panels[i]);
        QObject::connect(action, &QAction::triggered, [&, i] {
            if (!g_emu_settings_window)
                g_emu_settings_window = new EmuSettingsWindow(this, app);
            g_emu_settings_window->show(i);
        });
    }

    options_menu->addSeparator();
    auto shader_settings_item = new QAction(QIcon(iconset + "shader.svg"), tr("S&hader Settings..."));
    QObject::connect(shader_settings_item, &QAction::triggered, [&] {
        if (canvas)
            canvas->showParametersDialog();
    });
    options_menu->addAction(shader_settings_item);

    menuBar()->addMenu(options_menu);

    setCoreActionsEnabled(false);

    if (app->config->main_window_width != 0 && app->config->main_window_height != 0)
        resize(app->config->main_window_width, app->config->main_window_height);
}

void EmuMainWindow::resizeToMultiple(int multiple)
{
    double hidpi_height = 224 / devicePixelRatioF();
    resize((hidpi_height * multiple) * app->config->aspect_ratio_numerator / app->config->aspect_ratio_denominator, (hidpi_height * multiple) + menuBar()->height());
}

void EmuMainWindow::setBypassCompositor(bool bypass)
{
#ifndef _WIN32
    if (QGuiApplication::platformName() == "xcb")
    {
        auto pni = QGuiApplication::platformNativeInterface();

        uint32_t value = bypass;
        auto display = (Display *)pni->nativeResourceForWindow("display", windowHandle());
        auto xid = winId();
        Atom net_wm_bypass_compositor = XInternAtom(display, "_NET_WM_BYPASS_COMPOSITOR", False);
        XChangeProperty(display, xid, net_wm_bypass_compositor, 6, 32, PropModeReplace, (unsigned char *)&value, 1);
    }
#endif
}

void EmuMainWindow::chooseState(bool save)
{
    app->pause();

    QFileDialog dialog(this, tr("Choose a State File"));

    dialog.setDirectory(QString::fromStdString(app->getStateFolder()));
    dialog.setNameFilters({ tr("Save States (*.sst *.oops *.undo *.0?? *.1?? *.2?? *.3?? *.4?? *.5?? *.6?? *.7?? *.8?? *.9*)"), tr("All Files (*)") });

    if (!save)
        dialog.setFileMode(QFileDialog::ExistingFile);
    else
    {
        dialog.setFileMode(QFileDialog::AnyFile);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
    }

    if (!dialog.exec() || dialog.selectedFiles().empty())
    {
        app->unpause();
        return;
    }

    auto filename = dialog.selectedFiles()[0];

    if (!save)
        app->loadState(filename.toStdString());
    else
        app->saveState(filename.toStdString());

    app->unpause();
}

void EmuMainWindow::openFile()
{
    app->pause();
    QFileDialog dialog(this, tr("Open a ROM File"));
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setDirectory(QString::fromStdString(app->config->last_rom_folder));
    dialog.setNameFilters({ tr("ROM Files (*.sfc *.smc *.bin *.fig *.msu *.zip)"), tr("All Files (*)") });

    if (!dialog.exec() || dialog.selectedFiles().empty())
    {
        app->unpause();
        return;
    }

    auto filename = dialog.selectedFiles()[0];
    app->config->last_rom_folder = dialog.directory().canonicalPath().toStdString();

    openFile(filename.toStdString());
    app->unpause();
}

bool EmuMainWindow::openFile(std::string filename)
{
    if (app->openFile(filename))
    {
        auto &ru = app->config->recently_used;
        auto it = std::find(ru.begin(), ru.end(), filename);
        if (it != ru.end())
            ru.erase(it);
        ru.insert(ru.begin(), filename);
        populateRecentlyUsed();
        setCoreActionsEnabled(true);
        if (!isFullScreen() && app->config->fullscreen_on_open)
            toggleFullscreen();
        app->startGame();
        mouse_timer.start();
        return true;
    }
    return false;
}


void EmuMainWindow::populateRecentlyUsed()
{
    recent_menu->clear();

    if (app->config->recently_used.empty())
    {
        auto action = recent_menu->addAction(tr("No recent files"));
        action->setDisabled(true);
        return;
    }

    while (app->config->recently_used.size() > 10)
        app->config->recently_used.pop_back();

    for (int i = 0; i < app->config->recently_used.size(); i++)
    {
        auto &string = app->config->recently_used[i];
        auto action = recent_menu->addAction(QString("&%1: %2").arg(i).arg(QString::fromStdString(string)));
        connect(action, &QAction::triggered, [&, string] {
            openFile(string);
        });
    }

    recent_menu->addSeparator();
    auto action = recent_menu->addAction(tr("Clear Recent Files"));
    connect(action, &QAction::triggered, [&] {
        app->config->recently_used.clear();
        populateRecentlyUsed();
    });
}

#undef KeyPress
#undef KeyRelease
bool EmuMainWindow::event(QEvent *event)
{
    switch (event->type())
    {
    case QEvent::Close:
        app->suspendThread();
        if (isFullScreen())
        {
            toggleFullscreen();
        }
        QGuiApplication::processEvents();
        QGuiApplication::sync();
        app->stopThread();
        if (canvas)
            canvas->deinit();
        QGuiApplication::sync();
        event->accept();
        break;
    case QEvent::Resize:
        if (!isFullScreen() && !isMaximized())
        {
            app->config->main_window_width = ((QResizeEvent *)event)->size().width();
            app->config->main_window_height = ((QResizeEvent *)event)->size().height();
        }
        break;
    case QEvent::WindowActivate:
        if (focus_pause)
        {
            focus_pause = false;
            app->unpause();
        }
        break;
    case QEvent::WindowDeactivate:
        if (mouse_grabbed)
            toggleMouseGrab();
        if (app->config->pause_emulation_when_unfocused && !focus_pause
#ifdef NATIVE_KAILLERA
            && !S9xKailleraIsActive()
#endif
            )
        {
            focus_pause = true;
            app->pause();
        }
        break;
    case QEvent::WindowStateChange:
    {
        auto scevent = (QWindowStateChangeEvent *)event;
        if (!(scevent->oldState() & Qt::WindowMinimized) && windowState() & Qt::WindowMinimized)
        {
            minimized_pause = true;
            app->pause();
        }
        else if (minimized_pause && !(windowState() & Qt::WindowMinimized))
        {
            minimized_pause = false;
            app->unpause();
        }

        break;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    {
        if (!mouse_grabbed)
            break;
        auto mouse_event = (QMouseEvent *)event;
        app->reportMouseButton(mouse_event->button(), event->type() == QEvent::MouseButtonPress);
        break;
    }
    case QEvent::MouseMove:
        if (mouse_grabbed)
        {
            auto center = mapToGlobal(rect().center());
            auto pos = QCursor::pos();
            auto delta = pos - center;
            if (delta.x() == 0 && delta.y() == 0)
                break;
            app->reportPointer(delta.x(), delta.y());
            QCursor::setPos(center);
        }
        if (!cursor_visible)
        {
            if (canvas && !mouse_grabbed)
                canvas->setCursor(QCursor(Qt::ArrowCursor));
            cursor_visible = true;
            mouse_timer.start();
        }
        break;
    default:
        break;
    }

    return QMainWindow::event(event);
}

void EmuMainWindow::toggleFullscreen()
{
    if (isFullScreen())
    {
        if (app->config->adjust_for_vrr)
        {
            app->config->setVRRConfig(false);
            app->updateSettings();
        }
        setBypassCompositor(false);
        showNormal();
        menuBar()->setVisible(true);
    }
    else
    {
        if (app->config->adjust_for_vrr)
        {
            app->config->setVRRConfig(true);
            app->updateSettings();
        }
        QCursor::setPos(mapToGlobal(rect().center()));
        showFullScreen();
        menuBar()->setVisible(false);
        setBypassCompositor(true);
    }
}

bool EmuMainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == canvas)
    {
        if (event->type() == QEvent::Resize)
        {
            app->emu_thread->runOnThread([&] {
                canvas->resizeEvent((QResizeEvent *)event);
            }, true);
            event->accept();
            return true;
        }
        else if (event->type() == QEvent::Paint)
        {
            app->emu_thread->runOnThread([&] {
                canvas->paintEvent((QPaintEvent *)event);
            }, true);
            event->accept();
            return true;
        }
    }

    if (event->type() != QEvent::KeyPress && event->type() != QEvent::KeyRelease)
        return false;

    if (watched != this && watched != canvas && !app->binding_callback)
        return false;

    auto key_event = (QKeyEvent *)event;

    if (mouse_grabbed && key_event->key() == Qt::Key_Escape && event->type() == QEvent::KeyPress)
    {
        toggleMouseGrab();
        return true;
    }

    if (isFullScreen() && key_event->key() == Qt::Key_Escape && event->type() == QEvent::KeyPress)
    {
        toggleFullscreen();
        return true;
    }

    auto binding = EmuBinding::keyboard(key_event->key(),
                                        key_event->modifiers().testFlag(Qt::ShiftModifier),
                                        key_event->modifiers().testFlag(Qt::AltModifier),
                                        key_event->modifiers().testFlag(Qt::ControlModifier),
                                        key_event->modifiers().testFlag(Qt::MetaModifier));

    if ((app->isBound(binding) || app->binding_callback) && !key_event->isAutoRepeat())
    {
        app->reportBinding(binding, event->type() == QEvent::KeyPress);
        event->accept();
        return true;
    }

    return false;
}

std::vector<std::string> EmuMainWindow::getDisplayDeviceList()
{
    if (!canvas)
        return { "Default" };
    return canvas->getDeviceList();
}

void EmuMainWindow::pauseContinue()
{
    if (manual_pause)
    {
        manual_pause = false;
        app->unpause();
    }
    else
    {
        manual_pause = true;
        app->pause();
        canvas->paintEvent(nullptr);
    }
}

bool EmuMainWindow::isActivelyDrawing()
{
    return (!app->isPaused() && app->isCoreActive());
}

void EmuMainWindow::output(uint8_t *buffer, int width, int height, QImage::Format format, int bytes_per_line, double frame_rate)
{
    if (canvas)
        canvas->output(buffer, width, height, format, bytes_per_line, frame_rate);
}

void EmuMainWindow::recreateUIAssets()
{
    app->emu_thread->runOnThread([&] {
        if (canvas)
            canvas->recreateUIAssets();
    }, true);
}

void EmuMainWindow::shaderChanged()
{
    app->emu_thread->runOnThread([&] {
        if (canvas)
            canvas->shaderChanged();
    });
}

void EmuMainWindow::gameChanging()
{
    if (cheats_dialog)
        cheats_dialog->close();
}

void EmuMainWindow::toggleMouseGrab()
{
    mouse_grabbed = !mouse_grabbed;

    if (mouse_grabbed)
    {
        canvas->setCursor(QCursor(Qt::BlankCursor));
        QCursor::setPos(mapToGlobal(rect().center()));
    }
    else
    {
        canvas->setCursor(QCursor(Qt::ArrowCursor));
    }
}
