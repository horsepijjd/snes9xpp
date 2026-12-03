#pragma once

#include "kaillera/browser.h"

namespace
{
using Rows = std::vector<std::pair<std::string, std::vector<std::string>>>;
using Dispatch = std::function<void(std::function<void()>)>;

QString qtext(const std::string &text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

class KailleraTable : public QTableWidget
{
    Rows rows;
public:
    explicit KailleraTable(const QStringList &headers)
    {
        setColumnCount(headers.size());
        setHorizontalHeaderLabels(headers);
        horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        horizontalHeader()->setMinimumSectionSize(52);
        for (int i = 1; i < headers.size(); ++i)
            setColumnWidth(i, headers[i] == QObject::tr("Address") ? 154 :
                                i == 1 && headers[i] == QObject::tr("Emulator") ? 134 :
                                headers[i] == QObject::tr("Ping") || headers[i] == QObject::tr("Speed") ? 58 :
                                headers[0] == QObject::tr("Nickname") ? 68 : 86);
        verticalHeader()->hide();
        verticalHeader()->setDefaultSectionSize(25);
        setAlternatingRowColors(true);
        setEditTriggers(NoEditTriggers);
        setSelectionMode(SingleSelection);
        setSelectionBehavior(SelectRows);
        setSortingEnabled(true);
    }

    std::string selection() const
    {
        auto *cell = item(currentRow(), 0);
        return cell ? cell->data(Qt::UserRole).toString().toStdString() : std::string{};
    }

    void update_rows(Rows data)
    {
        if (rows == data)
            return;
        const auto selected = selection();
        rows = std::move(data);
        setSortingEnabled(false);
        clearContents();
        setRowCount(rows.size());
        for (size_t row = 0; row < rows.size(); ++row)
        {
            const auto &entry = rows[row];
            for (size_t column = 0; column < entry.second.size(); ++column)
            {
                auto *cell = new QTableWidgetItem;
                const auto label = qtext(entry.second[column]);
                bool numeric = false;
                const int number = label.toInt(&numeric);
                cell->setData(Qt::DisplayRole, numeric ? QVariant(number) : QVariant(label));
                cell->setToolTip(label);
                cell->setData(Qt::UserRole, qtext(entry.first));
                setItem(row, column, cell);
            }
            if (entry.first == selected)
                selectRow(row);
        }
        setSortingEnabled(true);
    }
};

QPushButton *kailleraButton(QHBoxLayout *bar, QObject *owner, const QString &title, const std::function<void()> &action)
{
    auto *button = new QPushButton(title);
    button->setAutoDefault(false);
    bar->addWidget(button);
    QObject::connect(button, &QPushButton::clicked, owner, action);
    return button;
}

QVBoxLayout *kailleraPage(QTabWidget &tabs, const QString &name)
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    tabs.addTab(page, name);
    return layout;
}

QString kailleraSaveFile(QDialog &parent, const QString &folder)
{
    QFileDialog file(&parent, QObject::tr("Record Next Kaillera Game"), folder, QObject::tr("Kaillera recordings (*.krec)"));
    file.setAcceptMode(QFileDialog::AcceptSave);
    file.setDefaultSuffix("krec");
    file.selectFile("game.krec");
    return file.exec() == QDialog::Accepted ? file.selectedFiles().front() : QString{};
}

class KailleraChat : public QWidget
{
    QPlainTextEdit *transcript;
    QLineEdit *input;
    QPushButton *send_button;
    std::vector<std::string> shown;
public:
    KailleraChat(bool room, const Dispatch &onCore)
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        transcript = new QPlainTextEdit;
        transcript->setReadOnly(true);
        layout->addWidget(transcript);
        auto *composer = new QHBoxLayout;
        layout->addLayout(composer);
        input = new QLineEdit;
        input->setMaxLength(240);
        input->setPlaceholderText(room ? tr("Message the room") : tr("Message the lobby"));
        composer->addWidget(input);
        auto send = [this, room, onCore] {
            const auto text = input->text().toStdString();
            if (!text.empty())
            {
                onCore([&] { S9xKailleraSendRoomOrLobbyChat(text, room); });
                input->clear();
            }
        };
        send_button = kailleraButton(composer, this, tr("Send"), send);
        connect(input, &QLineEdit::returnPressed, this, send);
    }

    void update_chat(const std::vector<std::string> &lines, bool enabled)
    {
        input->setEnabled(enabled);
        send_button->setEnabled(enabled);
        if (lines == shown)
            return;
        shown = lines;
        QStringList text;
        for (const auto &line : lines)
            text.append(qtext(line));
        transcript->setPlainText(text.join('\n'));
        transcript->verticalScrollBar()->setValue(transcript->verticalScrollBar()->maximum());
    }
};

void browseKaillera(QDialog &parent, const Dispatch &onCore,
                     const std::function<bool(const KailleraListing &)> &connect,
                     const std::function<void(const KailleraListing &)> &favorite)
{
    const auto tr = [](const char *message) { return QObject::tr(message); };
    QDialog dialog(&parent);
    dialog.setWindowTitle(tr("Kaillera Directory"));
    dialog.resize(870, 510);
    QVBoxLayout content(&dialog);
    QTabWidget tabs;
    content.addWidget(&tabs);
    KailleraTable servers{QStringList{tr("Server"), tr("Location"), tr("Ping"), tr("Users"), tr("Games"), tr("Version"), tr("Address")}};
    KailleraTable games{QStringList{tr("Game"), tr("Emulator"), tr("Owner"), tr("Ping"), tr("Players"), tr("Server"), tr("Location"), tr("Address")}};
    tabs.addTab(&servers, tr("Master Servers"));
    tabs.addTab(&games, tr("Waiting Games"));
    QHBoxLayout bar;
    content.addLayout(&bar);
    QLabel status;
    bar.addWidget(&status, 1);
    KailleraDirectory entries[2];
    QString messages[2];
    bool requested[2]{};
    auto selected = [&]() -> KailleraListing * {
        const int page = tabs.currentIndex();
        const auto key = (page ? games : servers).selection();
        return key.empty() ? nullptr : &entries[page].entries[std::stoul(key)];
    };
    auto render = [&](int page) {
        Rows rows;
        for (size_t i = 0; i < entries[page].entries.size(); ++i)
            rows.emplace_back(std::to_string(i), KailleraBrowser::columns(entries[page].entries[i], page == 1));
        (page ? games : servers).update_rows(std::move(rows));
    };
    auto refresh = [&](int page) {
        requested[page] = true;
        S9xKailleraRequestDirectory(page == 1);
        status.setText(messages[page] = tr("Loading…"));
    };
    auto join = [&] {
        if (const auto *entry = selected())
            if (connect(*entry))
                dialog.accept();
    };
    auto *save = kailleraButton(&bar, &dialog, tr("Save Server"), [&] {
        if (const auto *entry = selected())
            favorite(*entry);
    });
    auto *ping = kailleraButton(&bar, &dialog, tr("Ping"), [&] {
        if (auto *entry = selected())
        {
            onCore([&] { entry->ping = S9xKailleraPing(entry->host, entry->port); });
            render(tabs.currentIndex());
            if (entry->ping < 0)
                status.setText(tr("No ping reply"));
        }
    });
    kailleraButton(&bar, &dialog, tr("Refresh"), [&] { refresh(tabs.currentIndex()); });
    auto *join_button = kailleraButton(&bar, &dialog, tr("Connect"), join);
    kailleraButton(&bar, &dialog, tr("Close"), [&] { dialog.reject(); });
    const auto tab_changed = QObject::connect(&tabs, &QTabWidget::currentChanged, &dialog, [&](int page) {
        if (page < 0)
            return;
        if (!requested[page])
            refresh(page);
        else
            status.setText(messages[page]);
    });
    for (auto *table : {&games, &servers})
        QObject::connect(table, &QTableWidget::cellActivated, &dialog, join);
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &dialog, [&] {
        for (int page = 0; page < 2; ++page)
            if (S9xKailleraReadDirectory(page == 1, entries[page]))
            {
                messages[page] = entries[page].error.empty() ?
                    tr(page ? "%1 waiting games" : "%1 servers").arg(entries[page].entries.size()) : qtext(entries[page].error);
                render(page);
                if (page == tabs.currentIndex())
                    status.setText(messages[page]);
            }
        const bool enabled = selected() != nullptr;
        for (auto *button : {save, ping, join_button})
            button->setEnabled(enabled);
    });
    refresh(0);
    timer.start(100);
    dialog.exec();
    QObject::disconnect(tab_changed);
}

void openKaillera(QWidget *parent, EmuApplication &app)
{
    const auto tr = [](const char *message) { return QObject::tr(message); };
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Kaillera"));
    dialog.resize(850, 585);
    QVBoxLayout content(&dialog);
    QStackedWidget screen;
    QWidget setup, connected;
    screen.addWidget(&setup);
    screen.addWidget(&connected);
    content.addWidget(&screen);
    QHBoxLayout footer;
    content.addLayout(&footer);
    QLabel status;
    footer.addWidget(&status, 1);
    kailleraButton(&footer, &dialog, tr("Close"), [&] { dialog.reject(); });
    QVBoxLayout setup_layout(&setup), connected_layout(&connected);
    setup_layout.setContentsMargins(0, 0, 0, 0);
    connected_layout.setContentsMargins(0, 0, 0, 0);
    QHBoxLayout profile;
    setup_layout.addLayout(&profile);
    QLineEdit nick("Player");
    nick.setMaxLength(31);
    nick.setMaximumWidth(200);
    profile.addWidget(new QLabel(tr("Nickname")));
    profile.addWidget(&nick);
    profile.addStretch();
    QTabWidget tabs, sessions;
    setup_layout.addWidget(&tabs);
    QHBoxLayout connection_bar;
    connected_layout.addLayout(&connection_bar);
    QLabel title;
    connection_bar.addWidget(&title, 1);
    connected_layout.addWidget(&sessions);

    auto *servers_page = kailleraPage(tabs, tr("Servers"));
    auto *peer_page = kailleraPage(tabs, tr("Peer-to-Peer"));
    auto *recordings_page = kailleraPage(tabs, tr("Recordings"));
    auto *lobby_page = kailleraPage(sessions, tr("Lobby"));
    auto *room_page = kailleraPage(sessions, tr("Game Room"));

    Dispatch onCore = [&](std::function<void()> fn) { app.emu_thread->runOnThread(std::move(fn), true); };
    auto show_error = [&](const QString &message) { QMessageBox::warning(&dialog, tr("Kaillera"), message); };
    kailleraButton(&connection_bar, &dialog, tr("Disconnect"), [&] { onCore([] { S9xKailleraDisconnect(); }); });
    QLineEdit host, peer_host;
    host.setPlaceholderText(tr("Server address"));
    peer_host.setPlaceholderText(tr("Peer address"));
    QSpinBox port, peer_port;
    for (auto *spin : {&port, &peer_port})
        spin->setRange(1, 65535);
    port.setValue(27888);
    peer_port.setValue(27886);
    QComboBox speed;
    for (int i = 1; i <= 6; ++i)
        speed.addItem(QString::fromLatin1(KailleraBrowser::speed_name(i)));
    speed.setToolTip(tr("Kaillera connection speed"));
    KailleraTable saved{QStringList{tr("Favorite Server"), tr("Address")}}, peers{QStringList{tr("Saved Peer"), tr("Address")}};
    const auto config = EmuConfig::findConfigDir();
    auto addresses = KailleraBrowser::read_addresses(config);
    auto addresses_refresh = [&] {
        Rows servers, stored_peers;
        for (size_t i = 0; i < addresses.size(); ++i)
        {
            const auto &entry = addresses[i];
            (entry.peer ? stored_peers : servers).emplace_back(std::to_string(i),
                std::vector<std::string>{entry.name, KailleraBrowser::endpoint(entry.host, entry.port)});
        }
        saved.update_rows(std::move(servers));
        peers.update_rows(std::move(stored_peers));
    };
    auto save_address = [&](KailleraBrowser::Address entry) {
        if (entry.host.empty())
            return;
        auto existing = std::find_if(addresses.begin(), addresses.end(), [&](const auto &row) {
            return row.peer == entry.peer && row.host == entry.host && row.port == entry.port;
        });
        if (existing == addresses.end())
            addresses.push_back(std::move(entry));
        else
            *existing = std::move(entry);
        if (!KailleraBrowser::save_addresses(config, addresses))
            show_error(tr("Unable to save addresses."));
        addresses_refresh();
    };
    auto remove_address = [&](KailleraTable &table) {
        const auto key = table.selection();
        if (key.empty())
            return;
        addresses.erase(addresses.begin() + std::stoul(key));
        if (!KailleraBrowser::save_addresses(config, addresses))
            show_error(tr("Unable to save addresses."));
        addresses_refresh();
    };
    auto start_server = [&] {
        bool ok = false;
        const auto address = host.text().trimmed().toStdString(), name = nick.text().trimmed().toStdString();
        const int number = port.value(), connection_speed = speed.currentIndex() + 1;
        onCore([&] { ok = S9xKailleraConnect(address, number, name, connection_speed); });
        if (!ok)
            show_error(tr("Unable to connect. Check the server address, port and nickname."));
    };
    auto start_peer = [&](bool hosting) {
        bool ok = false;
        const auto address = peer_host.text().trimmed().toStdString(), name = nick.text().trimmed().toStdString();
        const int number = peer_port.value();
        if (hosting || !address.empty())
            onCore([&] { ok = S9xKailleraOpenPeer(hosting ? "" : address, number, name); });
        if (!ok)
            show_error(tr("Load the matching ROM and check the address, port and nickname."));
    };
    QHBoxLayout server_bar, peer_bar, saved_bar, peers_bar, recording_bar, lobby_bar, room_bar;
    auto endpoint_bar = [&](QHBoxLayout &bar, QLineEdit &input, QSpinBox &number, const QString &port_label) {
        bar.addWidget(&input, 1);
        bar.addWidget(new QLabel(port_label));
        bar.addWidget(&number);
    };
    endpoint_bar(server_bar, host, port, tr("Port"));
    server_bar.addWidget(&speed);
    kailleraButton(&server_bar, &dialog, tr("Connect"), start_server);
    kailleraButton(&server_bar, &dialog, tr("Browse Servers…"), [&] {
        browseKaillera(dialog, onCore, [&](const KailleraListing &entry) {
            host.setText(qtext(entry.host));
            port.setValue(entry.port);
            const auto name = nick.text().trimmed().toStdString();
            const auto connection_speed = speed.currentIndex() + 1;
            bool ok = false;
            onCore([&] { ok = S9xKailleraConnectToListing(entry, name, connection_speed); });
            if (!ok)
                show_error(entry.emulator.empty() ? tr("Unable to connect to the server.") :
                           tr("Load the matching Snes9x++ ROM to join this waiting game."));
            return ok;
        }, [&](const KailleraListing &entry) {
            save_address({entry.server.empty() ? entry.name : entry.server, entry.host, entry.port, false});
        });
    });
    QObject::connect(&host, &QLineEdit::returnPressed, &dialog, start_server);
    servers_page->addLayout(&server_bar);
    servers_page->addWidget(&saved);
    servers_page->addLayout(&saved_bar);
    kailleraButton(&saved_bar, &dialog, tr("Save Address"), [&] {
        const auto address = host.text().trimmed().toStdString();
        save_address({address, address, port.value(), false});
    });
    kailleraButton(&saved_bar, &dialog, tr("Remove"), [&] { remove_address(saved); });
    kailleraButton(&saved_bar, &dialog, tr("Ping"), [&] {
        int ping = -1;
        const auto host_name = host.text().trimmed().toStdString();
        const int number = port.value();
        onCore([&] { ping = S9xKailleraPing(host_name, number); });
        status.setText(ping < 0 ? tr("No ping reply") : tr("%1 ms").arg(ping));
    });
    saved_bar.addStretch();
    endpoint_bar(peer_bar, peer_host, peer_port, tr("UDP port"));
    auto *join_peer = kailleraButton(&peer_bar, &dialog, tr("Join"), [&] { start_peer(false); });
    auto *host_peer = kailleraButton(&peer_bar, &dialog, tr("Host"), [&] { start_peer(true); });
    QObject::connect(&peer_host, &QLineEdit::returnPressed, &dialog, [&] { if (join_peer->isEnabled()) start_peer(false); });
    peer_page->addLayout(&peer_bar);
    peer_page->addWidget(&peers);
    peer_page->addLayout(&peers_bar);
    kailleraButton(&peers_bar, &dialog, tr("Save Address"), [&] {
        const auto address = peer_host.text().trimmed().toStdString();
        save_address({address, address, peer_port.value(), true});
    });
    kailleraButton(&peers_bar, &dialog, tr("Remove"), [&] { remove_address(peers); });
    peers_bar.addStretch();
    auto select_address = [&](KailleraTable &table, QLineEdit &input, QSpinBox &number) {
        const auto key = table.selection();
        if (!key.empty())
        {
            const auto &entry = addresses[std::stoul(key)];
            input.setText(qtext(entry.host));
            number.setValue(entry.port);
        }
    };
    QObject::connect(&saved, &QTableWidget::itemSelectionChanged, &dialog, [&] { select_address(saved, host, port); });
    QObject::connect(&peers, &QTableWidget::itemSelectionChanged, &dialog, [&] { select_address(peers, peer_host, peer_port); });
    QObject::connect(&saved, &QTableWidget::cellActivated, &dialog, start_server);
    QObject::connect(&peers, &QTableWidget::cellActivated, &dialog, [&] { if (join_peer->isEnabled()) start_peer(false); });
    addresses_refresh();

    auto library = KailleraBrowser::default_library(config);
    KailleraTable recordings{QStringList{tr("Game"), tr("Emulator"), tr("Date"), tr("Size"), tr("Comments"), tr("File")}};
    QLabel folder;
    folder.setTextInteractionFlags(Qt::TextSelectableByMouse);
    recordings_page->addWidget(&folder);
    recordings_page->addWidget(&recordings);
    recordings_page->addLayout(&recording_bar);
    auto read_recordings = [&] {
        folder.setText(qtext(library));
        Rows rows;
        for (const auto &item : KailleraBrowser::list_recordings(library))
            rows.emplace_back(item.path, KailleraBrowser::columns(item));
        recordings.update_rows(std::move(rows));
    };
    auto play = [&](const std::string &path) {
        if (path.empty())
            return;
        bool ok = false;
        onCore([&] { ok = S9xKailleraPlayRecording(path); });
        if (ok)
            dialog.accept();
        else
            show_error(tr("Unable to play this recording. Load the matching ROM first."));
    };
    auto *play_button = kailleraButton(&recording_bar, &dialog, tr("Play"), [&] { play(recordings.selection()); });
    auto *open_recording = kailleraButton(&recording_bar, &dialog, tr("Open KREC…"), [&] {
        play(QFileDialog::getOpenFileName(&dialog, tr("Open Kaillera Recording"), qtext(library),
                                         tr("Kaillera recordings (*.krec)")).toStdString());
    });
    recording_bar.addStretch();
    kailleraButton(&recording_bar, &dialog, tr("Choose Folder…"), [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Choose Recording Folder"), qtext(library));
        if (!path.isEmpty())
        {
            library = path.toStdString();
            read_recordings();
        }
    });
    kailleraButton(&recording_bar, &dialog, tr("Refresh"), read_recordings);
    QObject::connect(&recordings, &QTableWidget::cellActivated, &dialog, [&] {
        if (play_button->isEnabled())
            play(recordings.selection());
    });
    read_recordings();

    KailleraChat lobby_chat(false, onCore), room_chat(true, onCore);
    KailleraTable users{QStringList{tr("Nickname"), tr("Ping"), tr("Speed"), tr("Status")}},
                  games{QStringList{tr("Game"), tr("Emulator"), tr("Owner"), tr("Status"), tr("Players")}},
                  players{QStringList{tr("Nickname"), tr("Ping"), tr("Speed"), tr("Delay")}};
    auto *lobby_split = new QSplitter(Qt::Vertical);
    auto *lobby_top = new QSplitter(Qt::Horizontal);
    auto *room_split = new QSplitter(Qt::Horizontal);
    lobby_top->addWidget(&lobby_chat);
    lobby_top->addWidget(&users);
    lobby_top->setSizes({520, 280});
    lobby_split->addWidget(lobby_top);
    lobby_split->addWidget(&games);
    lobby_split->setSizes({260, 180});
    lobby_page->addWidget(lobby_split);
    lobby_page->addLayout(&lobby_bar);
    auto join_game = [&] {
        if (const auto key = games.selection(); !key.empty())
            onCore([&] { S9xKailleraJoinRoom(std::stoul(key)); });
    };
    QObject::connect(&games, &QTableWidget::cellActivated, &dialog, join_game);
    auto *join_room = kailleraButton(&lobby_bar, &dialog, tr("Join Game"), join_game);
    auto *new_game = kailleraButton(&lobby_bar, &dialog, tr("New Game"), [&] { onCore([] { S9xKailleraCreateRoom(); }); });
    lobby_bar.addStretch();
    room_split->addWidget(&room_chat);
    room_split->addWidget(&players);
    room_split->setSizes({520, 280});
    room_page->addWidget(room_split);
    room_page->addLayout(&room_bar);
    auto *start = kailleraButton(&room_bar, &dialog, tr("Start Game"), [&] { onCore([] { S9xKailleraStartGame(); }); });
    auto *leave = kailleraButton(&room_bar, &dialog, tr("Leave Room"), [&] { onCore([] { S9xKailleraLeaveRoom(); }); });
    auto *kick = kailleraButton(&room_bar, &dialog, tr("Kick"), [&] {
        if (auto key = players.selection(); !key.empty())
            onCore([&] { S9xKailleraKickPlayer(std::stoul(key)); });
    });
    room_bar.addStretch();
    S9xKailleraView last;
    auto *record = kailleraButton(&room_bar, &dialog, tr("Record Game…"), [&] {
        if (!last.recording_path.empty())
        {
            onCore([] { S9xKailleraRecordNextGame({}); });
            return;
        }
        KailleraBrowser::create_library(library, config);
        const auto path = kailleraSaveFile(dialog, qtext(library)).toStdString();
        if (!path.empty())
        {
            library = KailleraBrowser::parent(path);
            onCore([&] { S9xKailleraRecordNextGame(path); });
        }
    });

    onCore([&] { last = S9xKailleraGetView(); });
    auto update = [&] {
        S9xKailleraView view;
        Rows game_rows, user_rows, player_rows;
        std::vector<std::string> lobby_lines, room_lines;
        onCore([&] {
            S9xKailleraPoll();
            view = S9xKailleraGetView();
            lobby_lines = S9xKailleraLobbyChat();
            room_lines = S9xKailleraRoomChat();
            for (const auto &game : S9xKailleraRooms())
                game_rows.emplace_back(std::to_string(game.id), KailleraBrowser::columns(game));
            for (const auto &user : S9xKailleraUsers(false))
                user_rows.emplace_back(std::to_string(user.id), KailleraBrowser::columns(user, false, -1));
            for (const auto &user : S9xKailleraUsers(true))
                player_rows.emplace_back(std::to_string(user.id), KailleraBrowser::columns(user, true, view.frame_delay));
        });
        if (!last.playing && view.playing)
            dialog.accept();
        screen.setCurrentWidget(view.connected ? &connected : &setup);
        sessions.setTabVisible(0, !view.peer);
        sessions.setTabVisible(1, view.in_room || view.peer);
        if (view.peer || (view.in_room && !last.in_room))
            sessions.setCurrentIndex(1);
        else if (!view.in_room)
            sessions.setCurrentIndex(0);
        title.setText(qtext(view.address + (view.in_room && !view.room_name.empty() ? "  /  " + view.room_name : "")));
        if (view.notice != last.notice)
            status.setText(qtext(view.notice));
        lobby_chat.update_chat(lobby_lines, view.logged_in);
        room_chat.update_chat(room_lines, view.in_room);
        games.update_rows(std::move(game_rows));
        users.update_rows(std::move(user_rows));
        players.update_rows(std::move(player_rows));
        join_peer->setEnabled(view.loaded);
        host_peer->setEnabled(view.loaded);
        open_recording->setEnabled(view.loaded);
        play_button->setEnabled(view.loaded && !recordings.selection().empty());
        join_room->setEnabled(view.logged_in && view.loaded && !view.in_room && !games.selection().empty());
        new_game->setEnabled(view.logged_in && view.loaded && !view.in_room);
        start->setEnabled(view.in_room && !view.playing && (view.peer || view.hosting));
        start->setText(view.peer ? (view.ready ? tr("Unready") : tr("Ready")) : tr("Start Game"));
        leave->setText(view.peer ? tr("Leave P2P") : tr("Leave Room"));
        kick->setVisible(!view.peer);
        kick->setEnabled(view.hosting && !view.playing && !players.selection().empty());
        record->setEnabled(view.in_room && !view.playing);
        record->setText(view.recording_path.empty() ? tr("Record Game…") : tr("Cancel Recording"));
        last = view;
    };
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &dialog, update);
    update();
    if (last.in_room)
        sessions.setCurrentIndex(1);
    timer.start(100);
    dialog.exec();
}
}
