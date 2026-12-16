/*****************************************************************************\
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
\*****************************************************************************/

/***********************************************************************************
  SNES9X for Mac OS (c) Copyright John Stiles

  Snes9x for Mac OS X

  (c) Copyright 2001 - 2011  zones
  (c) Copyright 2002 - 2005  107
  (c) Copyright 2002         PB1400c
  (c) Copyright 2004         Alexander and Sander
  (c) Copyright 2004 - 2005  Steven Seeger
  (c) Copyright 2005         Ryan Vogt
  (c) Copyright 2019 - 2022  Michael Donald Buckley
 ***********************************************************************************/

#import <Carbon/Carbon.h>
#import "AppDelegate.h"
#import "S9xKailleraWindow.h"
#import "S9xPreferencesConstants.h"
#import "S9xCheatFinderViewController.h"
#import "S9xOpenMultipleViewController.h"

NSWindowFrameAutosaveName const kMainWindowIdentifier = @"s9xMainWindow";
NSWindowFrameAutosaveName const kCheatsWindowIdentifier = @"s9xCheatsWindow";
NSWindowFrameAutosaveName const kCheatFinderWindowIdentifier = @"s9xCheatFinderWindow";

extern void S9xDesktopNetplay(NSString *command);

@interface AppDelegate () <S9xCheatFinderDelegate>
@property (nonatomic, strong) S9xKailleraWindow *kailleraWindow;
@property (nonatomic, copy) NSString *matterbridgeToken;
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)aNotification {
    self.s9xEngine = [S9xEngine new];
    self.s9xEngine.inputDelegate = self;
    [self setupDefaults];
    [NSUserDefaults.standardUserDefaults registerDefaults:@{
        @"PlayMovieChat": @YES, @"KailleraTransferSRAM": @YES
    }];
    [self.s9xEngine applyMovieChatPreferences:NSUserDefaults.standardUserDefaults];
    [self.s9xEngine setUseZSNESText:[NSUserDefaults.standardUserDefaults boolForKey:@"UseZSNESText"]];
    [self setupNetplayMenu];
    [self importRecentItems];

    NSWindow *gameWindow = [[NSWindow alloc] initWithContentRect:s9xView.frame styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];

    gameWindow.contentView.wantsLayer = YES;
    gameWindow.contentView.layer.backgroundColor = NSColor.blackColor.CGColor;

    gameWindow.title = @"Snes9x";
    gameWindow.restorationClass = [self class];
    gameWindow.frameAutosaveName = kMainWindowIdentifier;
    gameWindow.releasedWhenClosed = NO;
    gameWindow.backgroundColor = NSColor.clearColor;

    if ( ![gameWindow setFrameUsingName:kMainWindowIdentifier] )
    {
        [gameWindow center];
    }

    self.gameWindow = gameWindow;

    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowWillCloseNotification object:gameWindow queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *notification)
    {
        [self.s9xEngine quit];
    }];

    [self resetWindow];
}

- (void)applicationWillTerminate:(NSNotification *)aNotification {
    [self.s9xEngine quit];
}

- (void)setupNetplayMenu
{
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"Netplay" action:NULL keyEquivalent:@""];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:item.title];
    item.submenu = menu;
    [NSApp.mainMenu addItem:item];

    for (NSString *command in @[@"Connect to Server...", @"Disconnect from Server", @"Act as Server",
                                @"Waiting Games...", @"Start Game", @"Session...", @"Options..."])
    {
        NSMenuItem *entry = [menu addItemWithTitle:command action:@selector(desktopNetplay:) keyEquivalent:@""];
        entry.target = self;
    }
    [menu addItem:NSMenuItem.separatorItem];
    NSArray *commands = @[
        @[@"Connect to TCP Netplay…", NSStringFromSelector(@selector(connectTCPNetplay:)), @""],
        @[@"Kaillera Client…", NSStringFromSelector(@selector(connectKaillera:)), @""],
        @[@"Disconnect", NSStringFromSelector(@selector(disconnectKaillera:)), @""],
        @[@"Sync Kaillera SRAM", NSStringFromSelector(@selector(syncKailleraSRAM:)), @""],
        @[@"Send Chat…", NSStringFromSelector(@selector(sendKailleraChat:)), @"t"],
        @[@"Chat Options…", NSStringFromSelector(@selector(showChatOptions:)), @""]
    ];
    for (NSArray<NSString *> *command in commands)
    {
        NSMenuItem *entry = [menu addItemWithTitle:command[0] action:NSSelectorFromString(command[1])
                                   keyEquivalent:command[2]];
        entry.target = self;
    }
    [menu addItem:NSMenuItem.separatorItem];
    NSArray *preferences = @[
        @[@"Transfer Kaillera SRAM", @"KailleraTransferSRAM"],
        @[@"Disable Kaillera Savestate Transfers", @"KailleraDisableStateTransfer"],
        @[@"Allow Client SRAM Saves", @"AllowNetplaySRAMSave"],
        @[@"Save Cheats in the Legacy Format", @"UseOldCheatsFormat"],
        @[@"Hide Netplay Chat", @"HideNetplayChat"],
        @[@"Record Chat Subtitles", @"RecordMovieChat"],
        @[@"Play Chat Subtitles", @"PlayMovieChat"],
        @[@"Record Netplay Movies", @"AutoRecordNetplayMovie"],
        @[@"Stop Recording on Disconnect", @"AutoStopMovieOnNetplayEnd"],
        @[@"Record Automatically on ROM Load", @"AutoRecordMovieOnLoad"]
    ];
    for (NSArray<NSString *> *preference in preferences)
    {
        NSMenuItem *entry = [menu addItemWithTitle:preference[0] action:@selector(toggleMovieChatPreference:) keyEquivalent:@""];
        entry.target = self;
        entry.representedObject = preference[1];
        entry.state = [NSUserDefaults.standardUserDefaults boolForKey:preference[1]] ? NSOnState : NSOffState;
    }

    NSMenu *file = [NSApp.mainMenu itemWithTitle:@"File"].submenu;
    NSMenuItem *saveROM = [file addItemWithTitle:@"Save Current ROM…" action:@selector(saveCurrentROM:) keyEquivalent:@""];
    saveROM.target = self;
    NSMenuItem *exportMovie = [file addItemWithTitle:@"Export SMV to AVI…" action:@selector(exportMovieToAVI:) keyEquivalent:@""];
    exportMovie.target = self;
}

- (void)desktopNetplay:(NSMenuItem *)item
{
    S9xDesktopNetplay(item.title);
}

- (void)toggleMovieChatPreference:(NSMenuItem *)item
{
    BOOL checked = item.state == NSOffState;
    item.state = checked ? NSOnState : NSOffState;
    [NSUserDefaults.standardUserDefaults setBool:checked forKey:item.representedObject];
    [self.s9xEngine applyMovieChatPreferences:NSUserDefaults.standardUserDefaults];
}

- (void)connectKaillera:(id)sender
{
    if (!self.kailleraWindow)
        self.kailleraWindow = [[S9xKailleraWindow alloc] initWithEngine:self.s9xEngine];
    [self.kailleraWindow showWindow:sender];
}

- (void)connectTCPNetplay:(id)sender
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = @"Connect to TCP Netplay";
    alert.informativeText = @"Load the game's ROM before connecting.";
    [alert addButtonWithTitle:@"Connect"];
    [alert addButtonWithTitle:@"Cancel"];
    NSView *form = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 260, 88)];
    NSTextField *host = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 64, 260, 24)];
    host.placeholderString = @"Server address";
    NSTextField *port = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 32, 260, 24)];
    port.stringValue = @"6096";
    NSTextField *nickname = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    nickname.stringValue = @"Player";
    [form addSubview:host];
    [form addSubview:port];
    [form addSubview:nickname];
    alert.accessoryView = form;
    alert.window.initialFirstResponder = host;
    if ([alert runModal] == NSAlertFirstButtonReturn &&
        ![self.s9xEngine connectTCPNetplay:host.stringValue port:port.integerValue nickname:nickname.stringValue])
    {
        NSAlert *error = [NSAlert new];
        error.messageText = @"Unable to connect to the server.";
        [error runModal];
    }
}

- (void)disconnectKaillera:(id)sender { [self.s9xEngine disconnectNetplay]; }

- (void)syncKailleraSRAM:(id)sender { [self.s9xEngine syncKailleraSRAM]; }

- (void)sendKailleraChat:(id)sender
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = @"Netplay Chat";
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 280, 24)];
    alert.accessoryView = field;
    [alert addButtonWithTitle:@"Send"];
    [alert addButtonWithTitle:@"Cancel"];
    alert.window.initialFirstResponder = field;
    if ([alert runModal] == NSAlertFirstButtonReturn)
        [self.s9xEngine sendKailleraChat:field.stringValue];
}

- (void)showChatOptions:(id)sender
{
    NSDictionary *state = [self.s9xEngine matterbridgeState];
    if (!state)
        return;

    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    NSAlert *alert = [NSAlert new];
    alert.messageText = @"Chat Options";
    alert.informativeText = state[@"status"];
    [alert addButtonWithTitle:@"Apply"];
    [alert addButtonWithTitle:@"Cancel"];

    NSView *fields = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 380, 130)];
    NSButton *enabled = [NSButton checkboxWithTitle:@"Enable Matterbridge for this session" target:nil action:NULL];
    enabled.frame = NSMakeRect(0, 108, 380, 22);
    enabled.state = [state[@"enabled"] boolValue] ? NSOnState : NSOffState;
    [fields addSubview:enabled];
    NSTextField *description = [NSTextField labelWithString:@"Share in-game chat with the channels in this gateway."];
    description.frame = NSMakeRect(0, 86, 380, 18);
    [fields addSubview:description];
    NSTextField *url = [[NSTextField alloc] initWithFrame:NSMakeRect(110, 57, 270, 22)];
    url.stringValue = [defaults stringForKey:@"MatterbridgeUrl"] ?: @"http://127.0.0.1:4242";
    NSTextField *gateway = [[NSTextField alloc] initWithFrame:NSMakeRect(110, 30, 270, 22)];
    gateway.stringValue = [defaults stringForKey:@"MatterbridgeGateway"] ?: @"";
    NSSecureTextField *token = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(110, 3, 270, 22)];
    token.stringValue = self.matterbridgeToken ?: @"";
    NSArray *labels = @[@"API URL", @"Gateway name", @"Token (optional)"];
    NSArray<NSTextField *> *entries = @[url, gateway, token];
    for (NSUInteger i = 0; i < entries.count; i++)
    {
        NSTextField *entry = entries[i];
        NSTextField *label = [NSTextField labelWithString:labels[i]];
        label.frame = NSMakeRect(0, NSMinY(entry.frame) + 2, 106, 18);
        [fields addSubview:label];
        [fields addSubview:entry];
    }
    alert.accessoryView = fields;
    alert.window.initialFirstResponder = url;
    while ([alert runModal] == NSAlertFirstButtonReturn)
    {
        if (![self.s9xEngine matterbridgeState])
            return;
        if ([self.s9xEngine configureMatterbridge:enabled.state == NSOnState
                                              url:url.stringValue gateway:gateway.stringValue token:token.stringValue])
        {
            [defaults setObject:url.stringValue forKey:@"MatterbridgeUrl"];
            [defaults setObject:gateway.stringValue forKey:@"MatterbridgeGateway"];
            self.matterbridgeToken = token.stringValue;
            return;
        }
        alert.informativeText = @"Enter an HTTP or HTTPS API URL and a gateway name. The optional token must contain no spaces.";
    }
}

- (void)exportMovieToAVI:(id)sender
{
    NSOpenPanel *source = [NSOpenPanel openPanel];
    source.allowedFileTypes = @[@"smv"];
    if ([source runModal] != NSModalResponseOK)
        return;

    NSSavePanel *destination = [NSSavePanel savePanel];
    destination.allowedFileTypes = @[@"avi"];
    destination.nameFieldStringValue = source.URL.lastPathComponent.stringByDeletingPathExtension;
    NSButton *compressVideo = [NSButton checkboxWithTitle:@"Compress video (PNG)" target:nil action:NULL];
    NSButton *compressAudio = [NSButton checkboxWithTitle:@"Compress audio (IMA ADPCM)" target:nil action:NULL];
    compressVideo.state = NSControlStateValueOn;
    compressAudio.state = NSControlStateValueOn;
    [compressVideo sizeToFit];
    [compressAudio sizeToFit];
    [compressVideo setFrameOrigin:NSMakePoint(0, NSHeight(compressAudio.frame) + 6)];
    NSView *options = [[NSView alloc] initWithFrame:NSMakeRect(0, 0,
        MAX(NSWidth(compressVideo.frame), NSWidth(compressAudio.frame)), NSMaxY(compressVideo.frame))];
    [options addSubview:compressVideo];
    [options addSubview:compressAudio];
    destination.accessoryView = options;
    destination.accessoryViewDisclosed = YES;
    if ([destination runModal] == NSModalResponseOK &&
        ![self.s9xEngine exportMovie:source.URL toAVI:destination.URL
                       compressVideo:compressVideo.state == NSControlStateValueOn
                       compressAudio:compressAudio.state == NSControlStateValueOn])
    {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Unable to start AVI export.";
        [alert runModal];
    }
}

- (void)saveCurrentROM:(id)sender
{
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.allowedFileTypes = @[@"sfc"];
    if ([panel runModal] == NSModalResponseOK && ![self.s9xEngine writeCurrentROM:panel.URL])
    {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Unable to save the ROM.";
        [alert runModal];
    }
}

- (void)setupDefaults
{
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;

    NSDictionary *defaultSettings = @{
        kKeyboardPrefs : @{
            @(kUp).stringValue : @(kVK_UpArrow),
            @(kDown).stringValue : @(kVK_DownArrow),
            @(kLeft).stringValue : @(kVK_LeftArrow),
            @(kRight).stringValue : @(kVK_RightArrow),
            @(kY).stringValue : @(kVK_ANSI_X),
            @(kB).stringValue : @(kVK_ANSI_C),
            @(kX).stringValue : @(kVK_ANSI_D),
            @(kA).stringValue : @(kVK_ANSI_V),
            @(kL).stringValue : @(kVK_ANSI_A),
            @(kR).stringValue : @(kVK_ANSI_S),
            @(kStart).stringValue : @(kVK_Space),
            @(kSelect).stringValue : @(kVK_Return),

            @(kNumButtons + kUp).stringValue : @(kVK_ANSI_Keypad8),
            @(kNumButtons + kDown).stringValue : @(kVK_ANSI_Keypad2),
            @(kNumButtons + kLeft).stringValue : @(kVK_ANSI_Keypad4),
            @(kNumButtons + kRight).stringValue : @(kVK_ANSI_Keypad6),
            @(kNumButtons + kY).stringValue : @(kVK_PageDown),
            @(kNumButtons + kB).stringValue : @(kVK_PageUp),
            @(kNumButtons + kX).stringValue : @(kVK_End),
            @(kNumButtons + kA).stringValue : @(kVK_Home),
            @(kNumButtons + kL).stringValue : @(kVK_ANSI_Keypad0),
            @(kNumButtons + kR).stringValue : @(kVK_ANSI_KeypadDecimal),
            @(kNumButtons + kStart).stringValue : @(kVK_ANSI_KeypadEnter),
            @(kNumButtons + kSelect).stringValue : @(kVK_ANSI_KeypadPlus),

            @(kKeyFastForward).stringValue : @(kVK_ANSI_Backslash),
            @(kKeyFreeze).stringValue : @(kVK_ANSI_1),
            @(kKeyDefrost).stringValue : @(kVK_ANSI_0),
            @(kKeyScreenshot).stringValue : @(kVK_ANSI_Grave),
            @(kKeySPC).stringValue : @(kVK_ANSI_R),
            @(kKeyScopeTurbo).stringValue : @(kVK_ANSI_B),
            @(kKeyScopePause).stringValue : @(kVK_ANSI_N),
            @(kKeyScopeCursor).stringValue : @(kVK_ANSI_M),
            @(kKeyOffScreen).stringValue : @(kVK_Tab),
            @(kKeyFunction).stringValue : @(kVK_ANSI_Slash),
            @(kKeyAlt).stringValue : @(kVK_ANSI_Period),
            @(kKeyFFDown).stringValue : @(kVK_ANSI_Q),
            @(kKeyFFUp).stringValue : @(kVK_ANSI_W),
            @(kKeyEsc).stringValue : @(kVK_Escape),
            @(kKeyTC).stringValue : @(kVK_ANSI_Comma)
        },
        kShowFPSPref : @(NO),
        kVideoModePref : @(VIDEOMODE_BLOCKY),
        kMacFrameSkipPref : @(macFrameSkip),

        kSuperFXClockSpeedPercentPref : @(100),
        kSoundInterpolationTypePref: @(2),
        kCPUOverclockPref : @(0),

        kApplyGameSpecificHacksPref : (@YES),
        kAllowInvalidVRAMAccessPref : @(NO),
        kSeparateEchoBufferFromRAMPref : @(NO),
        kDisableSpriteLimitPref : @(NO),
    };

    [defaults registerDefaults:defaultSettings];
	[defaults setBool:NO forKey:@"NSWindowAssertWhenDisplayCycleLimitReached"];
	[defaults synchronize];

    self.keys = [[defaults objectForKey:kKeyboardPrefs] mutableCopy];

    for (NSString *control in [self.keys copy])
    {
        NSInteger key = control.integerValue;
        NSInteger player = key / kNumButtons;
        S9xButtonCode buttonCode = (S9xButtonCode)(key - (kNumButtons * player));
        [self setButtonCode:buttonCode forKeyCode:self.keys[control].integerValue player:player];
    }

	NSDictionary *joypadPlayerPrefs = [defaults objectForKey:kJoypadPlayerPrefs];

    for ( S9xJoypad *joypad in [self listJoypads])
    {
        NSMutableDictionary *joypadPrefs = [[defaults objectForKey:kJoypadInputPrefs] mutableCopy];

        if (joypadPrefs == nil)
        {
            joypadPrefs = [NSMutableDictionary new];
            [defaults synchronize];
        }

        NSString *key = [self prefsKeyForVendorID:joypad.vendorID productID:joypad.productID index:joypad.index];

		for ( NSString *playerString in joypadPlayerPrefs )
		{
			if ( [key isEqualToString:joypadPlayerPrefs[playerString]] )
			{
				[self setPlayer:playerString.intValue forVendorID:joypad.vendorID productID:joypad.productID index:joypad.index];
			}
		}

        NSMutableDictionary *devicePrefs = [joypadPrefs[key] mutableCopy];
        if (devicePrefs == nil)
        {
            devicePrefs = [NSMutableDictionary new];
            for (S9xJoypadInput *input in [self.s9xEngine getInputsForVendorID:joypad.vendorID productID:joypad.productID index:joypad.index])
            {
                devicePrefs[@(input.buttonCode).stringValue] = [self prefValueForCookie:input.cookie value:input.value];
            }

            joypadPrefs[key] = devicePrefs;
            [defaults setObject:joypadPrefs forKey:kJoypadInputPrefs];
            [defaults synchronize];
        }
        else
        {
            [self.s9xEngine clearJoypadForVendorID:joypad.vendorID productID:joypad.productID index:joypad.index];
            for (NSString *buttonCodeString in devicePrefs)
            {
                S9xButtonCode buttonCode = (S9xButtonCode)buttonCodeString.intValue;
                NSString *str = devicePrefs[buttonCodeString];
                uint32 cookie = 0;
                int32 value = -1;

                if ([self getValuesFromString:str cookie:&cookie value:&value])
                {
                    [self setButton:buttonCode forVendorID:joypad.vendorID productID:joypad.productID index:joypad.index cookie:cookie value:value];
                }
            }
        }
    }

	self.deviceSetting = Gamepads;

    [self importKeySettings];
    [self importGraphicsSettings];
    [self applyEmulationSettings];

    self.s9xEngine.cheatsEnabled = [defaults boolForKey:kEnableCheatsPref];

    [defaults synchronize];
}

- (void)setButtonCode:(S9xButtonCode)buttonCode forKeyCode:(int16)keyCode player:(int8)player
{
    if (keyCode < 0)
    {
        return;
    }

    self.keys[@(buttonCode + (kNumButtons * player)).stringValue] = @(keyCode);

    S9xButtonCode oldButton = kNumButtons;
    int8 oldPlayer = -1;
    if ([self.s9xEngine setButton:buttonCode forKey:keyCode player:player oldButton:&oldButton oldPlayer:&oldPlayer oldKey:NULL])
    {
        if (oldButton >= 0 && oldButton < kNumButtons && oldPlayer >= 0 && oldPlayer < MAC_MAX_PLAYERS && (oldPlayer != player || oldButton != buttonCode))
        {
            [self.keys removeObjectForKey:@(oldButton + (kNumButtons * oldPlayer)).stringValue];
        }

        [NSUserDefaults.standardUserDefaults setObject:[self.keys copy] forKey:kKeyboardPrefs];
    }
}

- (void)clearButton:(S9xButtonCode)button forPlayer:(int8)player
{
    [self.s9xEngine clearButton:button forPlayer:player];
    NSMutableDictionary *keyDict = [[NSUserDefaults.standardUserDefaults objectForKey:kKeyboardPrefs] mutableCopy];
    [keyDict removeObjectForKey:@(button + (kNumButtons * player)).stringValue];
    [NSUserDefaults.standardUserDefaults setObject:[keyDict copy] forKey:kKeyboardPrefs];
    [NSUserDefaults.standardUserDefaults synchronize];
}

- (NSArray<S9xJoypad *> *)listJoypads
{
    return [self.s9xEngine listJoypads];
}

- (NSString *)prefsKeyForVendorID:(uint32)vendorID productID:(uint32)productID index:(uint32)index
{
    return [NSString stringWithFormat:@"%@:%@:%@", @(vendorID).stringValue, @(productID).stringValue, @(index).stringValue];
}

- (BOOL)getValuesFromString:(NSString *)str vendorID:(uint32 *)vendorID productID:(uint32 *)productID index:(uint32 *)index
{
    if (vendorID == NULL || productID == NULL || index == NULL)
    {
        return NO;

    }

    NSArray<NSString *> *components = [str componentsSeparatedByString:@":"];

    if (components.count != 3)
    {
        return NO;
    }

    *vendorID = components[0].intValue;
    *productID = components[1].intValue;
    *index = components[2].intValue;

    return YES;
}

- (NSString *)prefValueForCookie:(uint32)cookie value:(int32)value
{
    return [NSString stringWithFormat:@"%@:%@", @(cookie).stringValue, @(value).stringValue];
}

- (BOOL)getValuesFromString:(NSString *)str cookie:(uint32 *)cookie value:(int32 *)value
{
    if (cookie == NULL || value == NULL)
    {
        return NO;
    }

    NSArray<NSString *> *components = [str componentsSeparatedByString:@":"];

    if (components.count != 2)
    {
        return NO;
    }

    *cookie = components.firstObject.intValue;
    *value = components.lastObject.intValue;

    return YES;
}

- (void)setPlayer:(int8)player forVendorID:(uint32)vendorID productID:(uint32)productID index:(uint32)index
{
    int8 oldPlayer = -1;
    [self.s9xEngine setPlayer:player forVendorID:vendorID productID:productID index:index oldPlayer:&oldPlayer];

    NSMutableDictionary *playersDict = [[NSUserDefaults.standardUserDefaults objectForKey:kJoypadPlayerPrefs] mutableCopy];
    if (playersDict == nil)
    {
        playersDict = [NSMutableDictionary new];
    }

    if (oldPlayer >= 0 && player != oldPlayer)
    {
        [playersDict removeObjectForKey:@(oldPlayer).stringValue];
    }

    playersDict[@(player).stringValue] = [self prefsKeyForVendorID:vendorID productID:productID index:index];

    [NSUserDefaults.standardUserDefaults setObject:[playersDict copy] forKey:kJoypadPlayerPrefs];
}

- (BOOL)setButton:(S9xButtonCode)button forVendorID:(uint32)vendorID productID:(uint32)productID index:(uint32)index cookie:(uint32)cookie value:(int32)value
{
    S9xButtonCode oldButton = (S9xButtonCode)-1;
    BOOL result = [self.s9xEngine setButton:button forVendorID:vendorID productID:productID index:index cookie:cookie value:value oldButton:&oldButton];

    NSMutableDictionary *prefsDict = [[NSUserDefaults.standardUserDefaults objectForKey:kJoypadInputPrefs] mutableCopy];
    NSString *key = [self prefsKeyForVendorID:vendorID productID:productID index:index];
    NSMutableDictionary *joypadDict = [prefsDict[key] mutableCopy];

    if (result && button != oldButton)
    {
        [joypadDict removeObjectForKey:@(oldButton).stringValue];
    }

    joypadDict[@(button).stringValue] = [self prefValueForCookie:cookie value:value];

    prefsDict[key] = [joypadDict copy];

    [NSUserDefaults.standardUserDefaults setObject:[prefsDict copy] forKey:kJoypadInputPrefs];

    return result;
}

- (void)clearJoypadForVendorID:(uint32)vendorID productID:(uint32)productID index:(uint32)index buttonCode:(S9xButtonCode)buttonCode
{
    [self.s9xEngine clearJoypadForVendorID:vendorID productID:productID index:index buttonCode:buttonCode];
    NSString *key = [self prefsKeyForVendorID:vendorID productID:productID index:index];
    NSMutableDictionary *joypadsDict = [[NSUserDefaults.standardUserDefaults objectForKey:kJoypadInputPrefs] mutableCopy];
    NSMutableDictionary *deviceDict = [joypadsDict[key] mutableCopy];
    [deviceDict removeObjectForKey:@(buttonCode).stringValue];
    joypadsDict[key] = deviceDict;
    [NSUserDefaults.standardUserDefaults setObject:[joypadsDict copy] forKey:kJoypadInputPrefs];
    [NSUserDefaults.standardUserDefaults synchronize];
}

- (NSString *)labelForVendorID:(uint32)vendorID productID:(uint32)productID cookie:(uint32)cookie value:(int32)value
{
    return [self.s9xEngine labelForVendorID:vendorID productID:productID cookie:cookie value:value];
}

- (void)importRecentItems
{
    const NSInteger maxRecents = 20;

    for (NSInteger i = maxRecents - 1; i >= 0; --i)
    {
        NSString *key = [NSString stringWithFormat:@"RecentItem_%02tu", i];
        NSString *recentItem = [NSUserDefaults.standardUserDefaults objectForKey:key];

        if (recentItem != nil)
        {
            [NSDocumentController.sharedDocumentController noteNewRecentDocumentURL:[NSURL fileURLWithPath:recentItem]];
            [NSUserDefaults.standardUserDefaults removeObjectForKey:key];
        }
    }

    [[NSUserDefaults standardUserDefaults] synchronize];
}

- (void)importKeySettings
{
    NSData *data = [self objectForPrefOSCode:'keyb'];

    NSUInteger length = data.length;
    char *bytes = (char*)data.bytes;
    for ( NSUInteger i = 0; i < length; ++i )
    {
        // The enum values for controls changed between the Carbon and Cocoa versions.
        // The first 24 enum values are the same, but we have to adjust after that.
        if ( i < 24 )
        {
            [self setButtonCode:(S9xButtonCode)(i - (i / 12)) forKeyCode:bytes[i] player:i / 12];
        }
        else
        {
            [self setButtonCode:(S9xButtonCode)(i - 24 + kKeyFastForward) forKeyCode:bytes[i] player:0];
        }
    }
}

- (void)importGraphicsSettings
{
    NSData *data = [self objectForPrefOSCode:'dfps'];

    if (data != nil)
    {
        [NSUserDefaults.standardUserDefaults setBool:(data.length > 0 && ((char *)data.bytes)[0]) forKey:kShowFPSPref];
    }

    [self setShowFPS:[NSUserDefaults.standardUserDefaults boolForKey:kShowFPSPref]];

    data = [self objectForPrefOSCode:'Vmod'];

    if ( data != nil)
    {
        [NSUserDefaults.standardUserDefaults setInteger:((data.length >= 0 && ((char *)data.bytes)[0]) ? VIDEOMODE_SMOOTH : VIDEOMODE_BLOCKY) forKey:kVideoModePref];
    }

    [self setVideoMode:(int)[NSUserDefaults.standardUserDefaults integerForKey:kVideoModePref]];
}

- (id)objectForPrefOSCode:(uint32_t)osCode
{
    NSString *key = [@"Preferences_" stringByAppendingString:[[NSString alloc] initWithBytes:(char *)&osCode length:sizeof(uint32_t) encoding:NSASCIIStringEncoding]];

    id obj = [NSUserDefaults.standardUserDefaults objectForKey:key];

    if (obj == nil)
    {
        osCode =CFSwapInt32(osCode);
        key = [@"Preferences_" stringByAppendingString:[[NSString alloc] initWithBytes:(char *)&osCode length:sizeof(uint32_t) encoding:NSASCIIStringEncoding]];

        obj = [NSUserDefaults.standardUserDefaults objectForKey:key];

        if (obj != nil)
        {
            [NSUserDefaults.standardUserDefaults removeObjectForKey:key];
        }
    }
    else
    {
        [NSUserDefaults.standardUserDefaults removeObjectForKey:key];
    }

    return obj;
}

- (BOOL)application:(NSApplication *)sender openFile:(NSString *)filename
{
    return [self openURL:[NSURL fileURLWithPath:filename]];
}

- (IBAction)openDocument:(id)sender
{
    NSOpenPanel* panel = [NSOpenPanel new];
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;

    NSModalResponse response = [panel runModal];

    if ( response == NSModalResponseOK )
    {
        [self openURL:panel.URL];
    }
}

- (BOOL)openURL:(NSURL *)url
{
    if ([self.s9xEngine loadROM:url])
    {
        [self resetWindow];
        [NSDocumentController.sharedDocumentController noteNewRecentDocumentURL:url];
        return YES;
    }

    return NO;
}

- (IBAction)openMultiple:(id)sender
{
    S9xOpenMultipleViewController *vc = [[S9xOpenMultipleViewController alloc] initWithNibName:@"S9xOpenMultipleViewController" bundle:nil];
    vc.completionBlock = ^(NSArray<NSURL *> *fileURLs)
    {
        [self openMultipleURLs:fileURLs];
    };

    NSWindow *window = [NSWindow windowWithContentViewController:vc];
    window.title = NSLocalizedString(@"Open MultiCart", @"");
    window.styleMask = NSWindowStyleMaskTitled;
    [window makeKeyAndOrderFront:self];

    [NSApp runModalForWindow:window];
}

- (BOOL)openMultipleURLs:(NSArray<NSURL *> *)urls
{
    if ([self.s9xEngine loadMultiple:urls])
    {
        [self resetWindow];
        return YES;
    }

    return NO;
}

- (void)resetWindow
{
    [self.s9xEngine recreateS9xView];

    NSWindow *gameWindow = self.gameWindow;
    [gameWindow.contentView addSubview:s9xView];
    [s9xView.topAnchor constraintEqualToAnchor:gameWindow.contentView.topAnchor].active = YES;
    [s9xView.bottomAnchor constraintEqualToAnchor:gameWindow.contentView.bottomAnchor].active = YES;
    [s9xView.centerXAnchor constraintEqualToAnchor:gameWindow.contentView.centerXAnchor].active = YES;
    [s9xView.leftAnchor constraintGreaterThanOrEqualToAnchor:gameWindow.contentView.leftAnchor].active = YES;
    [s9xView.rightAnchor constraintLessThanOrEqualToAnchor:gameWindow.contentView.rightAnchor].active = YES;

    if (self.cheatsWindowController != nil)
    {
        [((S9xCheatsViewController *)self.cheatsWindowController.contentViewController) deselectAll];
        [((S9xCheatsViewController *)self.cheatsWindowController.contentViewController) reloadData];
    }

    [gameWindow makeKeyAndOrderFront:self];
}

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem
{
	SEL action = menuItem.action;
	if (action == @selector(showChatOptions:))
		return [self.s9xEngine matterbridgeState] != nil;
	if (action == @selector(sendKailleraChat:))
		return YES;
	if (action == @selector(resume:) || action == @selector(softwareReset:) || action == @selector(hardwareReset:)) {
		return [self.s9xEngine isRunning] && [self.s9xEngine isPaused];
	}
	else if (action == @selector(updateDeviceSetting:)) {
		menuItem.state = (self.deviceSetting == (S9xDeviceSetting)menuItem.tag) ? NSOnState : NSOffState;
	}
    else if (action == @selector(toggleCheats:))
    {
        if (self.s9xEngine.cheatsEnabled)
        {
            menuItem.title = NSLocalizedString(@"Disable Cheats", nil);
        }
        else
        {
            menuItem.title = NSLocalizedString(@"Enable Cheats", nil);
        }
    }

    return !self.isRunningEmulation;
}

@dynamic isRunningEmulation;
- (BOOL)isRunningEmulation
{
    return [self.s9xEngine isRunning] && ![self.s9xEngine isPaused];
}

- (IBAction)terminate:(id)sender
{
    [self.s9xEngine stop];
    [NSApp terminate:sender];
}

- (IBAction)openPreferencesWindow:(id)sender
{
    if ( self.preferencesWindowController == nil )
    {
		self.preferencesWindowController = [[S9xPreferencesWindowController alloc] initWithWindowNibName:@"S9xPreferencesWindowController"];
	}
	
	[self.preferencesWindowController showWindow:nil];
	[self.preferencesWindowController.window makeKeyAndOrderFront:nil];
	[self.preferencesWindowController.window makeKeyWindow];
}

- (void)setVideoMode:(int)videoMode
{
    [self.s9xEngine setVideoMode:videoMode];
    [NSUserDefaults.standardUserDefaults setObject:@(videoMode) forKey:kVideoModePref];
    [NSUserDefaults.standardUserDefaults synchronize];
}

- (void)setMacFrameSkip:(int)_macFrameSkip
{
    [self.s9xEngine setMacFrameSkip:_macFrameSkip];
    [NSUserDefaults.standardUserDefaults setObject:@(_macFrameSkip) forKey:kMacFrameSkipPref];
    [NSUserDefaults.standardUserDefaults synchronize];
}

- (void)setShowFPS:(BOOL)showFPS
{
    [self.s9xEngine setShowFPS:showFPS];
    [NSUserDefaults.standardUserDefaults setObject:@(showFPS) forKey:kShowFPSPref];
    [NSUserDefaults.standardUserDefaults synchronize];
}

- (void)applyEmulationSettings
{
    S9xEngine *engine = self.s9xEngine;
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;

    [engine setSuperFXClockSpeedPercent:(uint32_t)[defaults integerForKey:kSuperFXClockSpeedPercentPref]];
    [engine setSoundInterpolationType:(int)[defaults integerForKey:kSoundInterpolationTypePref]];
    [engine setCPUOverclockMode:(int)[defaults integerForKey:kCPUOverclockPref]];

    [engine setApplySpecificGameHacks:[defaults boolForKey:kApplyGameSpecificHacksPref]];
    [engine setAllowInvalidVRAMAccess:[defaults boolForKey:kAllowInvalidVRAMAccessPref]];
    [engine setSeparateEchoBufferFromRAM:[defaults boolForKey:kSeparateEchoBufferFromRAMPref]];
    [engine setDisableSpriteLimit:[defaults boolForKey:kDisableSpriteLimitPref]];
}

- (IBAction)resume:(id)sender
{
    [self.s9xEngine resume];
}

- (IBAction)softwareReset:(id)sender
{
	[self.s9xEngine softwareReset];
}

- (IBAction)hardwareReset:(id)sender
{
	[self.s9xEngine hardwareReset];
}

- (IBAction)updateDeviceSetting:(id)sender
{
	self.deviceSetting = (S9xDeviceSetting)[sender tag];
}

- (void)setDeviceSetting:(S9xDeviceSetting)deviceSetting
{
	_deviceSetting = deviceSetting;
	[self.s9xEngine setDeviceSetting:deviceSetting];
}

- (BOOL)handleInput:(S9xJoypadInput *)input fromJoypad:(S9xJoypad *)joypad
{
    if (NSApp.keyWindow != nil && NSApp.keyWindow == self.preferencesWindowController.window)
    {
        return [((S9xPreferencesWindowController *) self.preferencesWindowController) handleInput:input fromJoypad:joypad];
    }

    return NO;
}

- (void)deviceSettingChanged:(S9xDeviceSetting)deviceSetting
{
    _deviceSetting = deviceSetting;
}


- (IBAction)openCheatsWindow:(id)sender
{
    if (self.cheatsWindowController == nil)
    {
        NSWindow *window = [NSWindow windowWithContentViewController:[[S9xCheatsViewController alloc] initWithNibName:@"S9xCheatsViewController" bundle:nil]];
        self.cheatsWindowController = [[NSWindowController alloc] initWithWindow:window];

        window = self.cheatsWindowController.window;

        window.title = NSLocalizedString(@"Cheats", nil);
        window.restorationClass = self.class;
        window.frameAutosaveName = kCheatsWindowIdentifier;
        window.releasedWhenClosed = NO;

        if ( ![window setFrameUsingName:kCheatsWindowIdentifier] )
        {
            [window center];
        }
    }

    [self.cheatsWindowController showWindow:nil];
    [self.cheatsWindowController.window makeKeyAndOrderFront:nil];
    [self.cheatsWindowController.window makeKeyWindow];
}

- (IBAction)toggleCheats:(id)sender
{
    self.s9xEngine.cheatsEnabled = !self.s9xEngine.cheatsEnabled;
    [NSUserDefaults.standardUserDefaults setBool:self.s9xEngine.cheatsEnabled forKey:kEnableCheatsPref];
}

- (IBAction)openCheatFinderWindow:(id)sender
{
    if ( self.cheatFinderWindowController == nil )
    {
        S9xCheatFinderViewController *vc = [[S9xCheatFinderViewController alloc] initWithNibName:@"S9xCheatFinderViewController" bundle:nil];
        vc.engine = self.s9xEngine;
        vc.delegate = self;

        NSWindow *window = [NSWindow windowWithContentViewController:vc];
        self.cheatFinderWindowController = [[NSWindowController alloc] initWithWindow:window];

        window = self.cheatFinderWindowController.window;

        window.title = NSLocalizedString(@"Cheat Finder", nil);
        window.restorationClass = self.class;
        window.frameAutosaveName = kCheatFinderWindowIdentifier;
        window.releasedWhenClosed = NO;

        if ( ![window setFrameUsingName:kCheatFinderWindowIdentifier] )
        {
            [window center];
        }
    }

    [self.cheatFinderWindowController showWindow:nil];
    [self.cheatFinderWindowController.window makeKeyAndOrderFront:nil];
    [self.cheatFinderWindowController.window makeKeyWindow];
}

- (void)addedCheat
{
    [((S9xCheatsViewController *)self.cheatsWindowController.contentViewController) deselectAll];
    [((S9xCheatsViewController *)self.cheatsWindowController.contentViewController) reloadData];
}

@end
