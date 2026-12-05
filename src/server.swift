import Cocoa
import Fcitx
import FcitxConfigUI
import InputMethodKit
import Logging
import SwiftFrontend
import SwiftNotify

/// Defers `IMKServer` creation until LaunchServices reports `isFinishedLaunching == true`.
///
/// When initialized, `IMKServer` (`_IMKServerModern` / `_IMKServerLegacy`) schedules a one-shot
/// 10 ms timer (`performDelayedEndpointCheckin:`) that checks
/// `NSRunningApplication.current.isFinishedLaunching`. If that returns `false` (e.g. under
/// login/boot contention on `launchservicesd`), `IMKServer` discards the timer and registers an
/// observer for `NSApplicationDidFinishLaunchingNotification`. When that happens after
/// `NSApplicationDidFinishLaunchingNotification` has already been posted, the observer never fires
/// and the process stays alive without registering its XPC endpoint with `imklaunchagent`.
@MainActor
private final class IMKServerLauncher {
  private var observedRunningApp: NSRunningApplication?
  private var observation: NSKeyValueObservation?
  private var timer: Timer?

  func startWhenReady() {
    guard AppDelegate.server == nil else {
      return
    }
    let currentApp = NSRunningApplication.current
    if currentApp.isFinishedLaunching {
      startNow()
      return
    }

    FCITX_WARN(
      "NSRunningApplication.current.isFinishedLaunching is false; deferring IMKServer initialization"
    )
    // Retain the wrapper returned by `NSRunningApplication.current` because each call returns a
    // fresh instance and `NSKeyValueObservation` does not retain its observed object.
    observedRunningApp = currentApp
    observation = currentApp.observe(\.isFinishedLaunching, options: [.initial, .new]) {
      [weak self] app, _ in
      guard app.isFinishedLaunching else {
        return
      }
      Task { @MainActor [weak self] in
        self?.startNow(wasDeferred: true)
      }
    }

    // Fallback in case a LaunchServices KVO notification is missed under heavy login load.
    let timer = Timer(timeInterval: 0.05, repeats: true) { [weak self] _ in
      Task { @MainActor [weak self] in
        guard let self, AppDelegate.server == nil else {
          return
        }
        if NSRunningApplication.current.isFinishedLaunching {
          self.startNow(wasDeferred: true)
        }
      }
    }
    RunLoop.main.add(timer, forMode: .common)
    self.timer = timer
  }

  func stop() {
    observation?.invalidate()
    observation = nil
    observedRunningApp = nil
    timer?.invalidate()
    timer = nil
  }

  private func startNow(wasDeferred: Bool = false) {
    guard AppDelegate.server == nil else {
      return
    }
    stop()
    if wasDeferred {
      FCITX_INFO(
        "NSRunningApplication.current.isFinishedLaunching became true; starting IMKServer")
    }
    AppDelegate.server = IMKServer(
      name: Bundle.main.infoDictionary?["InputMethodConnectionName"] as? String,
      bundleIdentifier: Bundle.main.bundleIdentifier)
  }
}

private struct ToggleShortcut: Decodable {
  let key: FcitxKey?
  let modifierOnly: String?
}

class NSManualApplication: NSApplication {
  private let appDelegate = AppDelegate()

  override init() {
    super.init()
    self.delegate = appDelegate
  }

  required init?(coder: NSCoder) {
    fatalError("Unreachable path")
  }
}

// Redirect stderr to /tmp/Fcitx5.log as it's not captured anyway.
private func redirectStderr() {
  let file = fopen("/tmp/Fcitx5.log", "w")
  if let file = file {
    dup2(fileno(file), STDERR_FILENO)
    fclose(file)
  }
}

@main
class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
  nonisolated(unsafe) static var server: IMKServer!
  nonisolated(unsafe) static var notificationDelegate: NotificationDelegate!
  nonisolated(unsafe) static var statusItem: NSStatusItem?
  nonisolated(unsafe) static var statusItemText: String = "🐧"
  nonisolated(unsafe) static var statusItemMode: Int32 = 0
  nonisolated(unsafe) static var cachedStatusItemPosition: Any?

  private static let statusItemAutosaveName: NSStatusItem.AutosaveName = "fcitx5"
  private static let statusItemPositionKey =
    "NSStatusItem Preferred Position \(statusItemAutosaveName)"
  private static let inputSourceChangedNotification = Notification.Name(
    rawValue: kTISNotifySelectedKeyboardInputSourceChanged as String)
  private var positionObserver: NSObjectProtocol?
  @MainActor private var serverLauncher: IMKServerLauncher?

  private var sigtermSource: DispatchSourceSignal!

  private func installSignalHandlers() {
    signal(SIGTERM, SIG_IGN)
    sigtermSource = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
    sigtermSource.setEventHandler {
      Task { @MainActor in
        restartProcess()
      }
    }
    sigtermSource.resume()
  }

  /// Installs the standard Edit menu so Command-key editing shortcuts are handled by the
  /// application's responder chain before they reach the input method.
  ///
  /// In a regular macOS app, menu key equivalents such as Cmd+A, Cmd+C, and Cmd+V are consumed by
  /// the Edit menu before the field editor asks the current input method to handle a key event.
  /// Fcitx5 wires its AppKit lifecycle without a SwiftUI App scene or MainMenu nib, so it does not
  /// get that menu automatically.
  /// Without this function, those Command-key events fall through to the SwiftUI field editor and
  /// then enter Fcitx5 itself as input-method events, but they have no text-key-binding fallback.
  ///
  /// Ctrl+A and Ctrl+E work without this menu because they are `NSTextView` key bindings rather than
  /// menu key equivalents. They reach Fcitx5 first, and after Fcitx5 returns them as unhandled,
  /// `NSTextView` interprets them as commands to move to the beginning or end of the text.
  @MainActor
  private func installMainMenu() {
    let mainMenu = NSMenu()

    // The first item in a macOS main menu is reserved for the application menu.
    // Fcitx5 does not need any application-level commands here, but keeping the
    // placeholder ensures that Edit is presented as a normal top-level menu.
    let applicationName =
      Bundle.main.object(forInfoDictionaryKey: "CFBundleName") as? String ?? "Fcitx5"
    let applicationItem = NSMenuItem(title: applicationName, action: nil, keyEquivalent: "")
    applicationItem.submenu = NSMenu(title: applicationName)
    mainMenu.addItem(applicationItem)

    let editTitle = NSLocalizedString("Edit", comment: "menu title")
    let editMenu = NSMenu(title: editTitle)
    let editItem = NSMenuItem(title: editTitle, action: nil, keyEquivalent: "")
    editItem.submenu = editMenu
    mainMenu.addItem(editItem)

    func addEditingItem(
      _ title: String, _ action: Selector, _ keyEquivalent: String,
      modifiers: NSEvent.ModifierFlags = .command
    ) {
      let item = NSMenuItem(title: title, action: action, keyEquivalent: keyEquivalent)
      item.keyEquivalentModifierMask = modifiers
      editMenu.addItem(item)
    }

    // macOS automatically apply translation for undo and redo, maybe for the dynamic display of 撤销 and 撤销键入.
    addEditingItem("Undo", Selector(("undo:")), "z")
    addEditingItem(
      "Redo", Selector(("redo:")), "z", modifiers: [.command, .shift])
    editMenu.addItem(.separator())
    addEditingItem(
      NSLocalizedString("Cut", comment: "Edit menu item"), #selector(NSText.cut(_:)), "x")
    addEditingItem(
      NSLocalizedString("Copy", comment: "Edit menu item"), #selector(NSText.copy(_:)), "c")
    addEditingItem(
      NSLocalizedString("Paste", comment: "Edit menu item"), #selector(NSText.paste(_:)), "v")
    editMenu.addItem(.separator())
    addEditingItem(
      NSLocalizedString("Select All", comment: "Edit menu item"), #selector(NSText.selectAll(_:)),
      "a")

    NSApp.mainMenu = mainMenu
  }

  func applicationDidFinishLaunching(_ notification: Notification) {
    redirectStderr()

    installMainMenu()

    // Once process started, WKWebView doesn't accept new font files. Record and prompt user restart if needed.
    initUserFontFamiliesOnStart()

    installSignalHandlers()

    DistributedNotificationCenter.default().addObserver(
      self,
      selector: #selector(inputSourceChanged),
      name: AppDelegate.inputSourceChangedNotification,
      object: nil)

    // Preserve status item position when macOS clears it after isVisible = false.
    positionObserver = NotificationCenter.default.addObserver(
      forName: UserDefaults.didChangeNotification,
      object: nil,
      queue: .main
    ) { _ in
      let key = AppDelegate.statusItemPositionKey
      if UserDefaults.standard.object(forKey: key) == nil,
        let position = AppDelegate.cachedStatusItemPosition
      {
        UserDefaults.standard.set(position, forKey: key)
      }
    }

    setStatusItemCallback { mode, text in
      if let mode = mode {
        AppDelegate.statusItemMode = mode
      }
      if let text = text {
        AppDelegate.statusItemText = prefixForStatusItem(text)
      }
      self.refreshStatusItemVisibility()
    }

    // Initialize notifications.
    AppDelegate.notificationDelegate = NotificationDelegate()
    AppDelegate.notificationDelegate.requestAuthorization()

    let locale = getLocale()
    start_fcitx_thread(locale)

    let launcher = IMKServerLauncher()
    serverLauncher = launcher
    launcher.startWhenReady()
  }

  func applicationWillTerminate(_ notification: Notification) {
    serverLauncher?.stop()
    serverLauncher = nil
    DistributedNotificationCenter.default().removeObserver(self)
    if let observer = positionObserver {
      NotificationCenter.default.removeObserver(observer)
    }
    stop_fcitx_thread()
  }

  private func isFcitxSelectedInputSource() -> Bool {
    guard let inputSource = TISCopyCurrentKeyboardInputSource()?.takeRetainedValue(),
      let property = TISGetInputSourceProperty(inputSource, kTISPropertyBundleID)
    else {
      return false
    }
    let bundleId = Unmanaged<CFString>.fromOpaque(property).takeUnretainedValue() as String
    return bundleId == Bundle.main.bundleIdentifier
  }

  @MainActor
  private func hideStatusItem() {
    guard let statusItem = AppDelegate.statusItem, statusItem.isVisible else { return }
    AppDelegate.cachedStatusItemPosition = UserDefaults.standard.object(
      forKey: AppDelegate.statusItemPositionKey)
    statusItem.isVisible = false
  }

  @MainActor
  private func showStatusItem() {
    let statusItem: NSStatusItem
    if let existing = AppDelegate.statusItem {
      statusItem = existing
    } else {
      // NSStatusItem.variableLength causes layout shift of icons on the left when switching between en and 拼.
      let newItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
      newItem.autosaveName = AppDelegate.statusItemAutosaveName
      AppDelegate.statusItem = newItem
      statusItem = newItem
    }

    if !statusItem.isVisible {
      if let position = AppDelegate.cachedStatusItemPosition {
        UserDefaults.standard.set(position, forKey: AppDelegate.statusItemPositionKey)
      }
      statusItem.isVisible = true
    }
    statusItem.menu = nil

    if let button = statusItem.button {
      button.title = AppDelegate.statusItemText
      button.target = self
      button.action = nil
      if AppDelegate.statusItemMode == 1 {
        button.action = #selector(self.toggle)
      } else {
        statusItem.menu = makeStatusItemMenu()
      }
    }
  }

  @MainActor
  private func makeStatusItemMenu() -> NSMenu {
    let menu = NSMenu()
    menu.delegate = self

    let toggle = NSMenuItem(
      title: NSLocalizedString("Toggle input method", comment: ""),
      action: #selector(self.toggle), keyEquivalent: "")
    toggle.image = NSImage(systemSymbolName: "globe", accessibilityDescription: nil)
    menu.addItem(toggle)

    menu.addItem(NSMenuItem.separator())

    let hide = NSMenuItem(
      title: NSLocalizedString("Hide", comment: ""),
      action: #selector(self.hide), keyEquivalent: "")
    hide.image = NSImage(systemSymbolName: "eye.slash", accessibilityDescription: nil)
    menu.addItem(hide)

    menuNeedsUpdate(menu)
    return menu
  }

  @MainActor
  func menuNeedsUpdate(_ menu: NSMenu) {
    guard let toggle = menu.items.first else { return }
    let shortcut = decodeJSON(String(Fcitx.imGetToggleKey()), Optional<ToggleShortcut>.none)
    let title = NSLocalizedString("Toggle input method", comment: "")
    if let modifierOnly = shortcut?.modifierOnly {
      toggle.title = title + "　\(fcitxStringToMacShortcut(modifierOnly).0)"
    } else {
      toggle.title = title
    }
    // keyEquivalent doesn't work on modifier-only key, but we need to clear old values anyway.
    let key = shortcut?.key
    toggle.keyEquivalent = key?.keyEquivalent ?? ""
    toggle.keyEquivalentModifierMask = NSEvent.ModifierFlags(rawValue: key?.states ?? 0)
  }

  @MainActor
  private func refreshStatusItemVisibility() {
    guard AppDelegate.statusItemMode != 0, isFcitxSelectedInputSource() else {
      hideStatusItem()
      return
    }
    showStatusItem()
  }

  @MainActor
  @objc private func inputSourceChanged(_ notification: Notification) {
    refreshStatusItemVisibility()
  }

  @objc func toggle() {
    toggleInputMethod()
  }

  @MainActor
  @objc func hide() {
    Fcitx.setConfig("fcitx://config/addon/macosfrontend", "{\"StatusBar\": \"Hidden\"}")
    ConfigWindowController.refreshAll()  // Refresh Advanced.
    sendNotification(
      "status-item-hidden", "", NSLocalizedString("Status bar is hidden", comment: ""),
      NSLocalizedString("You may re-enable it in Advanced → macOS Frontend.", comment: ""), [], 8000
    )
  }
}
