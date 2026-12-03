#pragma once

#include "kaillera/browser.h"

#include <string_view>

namespace
{
class KailleraGrid : public Gtk::ScrolledWindow
{
    struct Columns : Gtk::TreeModel::ColumnRecord
    {
        Gtk::TreeModelColumn<Glib::ustring> value[8], key;
        Columns()
        {
            add(key);
            for (auto &column : value)
                add(column);
        }
    } columns;

    Glib::RefPtr<Gtk::ListStore> store = Gtk::ListStore::create(columns);
    std::vector<std::pair<std::string, std::vector<std::string>>> rows;

public:
    Gtk::TreeView tree{store};

    KailleraGrid(std::initializer_list<const char *> headers)
    {
        const std::pair<const char *, int> widths[] = {
            {_("Address"), 145}, {_("Nickname"), 96}, {_("Emulator"), 115},
            {_("Date"), 132}, {_("Comments"), 134}, {_("File"), 104},
            {_("Server"), 104}, {_("Location"), 104}, {_("Speed"), 68},
            {_("Status"), 62}, {_("Players"), 70}
        };
        int i = 0;
        for (const auto *heading : headers)
        {
            auto *cell = Gtk::manage(new Gtk::CellRendererText);
            cell->property_ellipsize() = Pango::ELLIPSIZE_END;
            auto *column = Gtk::manage(new Gtk::TreeViewColumn(heading, *cell));
            column->add_attribute(cell->property_text(), columns.value[i]);
            column->set_resizable(true);
            const auto size = std::find_if(std::begin(widths), std::end(widths), [&](const auto &width) {
                return std::string_view(heading) == width.first;
            });
            column->set_sizing(Gtk::TREE_VIEW_COLUMN_FIXED);
            column->set_fixed_width(size != std::end(widths) ? size->second : i == 0 ? 152 : 58);
            column->set_min_width(45);
            column->set_expand(i == 0);
            column->set_sort_column(columns.value[i]);
            tree.append_column(*column);
            ++i;
        }
        tree.set_enable_search(true);
        tree.set_search_column(columns.value[0].index());
        set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
        set_shadow_type(Gtk::SHADOW_IN);
        add(tree);
    }

    std::string selection()
    {
        auto row = tree.get_selection()->get_selected();
        return row ? Glib::ustring((*row)[columns.key]).raw() : std::string{};
    }

    void update(std::vector<std::pair<std::string, std::vector<std::string>>> data)
    {
        if (rows == data)
            return;
        const auto selected = selection();
        rows = std::move(data);
        store->clear();
        for (const auto &entry : rows)
        {
            auto row = store->append();
            (*row)[columns.key] = entry.first;
            for (size_t i = 0; i < entry.second.size(); ++i)
                (*row)[columns.value[i]] = Glib::ustring(entry.second[i]).make_valid();
            if (entry.first == selected)
                tree.get_selection()->select(row);
        }
    }
};

using KailleraRows = std::vector<std::pair<std::string, std::vector<std::string>>>;

Gtk::Button &kaillera_button(Gtk::Box &box, const char *title, const std::function<void()> &action)
{
    auto *button = Gtk::manage(new Gtk::Button(title));
    box.pack_start(*button, Gtk::PACK_SHRINK);
    button->signal_clicked().connect(action);
    return *button;
}

void kaillera_error(Gtk::Window &window, const char *message)
{
    Gtk::MessageDialog error(window, message, false, Gtk::MESSAGE_ERROR);
    error.run();
}

std::string kaillera_file(Gtk::Window &owner, Gtk::FileChooserAction action, const std::string &folder,
                          const char *title, const std::string &suggestion = {})
{
    Gtk::FileChooserDialog dialog(owner, title, action);
    dialog.add_button(_("Cancel"), Gtk::RESPONSE_CANCEL);
    dialog.add_button(action == Gtk::FILE_CHOOSER_ACTION_SAVE ? _("Save") : _("Choose"), Gtk::RESPONSE_OK);
    dialog.set_current_folder(folder);
    if (action != Gtk::FILE_CHOOSER_ACTION_SELECT_FOLDER)
    {
        auto filter = Gtk::FileFilter::create();
        filter->set_name(_("Kaillera recordings"));
        filter->add_pattern("*.krec");
        dialog.add_filter(filter);
    }
    if (action == Gtk::FILE_CHOOSER_ACTION_SAVE)
    {
        dialog.set_current_name(suggestion);
        dialog.set_do_overwrite_confirmation(true);
    }
    return dialog.run() == Gtk::RESPONSE_OK ? dialog.get_filename() : std::string{};
}

class KailleraChatPane : public Gtk::Box
{
    Gtk::ScrolledWindow scroll;
    Gtk::TextView transcript;
    Gtk::Box composer{Gtk::ORIENTATION_HORIZONTAL, 6};
    Gtk::Entry input;
    std::vector<std::string> shown;

public:
    explicit KailleraChatPane(bool room) : Gtk::Box(Gtk::ORIENTATION_VERTICAL, 6)
    {
        transcript.set_editable(false);
        transcript.set_cursor_visible(false);
        transcript.set_wrap_mode(Gtk::WRAP_WORD_CHAR);
        transcript.set_left_margin(8);
        transcript.set_right_margin(8);
        scroll.set_shadow_type(Gtk::SHADOW_IN);
        scroll.set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
        scroll.add(transcript);
        pack_start(scroll);
        input.set_placeholder_text(room ? _("Message the room") : _("Message the lobby"));
        input.set_max_length(240);
        composer.pack_start(input);
        auto send = [this, room] {
            if (!input.get_text().empty())
            {
                S9xKailleraSendRoomOrLobbyChat(input.get_text().raw(), room);
                input.set_text("");
            }
        };
        input.signal_activate().connect(send);
        kaillera_button(composer, _("Send"), send);
        pack_start(composer, Gtk::PACK_SHRINK);
    }

    void update(const std::vector<std::string> &lines, bool enabled)
    {
        composer.set_sensitive(enabled);
        if (lines == shown)
            return;
        shown = lines;
        std::string text;
        for (const auto &line : lines)
            text += line + '\n';
        auto buffer = transcript.get_buffer();
        buffer->set_text(Glib::ustring(text).make_valid());
        auto end = buffer->end();
        transcript.scroll_to(end);
    }
};

void browse_kaillera(Gtk::Window &parent, const std::function<bool(const KailleraListing &)> &connect,
                    const std::function<void(const KailleraListing &)> &favorite)
{
    Gtk::Dialog dialog(_("Kaillera Directory"), parent, true);
    dialog.set_default_size(850, 480);
    dialog.add_button(_("Close"), Gtk::RESPONSE_CLOSE);
    auto &content = *dialog.get_content_area();
    content.set_border_width(10);
    content.set_spacing(8);
    Gtk::Notebook pages;
    KailleraGrid servers{_("Server"), _("Location"), _("Ping"), _("Users"), _("Games"), _("Version"), _("Address")};
    KailleraGrid games{_("Game"), _("Emulator"), _("Owner"), _("Ping"), _("Players"), _("Server"), _("Location"), _("Address")};
    pages.append_page(servers, _("Master Servers"));
    pages.append_page(games, _("Waiting Games"));
    content.pack_start(pages);
    Gtk::Label result(""), counts[2];
    result.set_xalign(0);
    Gtk::Box bar(Gtk::ORIENTATION_HORIZONTAL, 6);
    content.pack_start(bar, Gtk::PACK_SHRINK);
    bar.pack_start(result);
    KailleraDirectory listing[2];
    bool requested[2]{};
    auto table = [&]() -> KailleraGrid & { return pages.get_current_page() == 1 ? games : servers; };
    auto selected = [&]() -> KailleraListing * {
        auto key = table().selection();
        if (key.empty())
            return nullptr;
        return &listing[pages.get_current_page()].entries[std::stoul(key)];
    };
    auto load = [&](int page) {
        requested[page] = true;
        S9xKailleraRequestDirectory(page == 1);
        counts[page].set_text(_("Loading…"));
        result.set_text(counts[page].get_text());
    };
    auto render = [&](int page) {
        KailleraRows rows;
        for (size_t i = 0; i < listing[page].entries.size(); ++i)
            rows.emplace_back(std::to_string(i), KailleraBrowser::columns(listing[page].entries[i], page == 1));
        (page == 1 ? games : servers).update(std::move(rows));
    };
    auto join = [&] {
        if (const auto *entry = selected())
            if (connect(*entry))
                dialog.response(Gtk::RESPONSE_ACCEPT);
    };
    for (auto *grid : {&servers, &games})
        grid->tree.signal_row_activated().connect([&](const Gtk::TreeModel::Path &, Gtk::TreeViewColumn *) { join(); });
    auto &save = kaillera_button(bar, _("Save Server"), [&] {
        if (const auto *entry = selected())
            favorite(*entry);
    });
    auto &ping = kaillera_button(bar, _("Ping"), [&] {
        if (auto *entry = selected())
        {
            entry->ping = S9xKailleraPing(entry->host, entry->port);
            render(pages.get_current_page());
            if (entry->ping < 0)
                result.set_text(_("No ping reply"));
        }
    });
    kaillera_button(bar, _("Refresh"), [&] { load(pages.get_current_page()); });
    auto &join_button = kaillera_button(bar, _("Connect"), join);
    join_button.get_style_context()->add_class("suggested-action");
    auto page_changed = pages.signal_switch_page().connect([&](Gtk::Widget *, guint page) {
        if (!requested[page])
            load(page);
        else
            result.set_text(counts[page].get_text());
    });
    auto timer = Glib::signal_timeout().connect([&] {
        for (int page = 0; page < 2; ++page)
            if (S9xKailleraReadDirectory(page == 1, listing[page]))
            {
                counts[page].set_text(listing[page].error.empty() ?
                    Glib::ustring::compose(page == 1 ? _("%1 waiting games") : _("%1 servers"), listing[page].entries.size()) :
                    Glib::ustring(listing[page].error));
                render(page);
                if (page == pages.get_current_page())
                    result.set_text(counts[page].get_text());
            }
        const bool enabled = selected() != nullptr;
        for (auto *button : {&join_button, &save, &ping})
            button->set_sensitive(enabled);
        return true;
    }, 100);
    dialog.show_all();
    if (!requested[0])
        load(0);
    dialog.run();
    timer.disconnect();
    page_changed.disconnect();
}

void open_kaillera(Gtk::Window &parent)
{
    Gtk::Dialog dialog(_("Kaillera"), parent, true);
    dialog.set_default_size(830, 565);
    dialog.add_button(_("Close"), Gtk::RESPONSE_CLOSE);
    auto &content = *dialog.get_content_area();
    content.set_border_width(12);
    content.set_spacing(8);

    Gtk::Stack screen;
    Gtk::Box setup(Gtk::ORIENTATION_VERTICAL, 8), connected(Gtk::ORIENTATION_VERTICAL, 8);
    screen.add(setup, "setup");
    screen.add(connected, "connected");
    content.pack_start(screen);
    Gtk::Label status;
    status.set_xalign(0);
    content.pack_start(status, Gtk::PACK_SHRINK);

    Gtk::Notebook pages, sessions;
    Gtk::Box server_page(Gtk::ORIENTATION_VERTICAL, 8), peer_page(Gtk::ORIENTATION_VERTICAL, 8),
             records_page(Gtk::ORIENTATION_VERTICAL, 8), lobby_page(Gtk::ORIENTATION_VERTICAL, 8),
             room_page(Gtk::ORIENTATION_VERTICAL, 8);
    Gtk::Box profile(Gtk::ORIENTATION_HORIZONTAL, 6), connection_bar(Gtk::ORIENTATION_HORIZONTAL, 6);
    Gtk::Label nick_label(_("Nickname")), connection_title;
    Gtk::Entry nick;
    nick.set_max_length(31);
    nick.set_text(Settings.NetplayUsername[0] ? Settings.NetplayUsername : "Player");
    profile.pack_start(nick_label, Gtk::PACK_SHRINK);
    profile.pack_start(nick, Gtk::PACK_SHRINK);
    setup.pack_start(profile, Gtk::PACK_SHRINK);
    setup.pack_start(pages);
    pages.append_page(server_page, _("Servers"));
    pages.append_page(peer_page, _("Peer-to-Peer"));
    pages.append_page(records_page, _("Recordings"));
    connection_title.set_xalign(0);
    connection_bar.pack_start(connection_title);
    kaillera_button(connection_bar, _("Disconnect"), [] { S9xKailleraDisconnect(); });
    connected.pack_start(connection_bar, Gtk::PACK_SHRINK);
    connected.pack_start(sessions);
    sessions.append_page(lobby_page, _("Lobby"));
    sessions.append_page(room_page, _("Game Room"));

    Gtk::Entry host, peer_host;
    host.set_placeholder_text(_("Server address"));
    peer_host.set_placeholder_text(_("Peer address"));
    Gtk::SpinButton port, peer_port;
    for (auto *spin : {&port, &peer_port})
    {
        spin->set_range(1, 65535);
        spin->set_increments(1, 100);
    }
    port.set_value(27888);
    peer_port.set_value(27886);
    Gtk::ComboBoxText speed;
    for (int i = 1; i <= 6; ++i)
        speed.append(KailleraBrowser::speed_name(i));
    speed.set_active(0);
    KailleraGrid saved{_("Favorite Server"), _("Address")}, peers{_("Saved Peer"), _("Address")};
    const auto config = get_config_dir();
    auto addresses = KailleraBrowser::read_addresses(config);
    auto addresses_refresh = [&] {
        KailleraRows servers, stored_peers;
        for (size_t i = 0; i < addresses.size(); ++i)
        {
            const auto &entry = addresses[i];
            (entry.peer ? stored_peers : servers).emplace_back(std::to_string(i),
                std::vector<std::string>{entry.name, KailleraBrowser::endpoint(entry.host, entry.port)});
        }
        saved.update(std::move(servers));
        peers.update(std::move(stored_peers));
    };
    auto save_address = [&](KailleraBrowser::Address entry) {
        if (entry.host.empty())
            return;
        const auto existing = std::find_if(addresses.begin(), addresses.end(), [&](const auto &saved_entry) {
            return saved_entry.peer == entry.peer && saved_entry.host == entry.host && saved_entry.port == entry.port;
        });
        if (existing == addresses.end())
            addresses.push_back(std::move(entry));
        else
            *existing = std::move(entry);
        if (!KailleraBrowser::save_addresses(config, addresses))
            kaillera_error(dialog, _("Unable to save addresses."));
        addresses_refresh();
    };
    auto remove_address = [&](KailleraGrid &grid) {
        if (auto key = grid.selection(); !key.empty())
        {
            addresses.erase(addresses.begin() + std::stoul(key));
            if (!KailleraBrowser::save_addresses(config, addresses))
                kaillera_error(dialog, _("Unable to save addresses."));
            addresses_refresh();
        }
    };
    auto start_server = [&] {
        port.update();
        if (!S9xKailleraConnect(host.get_text().raw(), port.get_value_as_int(), nick.get_text().raw(), speed.get_active_row_number() + 1))
            kaillera_error(dialog, _("Unable to connect. Check the server address, port and nickname."));
    };
    auto start_peer = [&](bool hosting) {
        peer_port.update();
        if ((!hosting && peer_host.get_text().empty()) ||
            !S9xKailleraOpenPeer(hosting ? "" : peer_host.get_text().raw(), peer_port.get_value_as_int(), nick.get_text().raw()))
            kaillera_error(dialog, _("Load the matching ROM and check the address, port and nickname."));
    };
    Gtk::Box server_controls(Gtk::ORIENTATION_HORIZONTAL, 6), peer_controls(Gtk::ORIENTATION_HORIZONTAL, 6),
             saved_bar(Gtk::ORIENTATION_HORIZONTAL, 6), peers_bar(Gtk::ORIENTATION_HORIZONTAL, 6),
             records_bar(Gtk::ORIENTATION_HORIZONTAL, 6), lobby_bar(Gtk::ORIENTATION_HORIZONTAL, 6),
             room_bar(Gtk::ORIENTATION_HORIZONTAL, 6);
    Gtk::Label server_port_label(_("Port")), peer_port_label(_("UDP port"));
    server_controls.pack_start(host);
    server_controls.pack_start(server_port_label, Gtk::PACK_SHRINK);
    server_controls.pack_start(port, Gtk::PACK_SHRINK);
    server_controls.pack_start(speed, Gtk::PACK_SHRINK);
    kaillera_button(server_controls, _("Connect"), start_server).get_style_context()->add_class("suggested-action");
    kaillera_button(server_controls, _("Browse Servers…"), [&] {
        browse_kaillera(dialog, [&](const KailleraListing &entry) {
            host.set_text(entry.host);
            port.set_value(entry.port);
            if (S9xKailleraConnectToListing(entry, nick.get_text().raw(), speed.get_active_row_number() + 1))
                return true;
            kaillera_error(dialog, entry.emulator.empty() ? _("Unable to connect to the server.") :
                          _("Load the matching Snes9x++ ROM to join this waiting game."));
            return false;
        }, [&](const KailleraListing &entry) {
            save_address({entry.server.empty() ? entry.name : entry.server, entry.host, entry.port, false});
        });
    });
    host.signal_activate().connect(start_server);
    server_page.pack_start(server_controls, Gtk::PACK_SHRINK);
    server_page.pack_start(saved);
    server_page.pack_start(saved_bar, Gtk::PACK_SHRINK);
    kaillera_button(saved_bar, _("Save Address"), [&] {
        port.update();
        save_address({host.get_text().raw(), host.get_text().raw(), port.get_value_as_int(), false});
    });
    kaillera_button(saved_bar, _("Remove"), [&] { remove_address(saved); });
    kaillera_button(saved_bar, _("Ping"), [&] {
        port.update();
        const int ping = S9xKailleraPing(host.get_text().raw(), port.get_value_as_int());
        status.set_text(ping < 0 ? Glib::ustring(_("No ping reply")) : Glib::ustring::compose(_("%1 ms"), ping));
    });
    peer_controls.pack_start(peer_host);
    peer_controls.pack_start(peer_port_label, Gtk::PACK_SHRINK);
    peer_controls.pack_start(peer_port, Gtk::PACK_SHRINK);
    auto &join_peer = kaillera_button(peer_controls, _("Join"), [&] { start_peer(false); });
    auto &host_peer = kaillera_button(peer_controls, _("Host"), [&] { start_peer(true); });
    peer_host.signal_activate().connect([&] { if (join_peer.get_sensitive()) start_peer(false); });
    peer_page.pack_start(peer_controls, Gtk::PACK_SHRINK);
    peer_page.pack_start(peers);
    peer_page.pack_start(peers_bar, Gtk::PACK_SHRINK);
    kaillera_button(peers_bar, _("Save Address"), [&] {
        peer_port.update();
        save_address({peer_host.get_text().raw(), peer_host.get_text().raw(), peer_port.get_value_as_int(), true});
    });
    kaillera_button(peers_bar, _("Remove"), [&] { remove_address(peers); });
    auto address_selected = [&](KailleraGrid &grid, Gtk::Entry &input, Gtk::SpinButton &number) {
        if (const auto key = grid.selection(); !key.empty())
        {
            const auto &entry = addresses[std::stoul(key)];
            input.set_text(entry.host);
            number.set_value(entry.port);
        }
    };
    saved.tree.get_selection()->signal_changed().connect([&] { address_selected(saved, host, port); });
    peers.tree.get_selection()->signal_changed().connect([&] { address_selected(peers, peer_host, peer_port); });
    saved.tree.signal_row_activated().connect([&](const auto &, auto *) { start_server(); });
    peers.tree.signal_row_activated().connect([&](const auto &, auto *) { if (join_peer.get_sensitive()) start_peer(false); });
    addresses_refresh();

    KailleraGrid recordings{_("Game"), _("Emulator"), _("Date"), _("Size"), _("Comments"), _("File")};
    auto library = KailleraBrowser::default_library(config);
    Gtk::Label folder;
    folder.set_xalign(0);
    folder.set_ellipsize(Pango::ELLIPSIZE_MIDDLE);
    auto read_recordings = [&] {
        folder.set_text(Glib::ustring(library).make_valid());
        KailleraRows rows;
        for (const auto &item : KailleraBrowser::list_recordings(library))
            rows.emplace_back(item.path, KailleraBrowser::columns(item));
        recordings.update(std::move(rows));
    };
    auto play = [&](const std::string &path) {
        if (path.empty())
            return;
        if (S9xKailleraPlayRecording(path))
            dialog.response(Gtk::RESPONSE_ACCEPT);
        else
            kaillera_error(dialog, _("Unable to play this recording. Load the matching ROM first."));
    };
    records_page.pack_start(folder, Gtk::PACK_SHRINK);
    records_page.pack_start(recordings);
    records_page.pack_start(records_bar, Gtk::PACK_SHRINK);
    auto &play_button = kaillera_button(records_bar, _("Play"), [&] { play(recordings.selection()); });
    auto &open_button = kaillera_button(records_bar, _("Open KREC…"), [&] {
        play(kaillera_file(dialog, Gtk::FILE_CHOOSER_ACTION_OPEN, library, _("Open Kaillera Recording")));
    });
    kaillera_button(records_bar, _("Choose Folder…"), [&] {
        const auto path = kaillera_file(dialog, Gtk::FILE_CHOOSER_ACTION_SELECT_FOLDER, library, _("Choose Recording Folder"));
        if (!path.empty())
        {
            library = path;
            read_recordings();
        }
    });
    kaillera_button(records_bar, _("Refresh"), read_recordings);
    recordings.tree.signal_row_activated().connect([&](const auto &, auto *) { if (play_button.get_sensitive()) play(recordings.selection()); });
    read_recordings();

    Gtk::Paned lobby_split(Gtk::ORIENTATION_VERTICAL), lobby_top(Gtk::ORIENTATION_HORIZONTAL),
               room_split(Gtk::ORIENTATION_HORIZONTAL);
    KailleraChatPane lobby_chat(false), room_chat(true);
    KailleraGrid users{_("Nickname"), _("Ping"), _("Speed"), _("Status")},
                 games{_("Game"), _("Emulator"), _("Owner"), _("Status"), _("Players")},
                 players{_("Nickname"), _("Ping"), _("Speed"), _("Delay")};
    lobby_top.pack1(lobby_chat, true, false);
    lobby_top.pack2(users, false, false);
    lobby_top.set_position(520);
    lobby_split.pack1(lobby_top, true, false);
    lobby_split.pack2(games, true, false);
    lobby_split.set_position(265);
    lobby_page.pack_start(lobby_split);
    lobby_page.pack_start(lobby_bar, Gtk::PACK_SHRINK);
    auto join_game = [&] {
        if (auto key = games.selection(); !key.empty())
            S9xKailleraJoinRoom(std::stoul(key));
    };
    games.tree.signal_row_activated().connect([&](const auto &, auto *) { join_game(); });
    auto &join_room = kaillera_button(lobby_bar, _("Join Game"), join_game);
    auto &new_game = kaillera_button(lobby_bar, _("New Game"), [] { S9xKailleraCreateRoom(); });
    room_split.pack1(room_chat, true, false);
    room_split.pack2(players, false, false);
    room_split.set_position(520);
    room_page.pack_start(room_split);
    room_page.pack_start(room_bar, Gtk::PACK_SHRINK);
    auto &start = kaillera_button(room_bar, _("Start Game"), [] { S9xKailleraStartGame(); });
    auto &leave = kaillera_button(room_bar, _("Leave Room"), [] { S9xKailleraLeaveRoom(); });
    auto &kick = kaillera_button(room_bar, _("Kick"), [&] {
        if (auto key = players.selection(); !key.empty())
            S9xKailleraKickPlayer(std::stoul(key));
    });
    auto &record = kaillera_button(room_bar, _("Record Game…"), [&] {
        if (!S9xKailleraGetView().recording_path.empty())
        {
            S9xKailleraRecordNextGame({});
            return;
        }
        KailleraBrowser::create_library(library, config);
        const auto path = kaillera_file(dialog, Gtk::FILE_CHOOSER_ACTION_SAVE, library,
                                       _("Record Next Kaillera Game"), "game.krec");
        if (!path.empty())
        {
            library = KailleraBrowser::parent(path);
            S9xKailleraRecordNextGame(path);
        }
    });

    auto last = S9xKailleraGetView();
    screen.set_visible_child(last.connected ? "connected" : "setup");
    auto refresh = Glib::signal_timeout().connect([&] {
        S9xKailleraPoll();
        const auto view = S9xKailleraGetView();
        if (!last.playing && view.playing)
            dialog.response(Gtk::RESPONSE_ACCEPT);
        screen.set_visible_child(view.connected ? "connected" : "setup");
        lobby_page.set_visible(!view.peer);
        room_page.set_visible(view.in_room || view.peer);
        if (view.in_room && !last.in_room)
            sessions.set_current_page(1);
        else if (view.peer)
            sessions.set_current_page(1);
        else if (!view.in_room)
            sessions.set_current_page(0);
        join_peer.set_sensitive(view.loaded);
        host_peer.set_sensitive(view.loaded);
        open_button.set_sensitive(view.loaded);
        play_button.set_sensitive(view.loaded && !recordings.selection().empty());
        join_room.set_sensitive(view.logged_in && view.loaded && !view.in_room && !games.selection().empty());
        new_game.set_sensitive(view.logged_in && view.loaded && !view.in_room);
        start.set_sensitive(view.in_room && !view.playing && (view.peer || view.hosting));
        start.set_label(view.peer ? (view.ready ? _("Unready") : _("Ready")) : _("Start Game"));
        kick.set_visible(!view.peer);
        kick.set_sensitive(view.hosting && !view.playing && !players.selection().empty());
        leave.set_label(view.peer ? _("Leave P2P") : _("Leave Room"));
        record.set_sensitive(view.in_room && !view.playing);
        record.set_label(view.recording_path.empty() ? _("Record Game…") : _("Cancel Recording"));
        connection_title.set_text(Glib::ustring(view.address +
            (view.in_room && !view.room_name.empty() ? "  /  " + view.room_name : "")).make_valid());
        if (last.notice != view.notice)
            status.set_text(Glib::ustring(view.notice).make_valid());
        lobby_chat.update(S9xKailleraLobbyChat(), view.logged_in);
        room_chat.update(S9xKailleraRoomChat(), view.in_room);
        KailleraRows game_rows, user_rows, player_rows;
        for (const auto &game : S9xKailleraRooms())
            game_rows.emplace_back(std::to_string(game.id), KailleraBrowser::columns(game));
        for (const auto &user : S9xKailleraUsers(false))
            user_rows.emplace_back(std::to_string(user.id), KailleraBrowser::columns(user, false, -1));
        for (const auto &user : S9xKailleraUsers(true))
            player_rows.emplace_back(std::to_string(user.id), KailleraBrowser::columns(user, true, view.frame_delay));
        games.update(std::move(game_rows));
        users.update(std::move(user_rows));
        players.update(std::move(player_rows));
        last = view;
        return true;
    }, 100);
    dialog.show_all();
    if (last.in_room)
        sessions.set_current_page(1);
    dialog.run();
    refresh.disconnect();
}
}
