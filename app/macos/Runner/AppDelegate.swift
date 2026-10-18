import Cocoa
import FlutterMacOS

/// The menu bar (status bar) item and the "openthx/window" method channel,
/// the macOS counterpart of the Windows tray icon (windows/runner/flutter_window.cpp).
/// Closing the window hides it; the engine keeps running. "Quit openTHX"
/// asks Dart to stop the engine (quitOpenThx in lib/main.dart), which then
/// calls "exit" here.
@main
class AppDelegate: FlutterAppDelegate, NSWindowDelegate {
  private var statusItem: NSStatusItem?
  var windowChannel: FlutterMethodChannel?

  override func applicationDidFinishLaunching(_ notification: Notification) {
    mainFlutterWindow?.delegate = self
    addStatusItem()
  }

  override func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
    return false
  }

  override func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool {
    return true
  }

  // Dock icon clicked or the app started again: show the window.
  override func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
    showWindow()
    return false
  }

  // Window channel calls from Dart (same names as the Windows runner).
  func handle(_ call: FlutterMethodCall, result: @escaping FlutterResult) {
    switch call.method {
    case "hide":
      mainFlutterWindow?.orderOut(nil)
      result(nil)
    case "minimize":
      mainFlutterWindow?.miniaturize(nil)
      result(nil)
    case "exit":
      // Dart has stopped the engine; the status item goes with the process.
      NSApp.terminate(nil)
      result(nil)
    case "backdrop":
      result(false)
    default:
      result(FlutterMethodNotImplemented)
    }
  }

  // The close button hides the window; the status item shows it again.
  func windowShouldClose(_ sender: NSWindow) -> Bool {
    sender.orderOut(nil)
    return false
  }

  private func addStatusItem() {
    let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    if let button = item.button {
      button.image = NSImage(systemSymbolName: "headphones", accessibilityDescription: "openTHX")
      button.toolTip = "openTHX"
    }
    let menu = NSMenu()
    menu.addItem(withTitle: "Open openTHX", action: #selector(openFromMenu), keyEquivalent: "")
    menu.addItem(NSMenuItem.separator())
    menu.addItem(withTitle: "Quit openTHX", action: #selector(quitFromMenu), keyEquivalent: "q")
    for entry in menu.items { entry.target = self }
    item.menu = menu
    statusItem = item
  }

  @objc private func openFromMenu() {
    showWindow()
  }

  @objc private func quitFromMenu() {
    // Dart stops the engine, then calls "exit".
    if let channel = windowChannel {
      channel.invokeMethod("quit", arguments: nil)
    } else {
      NSApp.terminate(nil)
    }
  }

  private func showWindow() {
    NSApp.activate(ignoringOtherApps: true)
    mainFlutterWindow?.makeKeyAndOrderFront(nil)
  }
}
