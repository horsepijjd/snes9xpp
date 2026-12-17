#import "S9xKailleraWindow.h"
#import <snes9x_framework/snes9x_framework.h>
#import <dispatch/dispatch.h>

static NSStackView *Stack(NSArray<NSView *> *views, NSUserInterfaceLayoutOrientation orientation)
{
    NSStackView *stack = [NSStackView stackViewWithViews:views];
    stack.orientation = orientation;
    stack.distribution = NSStackViewDistributionFill;
    stack.alignment = orientation == NSUserInterfaceLayoutOrientationVertical ? NSLayoutAttributeLeading : NSLayoutAttributeCenterY;
    stack.spacing = 8;
    return stack;
}

static NSStackView *Row(NSArray<NSView *> *views)
{
    return Stack(views, NSUserInterfaceLayoutOrientationHorizontal);
}

static NSView *Page(NSArray<NSView *> *views)
{
    NSView *page = [NSView new];
    NSStackView *stack = Stack(views, NSUserInterfaceLayoutOrientationVertical);
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:12],
        [stack.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-12],
        [stack.topAnchor constraintEqualToAnchor:page.topAnchor constant:12],
        [stack.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-12]
    ]];
    for (NSView *view in views)
        [view.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active = YES;
    return page;
}

static void AppendTab(NSTabView *tabs, NSString *name, NSView *view)
{
    NSTabViewItem *item = [[NSTabViewItem alloc] initWithIdentifier:name];
    item.label = name;
    item.view = view;
    [tabs addTabViewItem:item];
}

static NSTextField *Field(NSString *placeholder, NSString *value)
{
    NSTextField *field = [NSTextField textFieldWithString:value];
    field.placeholderString = placeholder;
    [field setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    return field;
}

@interface S9xKailleraGrid : NSScrollView <NSTableViewDelegate, NSTableViewDataSource>
@property(nonatomic, strong) NSTableView *table;
@property(nonatomic, copy) NSArray<NSDictionary *> *rows;
@property(nonatomic, readonly) NSDictionary *selection;
- (instancetype)initWithHeaders:(NSArray<NSString *> *)headers;
@end

@implementation S9xKailleraGrid

- (instancetype)initWithHeaders:(NSArray<NSString *> *)headers
{
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 400, 220)]))
        return nil;
    self.borderType = NSBezelBorder;
    self.hasVerticalScroller = YES;
    self.hasHorizontalScroller = YES;
    self.autohidesScrollers = YES;
    self.table = [[NSTableView alloc] initWithFrame:self.bounds];
    self.table.usesAlternatingRowBackgroundColors = YES;
    self.table.allowsMultipleSelection = NO;
    self.table.columnAutoresizingStyle = NSTableViewFirstColumnOnlyAutoresizingStyle;
    self.table.delegate = self;
    self.table.dataSource = self;
    for (NSUInteger i = 0; i < headers.count; ++i)
    {
        NSString *identifier = [@(i) stringValue];
        NSTableColumn *column = [[NSTableColumn alloc] initWithIdentifier:identifier];
        column.title = headers[i];
        column.minWidth = 52;
        column.width = i == 0 ? 185 : [column.title isEqualToString:@"Address"] ? 145 : 82;
        column.sortDescriptorPrototype = [NSSortDescriptor sortDescriptorWithKey:identifier ascending:YES];
        [self.table addTableColumn:column];
    }
    self.documentView = self.table;
    return self;
}

- (NSDictionary *)selection
{
    NSInteger row = self.table.selectedRow;
    return row >= 0 && row < self.rows.count ? self.rows[row] : nil;
}

- (void)setRows:(NSArray<NSDictionary *> *)rows
{
    if ([_rows isEqual:rows])
        return;
    NSDictionary *selection = self.selection;
    _rows = [rows copy];
    [self sortRows];
    [self.table reloadData];
    id key = selection[@"id"] ?: selection[@"path"] ?: selection[@"host"];
    if (!key)
        return;
    NSUInteger row = [_rows indexOfObjectPassingTest:^BOOL(NSDictionary *entry, NSUInteger index, BOOL *stop) {
        return [key isEqual:entry[@"id"] ?: entry[@"path"] ?: entry[@"host"]];
    }];
    if (row != NSNotFound)
        [self.table selectRowIndexes:[NSIndexSet indexSetWithIndex:row] byExtendingSelection:NO];
}

- (void)sortRows
{
    NSSortDescriptor *descriptor = self.table.sortDescriptors.firstObject;
    if (!descriptor)
        return;
    const NSUInteger index = descriptor.key.integerValue;
    _rows = [_rows sortedArrayUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        NSString *left = a[@"cells"][index];
        NSString *right = b[@"cells"][index];
        return descriptor.ascending ? [left localizedStandardCompare:right] : [right localizedStandardCompare:left];
    }];
}

- (void)tableView:(NSTableView *)table sortDescriptorsDidChange:(NSArray<NSSortDescriptor *> *)oldDescriptors
{
    [self sortRows];
    [table reloadData];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)table { return self.rows.count; }

- (NSView *)tableView:(NSTableView *)table viewForTableColumn:(NSTableColumn *)column row:(NSInteger)row
{
    NSTextField *cell = [table makeViewWithIdentifier:column.identifier owner:self];
    if (!cell)
    {
        cell = [NSTextField labelWithString:@""];
        cell.identifier = column.identifier;
        cell.lineBreakMode = NSLineBreakByTruncatingTail;
    }
    cell.stringValue = self.rows[row][@"cells"][column.identifier.integerValue];
    cell.toolTip = cell.stringValue;
    return cell;
}

@end

@interface S9xKailleraWindow () <NSWindowDelegate>
@property(nonatomic, strong) S9xEngine *engine;
@property(nonatomic, strong) NSView *setup, *session;
@property(nonatomic, strong) NSTabView *modes, *sessions;
@property(nonatomic, strong) NSTabViewItem *lobbyTab, *roomTab;
@property(nonatomic, strong) NSWindow *directory;
@property(nonatomic, strong) S9xKailleraGrid *favorites, *peers, *players, *users, *games, *recordings;
@property(nonatomic, strong) NSArray<S9xKailleraGrid *> *directoryTables;
@property(nonatomic, strong) NSArray<NSTextField *> *directoryStatus;
@property(nonatomic, strong) NSTextField *nick, *server, *serverPort, *peer, *peerPort, *status, *sessionStatus, *folderLabel;
@property(nonatomic, strong) NSTextField *lobbyInput, *roomInput;
@property(nonatomic, strong) NSTextView *lobbyTranscript, *roomTranscript;
@property(nonatomic, strong) NSPopUpButton *speed;
@property(nonatomic, strong) NSButton *start, *leave, *kick, *record, *createGameButton, *joinGame, *play, *open;
@property(nonatomic, strong) NSButton *hostPeer, *joinPeer, *lobbySend, *roomSend;
@property(nonatomic, strong) NSTimer *timer;
@property(nonatomic, strong) NSDictionary *state;
@property(nonatomic, copy) NSString *folder;
@end

@implementation S9xKailleraWindow

- (instancetype)initWithEngine:(S9xEngine *)engine
{
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 860, 565)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    if (!(self = [super initWithWindow:window]))
        return nil;
    self.engine = engine;
    window.delegate = self;
    window.releasedWhenClosed = NO;
    window.title = @"Kaillera";
    window.minSize = NSMakeSize(680, 420);
    [window center];
    [self createSetup];
    [self createSession];
    window.contentView = self.setup;
    return self;
}

- (NSButton *)button:(NSString *)title action:(SEL)action tag:(NSInteger)tag
{
    NSButton *button = [NSButton buttonWithTitle:title target:self action:action];
    button.tag = tag;
    return button;
}

- (void)showWindow:(id)sender
{
    self.state = nil;
    [self refresh];
    if (!self.timer)
    {
        self.timer = [NSTimer timerWithTimeInterval:0.15 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
        [NSRunLoop.mainRunLoop addTimer:self.timer forMode:NSRunLoopCommonModes];
    }
    [super showWindow:sender];
}

- (void)windowWillClose:(NSNotification *)notice
{
    [self.timer invalidate];
    self.timer = nil;
}

- (void)tick:(NSTimer *)timer { [self refresh]; }

- (void)message:(NSString *)message
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = message;
    [alert runModal];
}

- (void)createSetup
{
    self.nick = Field(@"Nickname", [NSUserDefaults.standardUserDefaults stringForKey:@"KailleraNickname"] ?: @"Player");
    [self.nick.widthAnchor constraintEqualToConstant:180].active = YES;
    self.modes = [NSTabView new];
    self.status = [NSTextField labelWithString:@""];
    self.setup = Page(@[Row(@[[NSTextField labelWithString:@"Nickname"], self.nick, [NSView new]]), self.modes, self.status]);

    self.server = Field(@"Server address", @"");
    self.peer = Field(@"Peer address", @"");
    self.serverPort = Field(@"Port", @"27888");
    self.peerPort = Field(@"UDP port", @"27886");
    [self.serverPort.widthAnchor constraintEqualToConstant:72].active = YES;
    [self.peerPort.widthAnchor constraintEqualToConstant:72].active = YES;
    self.speed = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [self.speed addItemsWithTitles:@[@"LAN", @"Excellent", @"Good", @"Average", @"Low", @"Bad"]];
    self.favorites = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Favorite Server", @"Address"]];
    self.peers = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Saved Peer", @"Address"]];
    self.hostPeer = [self button:@"Host" action:@selector(connect:) tag:2];
    self.joinPeer = [self button:@"Join" action:@selector(connect:) tag:1];
    AppendTab(self.modes, @"Servers", Page(@[
        Row(@[self.server, [NSTextField labelWithString:@"Port"], self.serverPort, self.speed,
              [self button:@"Connect" action:@selector(connect:) tag:0],
              [self button:@"Browse Servers…" action:@selector(openDirectory:) tag:0]]),
        self.favorites,
        Row(@[[self button:@"Save Address" action:@selector(saveAddress:) tag:0],
              [self button:@"Remove" action:@selector(removeAddress:) tag:0],
              [self button:@"Ping" action:@selector(ping:) tag:-1], [NSView new]])
    ]));
    AppendTab(self.modes, @"Peer-to-Peer", Page(@[
        Row(@[self.peer, [NSTextField labelWithString:@"UDP port"], self.peerPort, self.joinPeer, self.hostPeer]),
        self.peers,
        Row(@[[self button:@"Save Address" action:@selector(saveAddress:) tag:1],
              [self button:@"Remove" action:@selector(removeAddress:) tag:1], [NSView new]])
    ]));
    self.favorites.table.target = self;
    self.favorites.table.action = @selector(selectAddress:);
    self.favorites.table.doubleAction = @selector(openAddress:);
    self.peers.table.target = self;
    self.peers.table.action = @selector(selectAddress:);
    self.peers.table.doubleAction = @selector(openAddress:);
    [self refreshAddresses];

    self.folder = [self.engine kailleraRecordingFolder];
    self.folderLabel = [NSTextField labelWithString:self.folder];
    self.folderLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.recordings = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Game", @"Emulator", @"Date", @"Size", @"Comments", @"File"]];
    self.recordings.table.target = self;
    self.recordings.table.doubleAction = @selector(playRecording:);
    self.play = [self button:@"Play" action:@selector(playRecording:) tag:0];
    self.open = [self button:@"Open KREC…" action:@selector(playRecording:) tag:1];
    AppendTab(self.modes, @"Recordings", Page(@[self.folderLabel, self.recordings, Row(@[
        self.play, self.open, [NSView new], [self button:@"Choose Folder…" action:@selector(chooseFolder:) tag:0],
        [self button:@"Refresh" action:@selector(refreshRecordings:) tag:0]
    ])]));
    [self refreshRecordings:nil];
}

- (NSView *)chatWithRoom:(BOOL)room
{
    NSTextView *transcript = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 420, 190)];
    transcript.editable = NO;
    transcript.verticallyResizable = YES;
    transcript.autoresizingMask = NSViewWidthSizable;
    NSScrollView *scroll = [NSScrollView new];
    scroll.borderType = NSBezelBorder;
    scroll.hasVerticalScroller = YES;
    scroll.documentView = transcript;
    NSTextField *input = Field(room ? @"Message the room" : @"Message the lobby", @"");
    input.target = self;
    input.action = @selector(sendChat:);
    input.tag = room;
    NSButton *send = [self button:@"Send" action:@selector(sendChat:) tag:room];
    if (room)
    {
        self.roomInput = input;
        self.roomTranscript = transcript;
        self.roomSend = send;
    }
    else
    {
        self.lobbyInput = input;
        self.lobbyTranscript = transcript;
        self.lobbySend = send;
    }
    return Page(@[scroll, Row(@[input, send])]);
}

- (void)createSession
{
    self.sessions = [NSTabView new];
    self.sessionStatus = [NSTextField labelWithString:@""];
    self.session = Page(@[Row(@[self.sessionStatus, [NSView new], [self button:@"Disconnect" action:@selector(disconnect:) tag:0]]),
                          self.sessions]);
    self.users = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Nickname", @"Ping", @"Speed", @"Status"]];
    self.games = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Game", @"Emulator", @"Owner", @"Status", @"Players"]];
    self.games.table.target = self;
    self.games.table.doubleAction = @selector(joinGame:);
    NSSplitView *top = [NSSplitView new];
    top.vertical = YES;
    [top addArrangedSubview:[self chatWithRoom:NO]];
    [top addArrangedSubview:self.users];
    NSSplitView *lobby = [NSSplitView new];
    [lobby addArrangedSubview:top];
    [lobby addArrangedSubview:self.games];
    self.joinGame = [self button:@"Join Game" action:@selector(joinGame:) tag:0];
    self.createGameButton = [self button:@"New Game" action:@selector(newGame:) tag:0];
    AppendTab(self.sessions, @"Lobby", Page(@[lobby, Row(@[self.joinGame, self.createGameButton, [NSView new]])]));
    self.lobbyTab = self.sessions.tabViewItems.lastObject;

    NSSplitView *room = [NSSplitView new];
    room.vertical = YES;
    self.players = [[S9xKailleraGrid alloc] initWithHeaders:@[@"Nickname", @"Ping", @"Speed", @"Delay"]];
    [room addArrangedSubview:[self chatWithRoom:YES]];
    [room addArrangedSubview:self.players];
    self.start = [self button:@"Start Game" action:@selector(startGame:) tag:0];
    self.leave = [self button:@"Leave Room" action:@selector(leaveRoom:) tag:0];
    self.kick = [self button:@"Kick" action:@selector(kickPlayer:) tag:0];
    self.record = [self button:@"Record Game…" action:@selector(recordGame:) tag:0];
    AppendTab(self.sessions, @"Game Room", Page(@[room, Row(@[self.start, self.leave, self.kick, [NSView new], self.record])]));
    self.roomTab = self.sessions.tabViewItems.lastObject;
}

- (void)refresh
{
    NSDictionary *next = [self.engine kailleraView];
    BOOL connected = [next[@"connected"] boolValue];
    BOOL room = [next[@"room"] boolValue];
    BOOL peer = [next[@"peer"] boolValue];
    BOOL loaded = [next[@"loaded"] boolValue];
    BOOL playing = [next[@"playing"] boolValue];
    BOOL loggedIn = [next[@"loggedIn"] boolValue];
    BOOL hosting = [next[@"hosting"] boolValue];
    if (self.state && ![self.state[@"playing"] boolValue] && playing)
        [self close];
    NSView *screen = connected ? self.session : self.setup;
    if (self.window.contentView != screen)
        self.window.contentView = screen;
    if (!peer && ![self.sessions.tabViewItems containsObject:self.lobbyTab])
        [self.sessions insertTabViewItem:self.lobbyTab atIndex:0];
    if ((room || peer) && ![self.sessions.tabViewItems containsObject:self.roomTab])
        [self.sessions addTabViewItem:self.roomTab];
    if (peer || (room && ![self.state[@"room"] boolValue]))
        [self.sessions selectTabViewItem:self.roomTab];
    if (peer && [self.sessions.tabViewItems containsObject:self.lobbyTab])
        [self.sessions removeTabViewItem:self.lobbyTab];
    if (!(room || peer) && [self.sessions.tabViewItems containsObject:self.roomTab])
        [self.sessions removeTabViewItem:self.roomTab];

    self.status.stringValue = next[@"notice"];
    self.sessionStatus.stringValue = room ? [NSString stringWithFormat:@"%@ / %@", next[@"address"], next[@"game"]] :
                                           [NSString stringWithFormat:@"%@  %@", next[@"address"], next[@"notice"]];
    self.games.rows = next[@"games"];
    self.users.rows = next[@"users"];
    self.players.rows = next[@"players"];
    [self updateChat:self.lobbyTranscript lines:next[@"lobbyChat"]];
    [self updateChat:self.roomTranscript lines:next[@"roomChat"]];
    self.lobbyInput.enabled = self.lobbySend.enabled = loggedIn;
    self.roomInput.enabled = self.roomSend.enabled = room;
    self.open.enabled = loaded;
    self.play.enabled = loaded && self.recordings.selection != nil;
    self.hostPeer.enabled = self.joinPeer.enabled = loaded;
    self.createGameButton.enabled = loggedIn && loaded && !room;
    self.joinGame.enabled = loggedIn && loaded && !room && self.games.selection != nil;
    self.start.enabled = room && !playing && (hosting || peer);
    self.start.title = peer ? ([next[@"ready"] boolValue] ? @"Unready" : @"Ready") : @"Start Game";
    self.leave.title = peer ? @"Leave P2P" : @"Leave Room";
    self.kick.enabled = room && hosting && !playing && self.players.selection != nil;
    self.kick.hidden = peer;
    self.record.enabled = room && !playing;
    self.record.title = [next[@"recording"] length] ? @"Cancel Recording" : @"Record Game…";
    self.state = next;
}

- (void)updateChat:(NSTextView *)view lines:(NSArray<NSString *> *)lines
{
    NSString *text = [lines componentsJoinedByString:@"\n"];
    if (![text isEqualToString:view.string])
    {
        view.string = text;
        [view scrollRangeToVisible:NSMakeRange(text.length, 0)];
    }
}

- (void)sendChat:(id)sender
{
    BOOL room = [sender tag] != 0;
    NSTextField *input = room ? self.roomInput : self.lobbyInput;
    if (input.stringValue.length)
    {
        [self.engine sendKailleraMessage:input.stringValue room:room];
        input.stringValue = @"";
    }
}

- (void)connect:(NSButton *)sender
{
    [NSUserDefaults.standardUserDefaults setObject:self.nick.stringValue forKey:@"KailleraNickname"];
    NSInteger action = sender.tag;
    BOOL ok = action == 0
        ? [self.engine connectKaillera:self.server.stringValue port:self.serverPort.integerValue
                             nickname:self.nick.stringValue speed:self.speed.indexOfSelectedItem + 1]
        : (action == 2 || self.peer.stringValue.length) &&
          [self.engine openKailleraPeer:action == 2 ? @"" : self.peer.stringValue port:self.peerPort.integerValue
                               nickname:self.nick.stringValue];
    if (!ok)
        [self message:action == 0 ? @"Check the server address, port and nickname." : @"Load the matching ROM and check the peer address and port."];
    [self refresh];
}

- (void)disconnect:(id)sender { [self.engine disconnectNetplay]; [self refresh]; }
- (void)newGame:(id)sender { [self.engine createKailleraRoom]; }
- (void)startGame:(id)sender { [self.engine startKailleraGame]; }
- (void)leaveRoom:(id)sender { [self.engine leaveKailleraRoom]; }
- (void)joinGame:(id)sender
{
    if (self.games.selection && self.joinGame.enabled)
        [self.engine joinKailleraRoom:[self.games.selection[@"id"] unsignedIntValue]];
}
- (void)kickPlayer:(id)sender
{
    if (self.players.selection)
        [self.engine kickKailleraPlayer:[self.players.selection[@"id"] unsignedShortValue]];
}

- (void)openDirectory:(id)sender
{
    self.directory = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 850, 470)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
    self.directory.title = @"Kaillera Directory";
    self.directory.releasedWhenClosed = NO;
    NSTabView *tabs = [NSTabView new];
    self.directory.contentView = Page(@[tabs]);
    self.directoryTables = @[
        [[S9xKailleraGrid alloc] initWithHeaders:@[@"Server", @"Location", @"Ping", @"Users", @"Games", @"Version", @"Address"]],
        [[S9xKailleraGrid alloc] initWithHeaders:@[@"Game", @"Emulator", @"Owner", @"Ping", @"Players", @"Server", @"Location", @"Address"]]
    ];
    self.directoryStatus = @[[NSTextField labelWithString:@""], [NSTextField labelWithString:@""]];
    for (NSInteger i = 0; i < 2; ++i)
    {
        S9xKailleraGrid *grid = self.directoryTables[i];
        grid.table.tag = i;
        grid.table.target = self;
        grid.table.doubleAction = @selector(connectListing:);
        AppendTab(tabs, i == 0 ? @"Master Servers" : @"Waiting Games", Page(@[grid, Row(@[
            self.directoryStatus[i], [NSView new],
            [self button:@"Save Server" action:@selector(saveListing:) tag:i],
            [self button:@"Ping" action:@selector(ping:) tag:i],
            [self button:@"Refresh" action:@selector(refreshDirectory:) tag:i],
            [self button:@"Connect" action:@selector(connectListing:) tag:i],
            [self button:@"Close" action:@selector(closeDirectory:) tag:i]
        ])]));
        [self fetchDirectory:i];
    }
    [self.window beginSheet:self.directory completionHandler:nil];
}

- (void)closeDirectory:(id)sender
{
    [self.window endSheet:self.directory];
    self.directory = nil;
}

- (void)refreshDirectory:(NSButton *)sender { [self fetchDirectory:sender.tag]; }

- (void)fetchDirectory:(NSInteger)index
{
    NSWindow *directory = self.directory;
    self.directoryStatus[index].stringValue = @"Loading…";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *error = nil;
        NSArray *rows = [self.engine kailleraDirectory:index == 1 error:&error];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.directory == directory)
            {
                self.directoryTables[index].rows = rows;
                self.directoryStatus[index].stringValue =
                    error ?: [NSString stringWithFormat:@"%lu entries", (unsigned long)rows.count];
            }
        });
    });
}

- (void)connectListing:(id)sender
{
    NSDictionary *entry = self.directoryTables[[sender tag]].selection;
    if (!entry)
        return;
    self.server.stringValue = entry[@"host"];
    self.serverPort.stringValue = [entry[@"port"] stringValue];
    if ([self.engine connectKailleraListing:entry nickname:self.nick.stringValue speed:self.speed.indexOfSelectedItem + 1])
    {
        [self closeDirectory:nil];
        [self refresh];
    }
    else
        [self message:@"Unable to connect. For a waiting game, load the matching Snes9x++ ROM first."];
}

- (void)ping:(NSButton *)sender
{
    NSDictionary *entry = sender.tag >= 0 ? self.directoryTables[sender.tag].selection : nil;
    if (sender.tag >= 0 && !entry)
        return;
    NSInteger ping = [self.engine pingKaillera:entry ? entry[@"host"] : self.server.stringValue
                                         port:entry ? [entry[@"port"] integerValue] : self.serverPort.integerValue];
    NSString *message = ping < 0 ? @"No ping reply" : [NSString stringWithFormat:@"%ld ms", (long)ping];
    if (entry)
    {
        self.directoryStatus[sender.tag].stringValue = message;
        NSMutableArray *rows = [self.directoryTables[sender.tag].rows mutableCopy];
        NSUInteger index = [rows indexOfObjectIdenticalTo:entry];
        if (ping >= 0 && index != NSNotFound)
        {
            NSMutableDictionary *row = [entry mutableCopy];
            NSMutableArray *cells = [entry[@"cells"] mutableCopy];
            cells[sender.tag == 0 ? 2 : 3] = [@(ping) stringValue];
            row[@"cells"] = cells;
            rows[index] = row;
            self.directoryTables[sender.tag].rows = rows;
        }
    }
    else
        self.status.stringValue = message;
}

- (void)refreshAddresses
{
    NSArray *saved = [NSUserDefaults.standardUserDefaults arrayForKey:@"KailleraSavedAddresses"];
    NSMutableArray *servers = [NSMutableArray array], *peers = [NSMutableArray array];
    for (NSDictionary *entry in saved)
    {
        NSMutableDictionary *row = [entry mutableCopy];
        row[@"cells"] = @[entry[@"name"], [NSString stringWithFormat:@"%@:%@", entry[@"host"], entry[@"port"]]];
        [([entry[@"peer"] boolValue] ? peers : servers) addObject:row];
    }
    self.favorites.rows = servers;
    self.peers.rows = peers;
}

- (void)storeAddress:(NSString *)host port:(NSInteger)port name:(NSString *)name peer:(BOOL)peer
{
    if (!host.length || port < 1 || port > 65535)
        return;
    NSMutableArray *saved = [[NSUserDefaults.standardUserDefaults arrayForKey:@"KailleraSavedAddresses"] mutableCopy] ?: [NSMutableArray array];
    NSDictionary *entry = @{@"name": name ?: host, @"host": host, @"port": @(port), @"peer": @(peer)};
    [saved removeObject:entry];
    [saved addObject:entry];
    [NSUserDefaults.standardUserDefaults setObject:saved forKey:@"KailleraSavedAddresses"];
    [self refreshAddresses];
}

- (void)saveAddress:(NSButton *)sender
{
    BOOL peer = sender.tag == 1;
    [self storeAddress:(peer ? self.peer : self.server).stringValue port:(peer ? self.peerPort : self.serverPort).integerValue
                  name:nil peer:peer];
}

- (void)saveListing:(NSButton *)sender
{
    NSDictionary *entry = self.directoryTables[sender.tag].selection;
    if (entry)
        [self storeAddress:entry[@"host"] port:[entry[@"port"] integerValue]
                      name:[entry[@"server"] length] ? entry[@"server"] : entry[@"name"] peer:NO];
}

- (void)selectAddress:(NSTableView *)sender
{
    BOOL peer = sender == self.peers.table;
    NSDictionary *entry = (peer ? self.peers : self.favorites).selection;
    if (entry)
    {
        (peer ? self.peer : self.server).stringValue = entry[@"host"];
        (peer ? self.peerPort : self.serverPort).stringValue = [entry[@"port"] stringValue];
    }
}

- (void)openAddress:(NSTableView *)sender
{
    [self selectAddress:sender];
    [self connect:[self button:@"Connect" action:NULL tag:sender == self.peers.table ? 1 : 0]];
}

- (void)removeAddress:(NSButton *)sender
{
    NSDictionary *entry = (sender.tag == 1 ? self.peers : self.favorites).selection;
    if (!entry)
        return;
    NSMutableArray *saved = [[NSUserDefaults.standardUserDefaults arrayForKey:@"KailleraSavedAddresses"] mutableCopy];
    [saved removeObject:@{@"name": entry[@"name"], @"host": entry[@"host"], @"port": entry[@"port"], @"peer": entry[@"peer"]}];
    [NSUserDefaults.standardUserDefaults setObject:saved forKey:@"KailleraSavedAddresses"];
    [self refreshAddresses];
}

- (void)refreshRecordings:(id)sender
{
    self.folderLabel.stringValue = self.folder;
    self.recordings.rows = [self.engine kailleraRecordingsAt:self.folder];
}

- (void)chooseFolder:(id)sender
{
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.directoryURL = [NSURL fileURLWithPath:self.folder];
    if ([panel runModal] == NSModalResponseOK)
    {
        self.folder = panel.URL.path;
        [self refreshRecordings:nil];
    }
}

- (void)playRecording:(id)sender
{
    NSURL *source = nil;
    if ([sender tag] == 1)
    {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.allowedFileTypes = @[@"krec"];
        panel.directoryURL = [NSURL fileURLWithPath:self.folder];
        if ([panel runModal] == NSModalResponseOK)
            source = panel.URL;
    }
    else if (self.recordings.selection)
        source = [NSURL fileURLWithPath:self.recordings.selection[@"path"]];
    if (source && ![self.engine playKailleraRecording:source])
        [self message:@"Unable to play this recording. Load the matching ROM first."];
}

- (void)recordGame:(id)sender
{
    if ([self.state[@"recording"] length])
    {
        [self.engine recordNextKailleraGame:nil];
        return;
    }
    if ([self.folder isEqualToString:[self.engine kailleraRecordingFolder]])
        [NSFileManager.defaultManager createDirectoryAtPath:self.folder withIntermediateDirectories:YES attributes:nil error:nil];
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.allowedFileTypes = @[@"krec"];
    panel.directoryURL = [NSURL fileURLWithPath:self.folder];
    panel.nameFieldStringValue = @"game.krec";
    if ([panel runModal] == NSModalResponseOK)
    {
        self.folder = panel.URL.URLByDeletingLastPathComponent.path;
        [self.engine recordNextKailleraGame:panel.URL];
    }
}
@end
