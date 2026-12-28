// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI

/// The windows and the menu. Everything else is in SettingsModel.
@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    static let name = "Virtual Speakers"

    let model: SettingsModel
    private(set) var mainWindow: NSWindow!
    private var licensesWindow: NSWindow?

    init(control: Control) {
        model = SettingsModel(control: control)
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.mainMenu = makeMenu()
        mainWindow = makeWindow(title: Self.name, name: "Main", minimum: MainView.minimum, ideal: MainView.ideal,
                                MainView(model: model))
        mainWindow.delegate = self
        model.announce = { [weak self] message in
            guard let window = self?.mainWindow else { return }
            NSAccessibility.post(element: window, notification: .announcementRequested, userInfo: [
                .announcement: message, .priority: NSAccessibilityPriorityLevel.high.rawValue,
            ])
        }
        model.start()
        mainWindow.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows: Bool) -> Bool {
        if !mainWindow.isVisible { mainWindow.makeKeyAndOrderFront(nil) }
        return true
    }

    func windowDidChangeOcclusionState(_ notification: Notification) {
        model.setVisible(mainWindow.occlusionState.contains(.visible))
    }

    @objc func showMainWindow(_ sender: Any?) { mainWindow.makeKeyAndOrderFront(nil) }

    @objc func showTab(_ sender: NSMenuItem) {
        model.tab = SettingsModel.Section.allCases[sender.tag]
        mainWindow?.makeKeyAndOrderFront(sender)
    }

    @objc func showLicenses(_ sender: Any?) {
        if licensesWindow == nil {
            let licenses = Bundle.main.resourceURL.map(License.all) ?? []
            licensesWindow = makeWindow(title: "Open Source Licenses", name: "Licenses",
                                        minimum: LicensesView.minimum, ideal: LicensesView.ideal,
                                        LicensesView(licenses: licenses))
        }
        licensesWindow?.makeKeyAndOrderFront(nil)
    }

    private func makeWindow<Content: View>(title: String, name: String, minimum: CGSize, ideal: CGSize,
                                           _ content: Content) -> NSWindow {
        let window = NSWindow(contentRect: NSRect(origin: .zero, size: ideal),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable],
                              backing: .buffered, defer: false)
        window.title = title
        window.isReleasedWhenClosed = false
        window.tabbingMode = .disallowed
        let view = NSHostingView(rootView: content)
        window.contentView = view
        window.contentMinSize = minimum
        if let screen = NSScreen.main {
            // Smaller than a small screen, title bar included.
            let room = window.contentRect(forFrameRect: screen.visibleFrame).size
            window.setContentSize(NSSize(width: min(ideal.width, room.width),
                                         height: min(ideal.height, room.height)))
        }
        window.center()
        window.setFrameAutosaveName(name)
        return window
    }

    // ---- The menu

    func makeMenu() -> NSMenu {
        let bar = NSMenu()
        func add(_ title: String, _ items: [NSMenuItem]) -> NSMenu {
            let menu = NSMenu(title: title)
            items.forEach(menu.addItem)
            let item = NSMenuItem()
            item.submenu = menu
            bar.addItem(item)
            return menu
        }
        func item(_ title: String, _ action: Selector, _ key: String = "",
                  _ modifiers: NSEvent.ModifierFlags = .command, target: AnyObject? = nil) -> NSMenuItem {
            let item = NSMenuItem(title: title, action: action, keyEquivalent: key)
            item.keyEquivalentModifierMask = modifiers
            item.target = target
            return item
        }
        let services = NSMenuItem(title: "Services", action: nil, keyEquivalent: "")
        services.submenu = NSMenu(title: "Services")
        NSApp.servicesMenu = services.submenu
        _ = add(Self.name, [
            item("About \(Self.name)", #selector(NSApplication.orderFrontStandardAboutPanel(_:))),
            item("Open Source Licenses…", #selector(showLicenses(_:)), target: self),
            .separator(),
            services,
            .separator(),
            item("Hide \(Self.name)", #selector(NSApplication.hide(_:)), "h"),
            item("Hide Others", #selector(NSApplication.hideOtherApplications(_:)), "h", [.command, .option]),
            item("Show All", #selector(NSApplication.unhideAllApplications(_:))),
            .separator(),
            item("Quit \(Self.name)", #selector(NSApplication.terminate(_:)), "q"),
        ])
        _ = add("Edit", [
            item("Undo", Selector(("undo:")), "z"),
            item("Redo", Selector(("redo:")), "z", [.command, .shift]),
            .separator(),
            item("Cut", #selector(NSText.cut(_:)), "x"),
            item("Copy", #selector(NSText.copy(_:)), "c"),
            item("Paste", #selector(NSText.paste(_:)), "v"),
            item("Select All", #selector(NSText.selectAll(_:)), "a"),
        ])
        _ = add("View", SettingsModel.Section.allCases.enumerated().map { index, tab in
            let entry = item(Texts.name(tab), #selector(showTab(_:)), "\(index + 1)", target: self)
            entry.tag = index
            return entry
        })
        NSApp.windowsMenu = add("Window", [
            item("Close", #selector(NSWindow.performClose(_:)), "w"),
            item("Minimize", #selector(NSWindow.performMiniaturize(_:)), "m"),
            item("Zoom", #selector(NSWindow.performZoom(_:))),
            .separator(),
            item(Self.name, #selector(showMainWindow(_:)), "0", target: self),
            .separator(),
            item("Bring All to Front", #selector(NSApplication.arrangeInFront(_:))),
        ])
        return bar
    }
}
