import Cocoa
import FlutterMacOS

class MainFlutterWindow: NSWindow {
  override func awakeFromNib() {
    let flutterViewController = FlutterViewController()
    let windowFrame = self.frame
    self.contentViewController = flutterViewController
    self.setFrame(windowFrame, display: true)

    RegisterGeneratedPlugins(registry: flutterViewController)

    // Window controls and the menu bar item's "quit" (lib/main.dart), handled
    // by AppDelegate.
    let channel = FlutterMethodChannel(
      name: "openthx/window", binaryMessenger: flutterViewController.engine.binaryMessenger)
    if let delegate = NSApp.delegate as? AppDelegate {
      delegate.windowChannel = channel
      channel.setMethodCallHandler { call, result in delegate.handle(call, result: result) }
    }

    super.awakeFromNib()
  }
}
