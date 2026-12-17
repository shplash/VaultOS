import AVFoundation
import Foundation
import QuartzCore
import SwiftUI
import UIKit

/// Called from the engine's `main`: presents the launcher and blocks until Play,
/// after which the engine boots.
@_cdecl("fallout_ios_present_launcher")
public func fallout_ios_present_launcher() {
    LauncherHost.shared.present()
}

/// Called once the game has ended: the in-game controls go, and the next pass of
/// the host's loop shows the launcher again.
@_cdecl("fallout_ios_game_ended")
public func fallout_ios_game_ended() {
    LauncherHost.shared.gameEnded()
}

final class LauncherHost {
    static let shared = LauncherHost()

    private var window: UIWindow?
    private var launcherModel: LauncherModel?
    private var finished = false
    /// An engine has run in this process. The engines share global symbol
    /// names/state and are documented as one-per-process (H1): if the host
    /// loop presents the launcher again instead of restarting the process,
    /// Play is disabled with a restart message rather than relaunching or
    /// switching engines over stale state.
    private var engineHasRun = false
    private var resignObserver: NSObjectProtocol?
    private var activeObserver: NSObjectProtocol?
    private var sizeObservers: [NSObjectProtocol] = []

    private init() {
        let center = NotificationCenter.default
        resignObserver = center.addObserver(forName: UIApplication.willResignActiveNotification,
                                            object: nil,
                                            queue: .main) { [weak self] _ in
            self?.appWillResignActive()
        }
        activeObserver = center.addObserver(forName: UIApplication.didBecomeActiveNotification,
                                            object: nil,
                                            queue: .main) { [weak self] _ in
            self?.appDidBecomeActive()
        }
    }

    /// What the display keeps for the sensor housing and home indicator; the
    /// launcher keeps its content inside these.
    static var safeInsets: UIEdgeInsets {
        return shared.window?.safeAreaInsets ?? .zero
    }

    /// The game has ended on its own: the controls are taken down first, so
    /// nothing is left reading an engine that has shut itself down, and the
    /// launcher is shown again by the next pass of the host's loop.
    func gameEnded() {
        if !Thread.isMainThread {
            DispatchQueue.main.async { [weak self] in
                self?.gameEnded()
            }
            return
        }
        GameControlsOverlay.stop()
        finished = false
        engineHasRun = true
        LauncherMusic.shared.playIfAvailable()
    }

    private func appWillResignActive() {
        if finished {
            // The game is running: write its recovery save, then silence its SDL
            // stream. The launcher track was stopped on handover.
            fallout_ios_background_save()
            fallout_ios_pause_game_audio()
        } else {
            // Silence the launcher's music in the background.
            LauncherMusic.shared.stop()
        }
    }

    private func appDidBecomeActive() {
        if finished {
            fallout_ios_resume_game_audio()
            fallout_ios_background_return()
        } else if window != nil {
            // The launch rotation to landscape lands after the launcher's window
            // exists.
            fitToAvailableSpace()
            LauncherMusic.shared.playIfAvailable()
        }
    }

    func present() {
        if !Thread.isMainThread {
            DispatchQueue.main.sync {
                self.present()
            }
            return
        }

        guard !finished else {
            return
        }

        let model = LauncherModel()
        model.relaunchBlocked = engineHasRun
        launcherModel = model
        let root = LauncherView(model: model, onPlay: { [weak self] in
            self?.finish(launchGame: true)
        })

        let controller = UIHostingController(rootView: root)
        controller.view.backgroundColor = UIColor.black
        controller.view.autoresizingMask = [.flexibleWidth, .flexibleHeight]

        // The window takes the space the app is actually given, never a shape
        // guessed from the screen: main() runs before the landscape rotation
        // lands, so the screen can still report portrait metrics, and an iPad can
        // be given a window smaller than its screen. The wrong bounds leave the
        // launcher laid out for a shape it is never shown in.
        let window = launcherWindow()
        // Above SDL's launch screen window (UIWindowLevelNormal + 1).
        window.windowLevel = UIWindow.Level(rawValue: UIWindow.Level.normal.rawValue + 2)
        window.rootViewController = controller
        window.makeKeyAndVisible()
        self.window = window

        fitToAvailableSpace()
        followAvailableSpace()

        // main() keeps control until the game can boot, so run a nested loop;
        // finish(launchGame:) stops it.
        fallout_ios_run_launcher_loop()
    }

    /// A scene-owned window when there is one, so UIKit keeps it the size of the
    /// space the app was given; a landscape window otherwise.
    private func launcherWindow() -> UIWindow {
        if let windowScene = scene() {
            return UIWindow(windowScene: windowScene)
        }
        return UIWindow(frame: availableBounds())
    }

    /// The scene the launcher belongs to, preferring the one in front.
    private func scene() -> UIWindowScene? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        return scenes.first(where: { $0.activationState == .foregroundActive }) ?? scenes.first
    }

    /// The space the launcher may use, in the shape the app is shown in. During
    /// launch the scene still reports portrait metrics until the rotation lands.
    private func availableBounds() -> CGRect {
        let bounds: CGRect
        if let windowScene = window?.windowScene {
            bounds = windowScene.coordinateSpace.bounds
        } else if let windowScene = scene() {
            bounds = windowScene.coordinateSpace.bounds
        } else {
            bounds = UIScreen.main.bounds
        }

        guard bounds.height > bounds.width else {
            return bounds
        }

        return CGRect(x: bounds.minX, y: bounds.minY, width: bounds.height, height: bounds.width)
    }

    private func fitToAvailableSpace() {
        guard let window = window else {
            return
        }

        let bounds = availableBounds()
        guard bounds.width > 0 && bounds.height > 0 else {
            return
        }

        if window.frame != bounds {
            window.frame = bounds
        }
        if let view = window.rootViewController?.view, view.bounds.size != bounds.size {
            view.frame = CGRect(origin: .zero, size: bounds.size)
        }
    }

    /// The launch rotation is not a device rotation, and an iPad window can
    /// resize at any time, so the window is fitted again on every change.
    private func followAvailableSpace() {
        sizeObservers.append(NotificationCenter.default.addObserver(
            forName: UIDevice.orientationDidChangeNotification,
            object: nil,
            queue: .main) { [weak self] _ in
            self?.fitToAvailableSpace()
        })
        UIDevice.current.beginGeneratingDeviceOrientationNotifications()
    }

    private func finish(launchGame: Bool) {
        if !Thread.isMainThread {
            DispatchQueue.main.async { [weak self] in
                self?.finish(launchGame: launchGame)
            }
            return
        }
        guard !finished else {
            return
        }
        finished = true
        if launchGame {
            engineHasRun = true
        }

        // The track belongs to the launcher: nothing else stops it.
        LauncherMusic.shared.stop()

        for observer in sizeObservers {
            NotificationCenter.default.removeObserver(observer)
        }
        sizeObservers.removeAll()
        UIDevice.current.endGeneratingDeviceOrientationNotifications()

        window?.isHidden = true
        let closingWindow = window
        window = nil

        // Let the tap finish dispatching before the window and its SwiftUI
        // hierarchy go away, then hand control back to the engine.
        DispatchQueue.main.async {
            closingWindow?.rootViewController = nil
            if launchGame, let slot = self.launcherModel?.launchSlot {
                fallout_ios_request_load_slot(Int32(slot))
            }
            fallout_launcher_finish(Int32(launchGame ? 1 : 0))
        }
    }
}

/// Haptics with reused generators, coalesced so rapid events cannot
/// backlog main-queue blocks or arrive bunched, and always fired on the
/// main thread (L18/M16).
enum LauncherHaptics {
    private static let selectionGenerator = UISelectionFeedbackGenerator()
    private static let impactGenerator = UIImpactFeedbackGenerator(style: .light)
    private static let notificationGenerator = UINotificationFeedbackGenerator()
    private static var lastFired: [String: Date] = [:]
    private static let lock = NSLock()

    private static func fire(_ kind: String, minimumInterval: TimeInterval, _ work: @escaping () -> Void) {
        lock.lock()
        let now = Date()
        let allowed = lastFired[kind].map { now.timeIntervalSince($0) >= minimumInterval } ?? true
        if allowed {
            lastFired[kind] = now
        }
        lock.unlock()
        guard allowed else {
            return
        }
        if Thread.isMainThread {
            work()
        } else {
            DispatchQueue.main.async(execute: work)
        }
    }

    static func selection() {
        fire("selection", minimumInterval: 0.06) {
            selectionGenerator.selectionChanged()
        }
    }

    static func impact() {
        fire("impact", minimumInterval: 0.06) {
            impactGenerator.impactOccurred()
        }
    }

    static func notification(_ type: UINotificationFeedbackGenerator.FeedbackType) {
        fire("notification", minimumInterval: 0.25) {
            notificationGenerator.notificationOccurred(type)
        }
    }
}

// MARK: - In-game controls

// Native controls over SDL's view in the black margins beside the HUD. Real
// UIKit views, so SDL never sees their touches and the rest of the screen keeps
// working as before.

private enum ControlTheme {
    /// The colour the player picked for the controls: it tints the glyphs, labels
    /// and wash; plates, outlines and shadows stay neutral so the game is not
    /// tinted underneath them.
    static var control: UIColor {
        let key = LauncherModel.optionKey("buttonColour", for: ControlLayout.activeGame())
        let index = UserDefaults.standard.integer(forKey: key)
        return ControlColour(rawValue: index)?.uiColor ?? .white
    }

    static var panel: UIColor {
        return VaultUI.controlFill.withAlphaComponent(0.78)
    }

    static var solidPanel: UIColor {
        return VaultUI.controlFill
    }

    static var border: UIColor {
        return VaultUI.controlBorder
    }

    static var content: UIColor {
        return VaultUI.controlContent
    }

    static var pressed: UIColor {
        return VaultUI.controlPressed
    }

    static var pressedEdge: UIColor {
        return UIColor(white: 0.55, alpha: 1)
    }

    static var innerEdge: UIColor {
        return UIColor(white: 1, alpha: 0.10)
    }

    static var wash: UIColor {
        return control.withAlphaComponent(0.20)
    }
}

enum TouchControl: String, CaseIterable, Identifiable, Hashable {
    case joystick
    case back
    case pip
    case action
    case skip
    case inv
    case map
    case cha
    case skill
    case swap
    case end
    case reload
    case fireMode
    case load
    case saves
    case quickSave
    case tray

    var id: String { rawValue }

    var label: String {
        let english: String
        switch self {
        case .joystick: english = "CAMERA"
        case .back: english = "BACK"
        case .pip: english = "PIP"
        case .action: english = "MOVE"
        case .skip: english = "END TURN"
        case .inv: english = "INV"
        case .map: english = "MAP"
        case .cha: english = "CHA"
        case .skill: english = "SKILL"
        case .swap: english = "SWAP"
        case .end: english = "END\nCOMBAT"
        case .reload: english = "RELOAD"
        case .fireMode: english = "ATTACK MODE"
        case .load: english = "LOAD"
        case .saves: english = "SAVE"
        case .quickSave: english = "QUICK SAVE"
        case .tray: english = "TRAY"
        }
        return L.t(english)
    }

    var symbol: String {
        switch self {
        case .joystick: return "circle.dashed"
        case .back: return "chevron.backward"
        case .pip: return "book.closed"
        case .action: return "arrow.up.and.down.and.arrow.left.and.right"
        case .skip: return "forward.end"
        case .inv: return "bag"
        case .map: return "map"
        case .cha: return "person"
        case .skill: return "star"
        case .swap: return "arrow.left.arrow.right"
        case .end: return "xmark"
        case .reload: return "arrow.clockwise"
        case .fireMode: return "scope"
        case .load: return "tray.and.arrow.down"
        case .saves: return "tray.full"
        case .quickSave: return "bolt.fill"
        case .tray: return "chevron.right"
        }
    }

    /// Both games keep independent control sets and layouts. Reload and attack
    /// mode only show when the running engine reports them available.
    static func controls(for game: FalloutGame) -> [TouchControl] {
        return allCases
    }

    /// MAP, CHA and INV, in that order, along the bottom right corner.
    static func bottomRow(for profile: LayoutProfile) -> [TouchControl] {
        return [.map, .cha, .inv]
    }

    /// The space between two neighbouring controls at their own size.
    static func gap(in bounds: CGSize) -> CGFloat {
        return max(2, min(bounds.width * 0.05625, bounds.height * 0.130) * 0.08)
    }

    /// Normalized center of the control on the game view. The editor stores the
    /// same coordinates, so layouts survive resolution and orientation changes.
    func defaultCenter(for profile: LayoutProfile = .full, in bounds: CGSize = UIScreen.main.bounds.size) -> CGPoint {
        if profile == .half {
            return presetCenter(in: bounds)
        }

        switch self {
        case .quickSave:
            return CGPoint(x: 0.9550, y: 0.1054)
        case .tray:
            let save = TouchControl.quickSave.defaultCenter(for: profile, in: bounds)
            let size = TouchControl.quickSave.defaultSize(in: bounds, profile: profile)
            let side = TouchControl.tray.defaultSize(in: bounds, profile: profile).width
            let step = size.width / 2 + side / 2
            let direction: CGFloat = ControlLayout.traySide(profile: profile, game: ControlLayout.activeGame()) == .left ? -1 : 1
            return CGPoint(x: save.x + direction * step / max(bounds.width, 1), y: save.y)
        case .load:
            return CGPoint(x: 0.8493, y: 0.1029)
        case .saves:
            return CGPoint(x: 0.7800, y: 0.1020)
        case .pip:
            return CGPoint(x: 0.1565, y: 0.6063)
        case .back:
            return CGPoint(x: 0.2209, y: 0.7154)
        case .joystick:
            return CGPoint(x: 0.1165, y: 0.8308)
        case .end:
            return CGPoint(x: 0.8646, y: 0.2547)
        case .fireMode:
            return CGPoint(x: 0.9517, y: 0.2565)
        case .skill:
            return CGPoint(x: 0.8389, y: 0.7934)
        case .swap:
            return CGPoint(x: 0.9655, y: 0.4026)
        case .skip:
            return CGPoint(x: 0.9454, y: 0.6270)
        case .action:
            return CGPoint(x: 0.9327, y: 0.8385)
        case .reload:
            return CGPoint(x: 0.8389, y: 0.9260)
        case .map:
            return CGPoint(x: 0.0937, y: 0.2195)
        case .cha:
            return CGPoint(x: 0.0931, y: 0.3892)
        case .inv:
            return CGPoint(x: 0.0931, y: 0.5585)
        }
    }

    func presetCenter(in bounds: CGSize) -> CGPoint {
        switch self {
        case .quickSave:
            return CGPoint(x: 0.0569, y: 0.0758)
        case .tray:
            return CGPoint(x: 0.1132, y: 0.0750)
        case .load:
            return CGPoint(x: 0.1686, y: 0.0750)
        case .saves:
            return CGPoint(x: 0.2434, y: 0.0750)
        case .pip:
            return CGPoint(x: 0.0979, y: 0.4114)
        case .back:
            return CGPoint(x: 0.1063, y: 0.5649)
        case .joystick:
            return CGPoint(x: 0.1170, y: 0.8110)
        case .end:
            return CGPoint(x: 0.9515, y: 0.0750)
        case .fireMode:
            return CGPoint(x: 0.8750, y: 0.0750)
        case .skill:
            return CGPoint(x: 0.9594, y: 0.2000)
        case .swap:
            return CGPoint(x: 0.9594, y: 0.3250)
        case .skip:
            return CGPoint(x: 0.9444, y: 0.5320)
        case .action:
            return CGPoint(x: 0.9415, y: 0.6900)
        case .reload:
            return CGPoint(x: 0.8550, y: 0.6900)
        case .map:
            return CGPoint(x: 0.8347, y: 0.9071)
        case .cha:
            return CGPoint(x: 0.8953, y: 0.9071)
        case .inv:
            return CGPoint(x: 0.9559, y: 0.9071)
        }
    }

    /// The phone the control layout was designed on, in points.
    static let designScreen = CGSize(width: 852, height: 393)

    /// How much bigger this screen is than the design phone, as one factor for
    /// both sides so each control keeps its shape: widths from the screen's width
    /// and heights from its height turn SKIP, ACTION, MAP, CHA and INV into tall
    /// blocks on a 4:3 tablet and flat bars on a 2:1 phone.
    static func sizeUnit(in bounds: CGSize) -> CGFloat {
        return max(0.75, min(bounds.width / designScreen.width,
                             bounds.height / designScreen.height))
    }

    /// Base size in points before the global and per-control scale. The HUD-row
    /// buttons are rectangles so they fill the side strip.
    func defaultSize(in bounds: CGSize, profile: LayoutProfile = .full) -> CGSize {
        let size = designSize()
        let unit = TouchControl.sizeUnit(in: bounds)
        return CGSize(width: size.width * unit, height: size.height * unit)
    }

    /// This control's size on the phone the layout was designed on, in points.
    private func designSize() -> CGSize {
        let bounds = TouchControl.designScreen
        let square = min(bounds.width * 0.05625, bounds.height * 0.130)
        switch self {
        case .quickSave:
            return CGSize(width: square * 1.51, height: square)
        case .tray:
            return CGSize(width: square * 0.56, height: square)
        case .load, .saves:
            return CGSize(width: square * 1.25, height: square)
        case .pip:
            let side = min(bounds.width * 0.0644, bounds.height * 0.143)
            return CGSize(width: side, height: side)
        case .back:
            let side = min(bounds.width * 0.0670, bounds.height * 0.149)
            return CGSize(width: side, height: side)
        case .joystick:
            let side = bounds.height * 0.318
            return CGSize(width: side, height: side)
        case .end, .fireMode:
            return CGSize(width: square * 1.28, height: square)
        case .skill, .swap:
            return CGSize(width: square, height: square)
        case .skip:
            return CGSize(width: bounds.width * 0.0838, height: bounds.height * 0.135)
        case .action:
            return CGSize(width: bounds.width * 0.0925, height: bounds.height * 0.171)
        case .reload:
            let side = min(bounds.width * 0.055, bounds.height * 0.125)
            return CGSize(width: side, height: side)
        case .map, .cha, .inv:
            return CGSize(width: bounds.width * 0.0606, height: bounds.height * 0.1665)
        }
    }
}

enum LayoutProfile: String {
    case full
    case half
}

enum ControlLayout {
    private static let layoutVersionKey = "launcher.controlLayoutVersion"
    private static let layoutVersion = 25
    private static let sideSuffix = ".side"
    private static let xSuffix = ".x"
    private static let ySuffix = ".y"
    private static let scaleSuffix = ".scale"

    static func activeGame() -> FalloutGame {
        FalloutGame(rawValue: UserDefaults.standard.string(forKey: "launcher.game") ?? "") ?? .fallout1
    }

    private static func key(_ control: TouchControl, _ suffix: String, profile: LayoutProfile, game: FalloutGame) -> String {
        return "launcher.control.\(game.rawValue).\(profile.rawValue).\(control.rawValue)\(suffix)"
    }

    private static func previousKey(_ control: TouchControl, _ suffix: String, profile: LayoutProfile) -> String {
        return "launcher.control.\(profile.rawValue).\(control.rawValue)\(suffix)"
    }

    private static func legacyKey(_ control: TouchControl, _ suffix: String) -> String {
        return "launcher.control.\(control.rawValue)\(suffix)"
    }

    /// Which layout the resolution setting uses: the launcher saves width/height
    /// before handing over, so the overlay can match it without a switch.
    static func profileForCurrentResolution() -> LayoutProfile {
        let defaults = UserDefaults.standard
        let game = activeGame()
        let native = LauncherModel.nativeResolution()
        let half = LauncherModel.displayResolution(divisor: 3, native: native)
        let full = LauncherModel.displayResolution(divisor: 2, native: native)
        let width = defaults.object(forKey: LauncherModel.optionKey("width", for: game)) as? Int ?? half.0
        let height = defaults.object(forKey: LauncherModel.optionKey("height", for: game)) as? Int ?? half.1
        // Tolerant matching, as the model's preset selection already is: a
        // size a few pixels off (saved on another screen, or rounded) still
        // means the preset it is nearest, instead of falling through to
        // FULL (L5).
        let halfDistance = abs(width - half.0) + abs(height - half.1)
        let fullDistance = abs(width - full.0) + abs(height - full.1)
        return halfDistance <= fullDistance ? .half : .full
    }

    /// Finite-safe clamp for values read from defaults or an import file:
    /// min/max alone propagate NaN into centres, scales and frame sizes.
    static func sanitised(_ value: Double, _ lower: Double, _ upper: Double, fallback: Double) -> Double {
        guard value.isFinite else {
            return fallback
        }
        return min(max(value, lower), upper)
    }

    /// The player's opacity setting for the in-game controls.
    static func controlsOpacity() -> CGFloat {
        let value = UserDefaults.standard.object(
            forKey: LauncherModel.optionKey("controlsOpacity", for: activeGame())) as? Double ?? 1
        return CGFloat(sanitised(value, 0.10, 1, fallback: 1))
    }

    /// Whether the in-game controls are drawn; on unless switched off for this
    /// game.
    static func touchControls() -> Bool {
        let value = UserDefaults.standard.object(
            forKey: LauncherModel.optionKey("touchControls", for: activeGame())) as? Bool
        return value ?? true
    }

    static func autoTarget() -> Bool {
        let value = UserDefaults.standard.object(
            forKey: LauncherModel.optionKey("autoTarget", for: activeGame())) as? Bool
        return value ?? true
    }

    /// The first build with the reference layout reused drag positions from the
    /// older oversized layout: copy the existing layout into FULL, then start
    /// HALF from its own defaults.
    static func migrateIfNeeded() {
        let defaults = UserDefaults.standard
        let previous = defaults.integer(forKey: layoutVersionKey)
        guard previous < layoutVersion else {
            return
        }

        // Legacy (pre-profile) and previous (pre-game-qualified) keys are
        // copied only for the versions they were written by, only where the
        // current key is absent — never over a newer layout — and are
        // removed in every migration so stale values cannot resurface on a
        // later version bump (L4). Version 25 exists to run this cleanup
        // on installs that already passed the older steps.
        let copyLegacy = previous < 11
        for control in TouchControl.allCases {
            for suffix in [xSuffix, ySuffix, scaleSuffix] {
                let legacy = legacyKey(control, suffix)
                let target = key(control, suffix, profile: .full, game: .fallout1)
                if copyLegacy, defaults.object(forKey: target) == nil,
                   let value = defaults.object(forKey: legacy) {
                    defaults.set(value, forKey: target)
                }
                defaults.removeObject(forKey: legacy)

                for profile in [LayoutProfile.full, .half] {
                    let previousKey = previousKey(control, suffix, profile: profile)
                    let qualified = key(control, suffix, profile: profile, game: .fallout1)
                    if copyLegacy, defaults.object(forKey: qualified) == nil,
                       let value = defaults.object(forKey: previousKey) {
                        defaults.set(value, forKey: qualified)
                    }
                    defaults.removeObject(forKey: previousKey)
                }
            }
            defaults.removeObject(forKey: legacyKey(control, sideSuffix))
            for profile in [LayoutProfile.full, .half] {
                defaults.removeObject(forKey: previousKey(control, sideSuffix, profile: profile))
            }
        }

        // Version 17 put every control back on the original layout, so stored
        // positions are cleared; the player's sizes keep their meaning.
        if previous < 17 {
            for game in FalloutGame.allCases {
                for profile in [LayoutProfile.full, .half] {
                    for control in TouchControl.allCases {
                        defaults.removeObject(forKey: key(control, xSuffix, profile: profile, game: game))
                        defaults.removeObject(forKey: key(control, ySuffix, profile: profile, game: game))
                    }
                }
            }
        }

        // Version 18 joins QUICK SAVE and its chevron into one assembly, which
        // only reads right when the two sit flush: their positions are cleared so
        // they come back joined; other controls and sizes are kept.
        if previous < 18 {
            for game in FalloutGame.allCases {
                for profile in [LayoutProfile.full, .half] {
                    for control in [TouchControl.quickSave, .tray] {
                        defaults.removeObject(forKey: key(control, xSuffix, profile: profile, game: game))
                        defaults.removeObject(forKey: key(control, ySuffix, profile: profile, game: game))
                    }
                }
            }
        }

        if previous < 19 {
            for game in FalloutGame.allCases {
                for control in TouchControl.allCases {
                    defaults.removeObject(forKey: key(control, xSuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, ySuffix, profile: .full, game: game))
                }
            }
        }

        if previous < 20 {
            for game in FalloutGame.allCases {
                for control in TouchControl.allCases {
                    defaults.removeObject(forKey: key(control, xSuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, ySuffix, profile: .full, game: game))
                }
                defaults.removeObject(forKey: key(.tray, sideSuffix, profile: .full, game: game))
            }
        }

        if previous < 21 {
            for game in FalloutGame.allCases {
                for control in TouchControl.allCases {
                    defaults.removeObject(forKey: key(control, xSuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, ySuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, scaleSuffix, profile: .full, game: game))
                }
                defaults.removeObject(forKey: key(.tray, sideSuffix, profile: .full, game: game))
            }
        }

        if previous < 22 {
            for game in FalloutGame.allCases {
                for control in TouchControl.allCases {
                    defaults.removeObject(forKey: key(control, xSuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, ySuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, scaleSuffix, profile: .full, game: game))
                }
                defaults.removeObject(forKey: key(.tray, sideSuffix, profile: .full, game: game))
            }
        }

        if previous < 23 {
            for game in FalloutGame.allCases {
                for control in TouchControl.allCases {
                    defaults.removeObject(forKey: key(control, xSuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, ySuffix, profile: .full, game: game))
                    defaults.removeObject(forKey: key(control, scaleSuffix, profile: .full, game: game))
                }
                defaults.removeObject(forKey: key(.tray, sideSuffix, profile: .full, game: game))
            }
        }

        defaults.set(layoutVersion, forKey: layoutVersionKey)
    }

    static func center(for control: TouchControl, profile: LayoutProfile, game: FalloutGame) -> CGPoint {
        let defaults = UserDefaults.standard
        guard let x = defaults.object(forKey: key(control, xSuffix, profile: profile, game: game)) as? Double,
              let y = defaults.object(forKey: key(control, ySuffix, profile: profile, game: game)) as? Double,
              x.isFinite, y.isFinite else {
            return control.defaultCenter(for: profile)
        }
        return CGPoint(x: sanitised(x, 0, 1, fallback: 0.5),
                       y: sanitised(y, 0, 1, fallback: 0.5))
    }

    static func setCenter(_ point: CGPoint, for control: TouchControl, profile: LayoutProfile, game: FalloutGame) {
        // A non-finite centre is refused rather than persisted, where it
        // would make the control vanish (L3/L5).
        guard point.x.isFinite, point.y.isFinite else {
            return
        }
        let defaults = UserDefaults.standard
        defaults.set(sanitised(Double(point.x), 0, 1, fallback: 0.5), forKey: key(control, xSuffix, profile: profile, game: game))
        defaults.set(sanitised(Double(point.y), 0, 1, fallback: 0.5), forKey: key(control, ySuffix, profile: profile, game: game))
    }

    static func defaultScale(for control: TouchControl, profile: LayoutProfile) -> CGFloat {
        guard profile == .full else {
            return 1.0
        }

        switch control {
        case .action:
            return 1.35
        case .skip:
            return 1.19
        case .end, .fireMode:
            return 1.21
        case .skill, .swap:
            return 1.06
        case .reload:
            return 1.07
        case .quickSave, .load, .saves:
            return 0.95
        default:
            return 1.0
        }
    }

    static func scale(for control: TouchControl, profile: LayoutProfile, game: FalloutGame) -> CGFloat {
        if let value = UserDefaults.standard.object(forKey: key(control, scaleSuffix, profile: profile, game: game)) as? Double,
           value.isFinite {
            return CGFloat(sanitised(value, 0.55, 2.0, fallback: 1))
        }
        return defaultScale(for: control, profile: profile)
    }

    static func setScale(_ scale: CGFloat, for control: TouchControl, profile: LayoutProfile, game: FalloutGame) {
        guard scale.isFinite else {
            return
        }
        UserDefaults.standard.set(sanitised(Double(scale), 0.55, 2.0, fallback: 1), forKey: key(control, scaleSuffix, profile: profile, game: game))
    }

    static func displaySize(for control: TouchControl, in bounds: CGSize, profile: LayoutProfile, game: FalloutGame) -> CGSize {
        let defaults = UserDefaults.standard
        let name = control == .joystick ? "joystickScale" : "buttonScale"
        let storedGlobal = defaults.object(forKey: LauncherModel.optionKey(name, for: game)) as? Double ?? 1.0
        let global = CGFloat(sanitised(storedGlobal, 0.55, 2.0, fallback: 1))
        let base = control.defaultSize(in: bounds, profile: profile)
        let factor = global * scale(for: control, profile: profile, game: game)
        let safeBounds = CGSize(width: bounds.width.isFinite ? max(bounds.width, 0) : 0,
                                height: bounds.height.isFinite ? max(bounds.height, 0) : 0)
        let width = base.width.isFinite ? base.width * factor : 22
        let height = base.height.isFinite ? base.height * factor : 22
        return CGSize(
            width: max(22, min(max(safeBounds.width * 0.45, 22), width.isFinite ? width : 22)),
            height: max(22, min(max(safeBounds.height * 0.45, 22), height.isFinite ? height : 22))
        )
    }

    enum TraySide: Int {
        case right = 0
        case left = 1
    }

    static func traySide(profile: LayoutProfile, game: FalloutGame) -> TraySide {
        let defaults = UserDefaults.standard
        if let raw = defaults.object(forKey: key(.tray, sideSuffix, profile: profile, game: game)) as? Int {
            return TraySide(rawValue: raw) ?? .right
        }
        return profile == .full ? .left : .right
    }

    static func setTraySide(_ side: TraySide, profile: LayoutProfile, game: FalloutGame) {
        UserDefaults.standard.set(side.rawValue, forKey: key(.tray, sideSuffix, profile: profile, game: game))
    }

    static func quickSaveFrame(profile: LayoutProfile, game: FalloutGame, in bounds: CGSize) -> CGRect {
        let stored = center(for: .quickSave, profile: profile, game: game)
        let size = displaySize(for: .quickSave, in: bounds, profile: profile, game: game)
        return CGRect(x: stored.x * bounds.width - size.width / 2,
                      y: stored.y * bounds.height - size.height / 2,
                      width: size.width,
                      height: size.height)
    }

    static func centerPoint(for control: TouchControl, profile: LayoutProfile, game: FalloutGame, in bounds: CGSize) -> CGPoint {
        if control == .tray {
            let quick = quickSaveFrame(profile: profile, game: game, in: bounds)
            let traySize = displaySize(for: .tray, in: bounds, profile: profile, game: game)
            let trayX = traySide(profile: profile, game: game) == .left
                ? quick.minX - traySize.width / 2
                : quick.maxX + traySize.width / 2
            return CGPoint(x: trayX, y: quick.midY)
        }

        let stored = center(for: control, profile: profile, game: game)
        return CGPoint(x: stored.x * bounds.width, y: stored.y * bounds.height)
    }

    static func reset(profile: LayoutProfile, game: FalloutGame) {
        let defaults = UserDefaults.standard
        // Every control, not only this game's: a layout imported from the
        // other game may have stored values for controls this game lacks.
        for control in TouchControl.allCases {
            defaults.removeObject(forKey: key(control, xSuffix, profile: profile, game: game))
            defaults.removeObject(forKey: key(control, ySuffix, profile: profile, game: game))
            defaults.removeObject(forKey: key(control, scaleSuffix, profile: profile, game: game))
            defaults.removeObject(forKey: key(control, sideSuffix, profile: profile, game: game))
        }
    }

    /// Both profiles of one game: the CONTROLS page reset.
    static func resetAllProfiles(game: FalloutGame) {
        for profile in [LayoutProfile.full, .half] {
            reset(profile: profile, game: game)
        }
    }

    /// Every stored layout: both games, both profiles, plus any legacy or
    /// previous keys still lying around. RESET ALL (L1).
    static func resetEverything() {
        let defaults = UserDefaults.standard
        for game in FalloutGame.allCases {
            resetAllProfiles(game: game)
        }
        for control in TouchControl.allCases {
            for suffix in [xSuffix, ySuffix, scaleSuffix, sideSuffix] {
                defaults.removeObject(forKey: legacyKey(control, suffix))
                for profile in [LayoutProfile.full, .half] {
                    defaults.removeObject(forKey: previousKey(control, suffix, profile: profile))
                }
            }
        }
    }

    static func allCenters(profile: LayoutProfile, game: FalloutGame) -> [TouchControl: CGPoint] {
        var centers: [TouchControl: CGPoint] = [:]
        for control in TouchControl.controls(for: game) {
            centers[control] = center(for: control, profile: profile, game: game)
        }
        return centers
    }

    static func allScales(profile: LayoutProfile, game: FalloutGame) -> [TouchControl: CGFloat] {
        var scales: [TouchControl: CGFloat] = [:]
        for control in TouchControl.controls(for: game) {
            scales[control] = scale(for: control, profile: profile, game: game)
        }
        return scales
    }
}

enum ScreenMode: Int {
    case game = 0
    case inventory = 1
    case loot = 2
    case barter = 3
    case dialogue = 4
    case character = 5
    case pipboy = 6
    case skilldex = 7
    case automap = 8
    case worldmap = 9
    case options = 10
    case saves = 11

    /// Drawn like the inventory, but the touch layer keeps the trackpad here.
    case useOn = 12

    case pickAmount = 13

    /// A menu for the overlay's purposes: the HUD steps aside and only BACK
    /// stays.
    case calledShot = 14

    case death = 15

    case menu = 16

    var isMenu: Bool {
        return self != .game
    }

    var listsItems: Bool {
        switch self {
        case .inventory, .loot, .barter:
            return true
        default:
            return false
        }
    }
}

final class GameControlsOverlay: UIView {
    /// A subview of the engine's own window, like the original single-engine
    /// build. A separate window above SDL looks the same but stops the engine
    /// receiving touches in the empty area, which kills the trackpad cursor
    /// (touch.cc and mouse.cc turn finger events into mouse movement).
    private static let overlayTag = 0xF0110
    /// Keeps the overlay alive across SDL window changes.
    private static var installedOverlay: GameControlsOverlay?

    private let joystick = CameraJoystickControl()
    private let actionButton = LabeledControlButton(
        title: TouchControl.action.label,
        symbol: "hand.tap",
        iconPointSize: 18
    )
    private let backButton = LabeledControlButton(
        title: TouchControl.back.label,
        symbol: "chevron.backward",
        iconPointSize: 18
    )
    private let skipButton = LabeledControlButton(
        title: TouchControl.skip.label,
        symbol: "forward.end",
        iconPointSize: 18,
        accent: true,
        labelLines: 2
    )
    private let skillButton = LabeledControlButton(
        title: TouchControl.skill.label,
        symbol: "star",
        iconPointSize: 18
    )
    private let swapButton = LabeledControlButton(
        title: TouchControl.swap.label,
        symbol: "arrow.left.arrow.right",
        iconPointSize: 18
    )
    private let endButton = LabeledControlButton(
        title: TouchControl.end.label,
        symbol: "xmark",
        iconPointSize: 18,
        labelLines: 2
    )
    private let reloadButton = LabeledControlButton(
        title: TouchControl.reload.label,
        symbol: "arrow.clockwise",
        iconPointSize: 16
    )
    private let fireModeButton = LabeledControlButton(
        title: TouchControl.fireMode.label,
        symbol: "scope",
        iconPointSize: 16,
        labelLines: 2
    )
    private let savesButton = LabeledControlButton(
        title: TouchControl.saves.label,
        symbol: "tray.full",
        iconPointSize: 16
    )
    private let loadButton = LabeledControlButton(
        title: TouchControl.load.label,
        symbol: "tray.and.arrow.down",
        iconPointSize: 16
    )
    private let quickSaveButton = LabeledControlButton(
        title: TouchControl.quickSave.label,
        symbol: "bolt.fill",
        iconPointSize: 17,
        labelLines: 2,
        layout: .horizontal
    )
    private let trayButton = LabeledControlButton(
        title: "",
        symbol: "chevron.right",
        iconPointSize: 15
    )
    private let saveAssembly = VaultPanelView()
    private let saveDivider = UIView()
    private let pipButton = LabeledControlButton(
        title: TouchControl.pip.label,
        symbol: "book.closed",
        iconPointSize: 14
    )
    private let movieShield = UIView()
    private let skipMovieButton = MovieSkipButton()
    private let lookButton = LabeledControlButton(
        title: "INSPECT",
        symbol: "eye",
        iconPointSize: 16
    )
    private let helpButton = LabeledControlButton(
        title: "",
        symbol: "info",
        iconPointSize: 22
    )
    private let barterButton = LabeledControlButton(
        title: "",
        symbol: "dollarsign.circle",
        iconPointSize: 18
    )
    private let tellAboutButton = LabeledControlButton(
        title: "",
        symbol: "bubble.left",
        iconPointSize: 18
    )
    private let offerButton = LabeledControlButton(
        title: "HOLD OFFER",
        symbol: "arrow.left.arrow.right.circle",
        iconPointSize: 16,
        labelLines: 2
    )
    private let talkButton = LabeledControlButton(
        title: "TALK",
        symbol: "bubble.right",
        iconPointSize: 16
    )
    private let amountAssembly = VaultPanelView()
    private let amountDivider = UIView()
    private let amountAllButton = LabeledControlButton(
        title: "ALL",
        symbol: "hand.point.up.left",
        iconPointSize: 16,
        layout: .horizontal
    )
    private let amountDoneButton = LabeledControlButton(
        title: "DONE",
        symbol: "checkmark",
        iconPointSize: 16,
        layout: .horizontal
    )
    private let stepAssembly = VaultPanelView()
    private let stepDivider = UIView()
    private let amountPlusButton = LabeledControlButton(
        title: "",
        symbol: "plus",
        iconPointSize: 16,
        layout: .horizontal
    )
    private let amountMinusButton = LabeledControlButton(
        title: "",
        symbol: "minus",
        iconPointSize: 16,
        layout: .horizontal
    )
    private var menuRectCache: CGRect?
    private var menuRectScreen: ScreenMode = .game
    private let quickSaveNotice = UIView()
    private let quickSaveNoticeLabel = UILabel()
    private var quickSaveNoticeUntil: Date?
    private var keyboardIsUp = false
    private var pushedUp: CGFloat = 0
    private var keyboardTap: UITapGestureRecognizer?
    private var keyboardSwipe: UISwipeGestureRecognizer?
    private let helpBackdrop = UIVisualEffectView(effect: UIBlurEffect(style: .dark))
    private let helpCard = InventoryHelpCard()
    private let worldMapHint = UILabel()
    private let tutorialBackdrop = UIVisualEffectView(effect: UIBlurEffect(style: .dark))
    private let tutorialCard = TutorialCard()
    private var tutorialHandled = false
    private var currentScreen: ScreenMode = .game
    private let game = ControlLayout.activeGame()
    private var sideButtons: [LabeledControlButton] = []
    private var cursorModeIcon: String?
    private var cursorModeTitle: String?
    private var fireModeValue: Int32 = -2
    private var wasInCombat = false
    private var startCombatShown = false
    private var skipPressedAt: Date?
    private var inspectOn = false
    private var movieWasPlaying = false
    private var lastCursorMode: Int32 = -1
    private var lastModeRequests: Int32 = 0
    private var keepTargeting = false
    private var quickSaveSerial: Int32 = -1
    private var trayOpen = false
    private var aimButtons: [OverlayPlateButton] = []
    /// Set when a finger took one of the panel's rows: the panel closes on the
    /// engine's next frame, behind the attack it starts, so the game's controls
    /// come back at once instead of after the animation.
    private var aimChosen = false

    /// Coalesces off-main refresh requests so an engine thread calling in
    /// a few times a second cannot backlog the main queue (M16).
    private static var refreshPending = false
    private static let refreshLock = NSLock()

    /// Refreshes what the overlay offers. Called from the engine's own loop
    /// between frames, and also where the overlay is first built: that is the
    /// one moment the engine is neither creating its window nor loading a map.
    static func refreshInstalled() {
        if !Thread.isMainThread {
            refreshLock.lock()
            let alreadyPending = refreshPending
            refreshPending = true
            refreshLock.unlock()
            guard !alreadyPending else {
                return
            }
            DispatchQueue.main.async {
                refreshLock.lock()
                refreshPending = false
                refreshLock.unlock()
                refreshInstalled()
            }
            return
        }

        guard let window = sdlWindow() else {
            return
        }

        if installedOverlay == nil {
            attach(to: window)
        } else if let overlay = installedOverlay {
            if overlay.superview !== window {
                attach(to: window)
            } else {
                removeStaleTaggedViews(in: window, keeping: overlay)
                if window.subviews.last !== overlay {
                    window.bringSubviewToFront(overlay)
                }
            }
        }

        installedOverlay?.refreshControls()
    }

    static func autoSaveFailed() {
        if !Thread.isMainThread {
            DispatchQueue.main.async {
                autoSaveFailed()
            }
            return
        }
        installedOverlay?.showAutoSaveNotice()
    }

    static func install() {
        if !Thread.isMainThread {
            DispatchQueue.main.async {
                install()
            }
            return
        }
        ControlLayout.migrateIfNeeded()

        // Fallout 1 calls this from svga_init, once its SDL window exists, so
        // the overlay can be built at once. Fallout 2 calls it before its
        // window exists, and the engine's first refresh builds it there.
        if let window = sdlWindow() {
            attach(to: window)
        }
    }

    /// The game has ended: the overlay goes with it, so nothing is left reading
    /// an engine that has shut itself down.
    static func stop() {
        if !Thread.isMainThread {
            DispatchQueue.main.async {
                stop()
            }
            return
        }
        installedOverlay?.removeFromSuperview()
        installedOverlay = nil
        // No tagged view is left behind in any scene window, even one this
        // class did not install (L20).
        for window in sceneWindows() {
            removeStaleTaggedViews(in: window, keeping: nil)
        }
    }

    /// Every window of every connected scene, foreground-active scene first.
    private static func sceneWindows() -> [UIWindow] {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        let ordered = scenes.sorted { lhs, rhs in
            let rank: (UIWindowScene) -> Int = { scene in
                switch scene.activationState {
                case .foregroundActive: return 0
                case .foregroundInactive: return 1
                default: return 2
                }
            }
            return rank(lhs) < rank(rhs)
        }
        return ordered.flatMap { $0.windows }
    }

    /// SDL's window: a visible normal-level window in the foreground scene
    /// (the launcher is above it and hidden, SDL's launch screen is one
    /// level up). Resolved through scenes rather than the deprecated global
    /// window list, preferring the key window, then the largest (L20).
    private static func sdlWindow() -> UIWindow? {
        let candidates = sceneWindows().filter {
            !$0.isHidden && $0.windowLevel == .normal && $0.alpha > 0
        }
        if let key = candidates.first(where: { $0.isKeyWindow }) {
            return key
        }
        return candidates.max {
            $0.bounds.width * $0.bounds.height < $1.bounds.width * $1.bounds.height
        }
    }

    /// Removes tagged views that are not the tracked overlay, so a stale
    /// view with the overlay's tag can never strand or shadow it.
    private static func removeStaleTaggedViews(in window: UIWindow, keeping overlay: GameControlsOverlay?) {
        for subview in window.subviews where subview.tag == overlayTag && subview !== overlay {
            subview.removeFromSuperview()
        }
    }

    private static func attach(to window: UIWindow) {
        // Adopt a tagged overlay left by an earlier attach if none is
        // tracked; remove any other tagged view. Identity is always the
        // tracked instance afterwards (L20).
        if installedOverlay == nil,
           let existing = window.subviews.first(where: { $0.tag == overlayTag }) as? GameControlsOverlay {
            installedOverlay = existing
        }
        let overlay = installedOverlay ?? GameControlsOverlay(frame: window.bounds)
        installedOverlay = overlay
        removeStaleTaggedViews(in: window, keeping: overlay)
        overlay.tag = overlayTag
        overlay.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        if overlay.frame != window.bounds {
            overlay.frame = window.bounds
        }
        if overlay.superview !== window {
            window.addSubview(overlay)
        }
        window.bringSubviewToFront(overlay)
        overlay.setNeedsLayout()
    }

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = .clear
        isOpaque = false
        isUserInteractionEnabled = true
        isMultipleTouchEnabled = true

        addSubview(joystick)

        actionButton.accessibilityLabel = "Action"
        actionButton.addTarget(self, action: #selector(primaryAction), for: .touchUpInside)
        addSubview(actionButton)

        backButton.accessibilityLabel = "Back"
        backButton.addTarget(self, action: #selector(goBack), for: .touchUpInside)
        addSubview(backButton)

        let sideActions: [(TouchControl, String, Int)] = [
            (.map, "map", 1),
            (.cha, "person", 2),
            (.inv, "bag", 0),
        ]
        for item in sideActions {
            let button = LabeledControlButton(
                title: item.0.label,
                symbol: item.1,
                iconPointSize: 14
            )
            button.tag = item.2
            button.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
            sideButtons.append(button)
            addSubview(button)
        }

        pipButton.tag = 3
        pipButton.accessibilityLabel = "Pip boy"
        pipButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(pipButton)

        skillButton.tag = 4
        skillButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(skillButton)

        swapButton.tag = 7
        swapButton.accessibilityLabel = "Swap weapon"
        swapButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(swapButton)

        endButton.tag = 5
        endButton.accessibilityLabel = "End combat"
        endButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(endButton)

        skipButton.tag = 6
        skipButton.isHidden = true
        skipButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(skipButton)

        reloadButton.tag = 8
        reloadButton.accessibilityLabel = "Reload weapon"
        reloadButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(reloadButton)

        fireModeButton.tag = 9
        fireModeButton.accessibilityLabel = "Change fire mode"
        fireModeButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(fireModeButton)

        savesButton.tag = 10
        savesButton.accessibilityLabel = "Saves"
        savesButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(savesButton)

        loadButton.tag = 11
        loadButton.accessibilityLabel = "Load"
        loadButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(loadButton)

        // The engine's own quick save. QUICK SAVE and the chevron share one
        // plate, so the pair reads as one control with a divider.
        saveAssembly.isHidden = true
        saveAssembly.fill = ControlTheme.panel
        saveAssembly.edge = ControlTheme.border
        saveAssembly.lineWidth = 1.25
        saveAssembly.innerEdge = ControlTheme.innerEdge
        saveAssembly.innerInset = 2
        saveAssembly.shadowOpacity = 0.25
        saveAssembly.corner = 10
        addSubview(saveAssembly)

        saveDivider.isHidden = true
        saveDivider.isUserInteractionEnabled = false
        saveDivider.backgroundColor = ControlTheme.border.withAlphaComponent(0.7)
        addSubview(saveDivider)

        quickSaveButton.tag = 19
        quickSaveButton.accessibilityLabel = "Quick save"
        quickSaveButton.addTarget(self, action: #selector(quickSavePressed), for: .touchUpInside)
        quickSaveButton.drawsOwnPlate = false
        addSubview(quickSaveButton)

        // The chevron beside QUICK SAVE opens the tray that holds LOAD and SAVE.
        trayButton.accessibilityLabel = "Save options"
        trayButton.addTarget(self, action: #selector(trayPressed), for: .touchUpInside)
        trayButton.drawsOwnPlate = false
        addSubview(trayButton)

        quickSaveNotice.isHidden = true
        quickSaveNotice.backgroundColor = VaultUI.controlFill.withAlphaComponent(0.92)
        quickSaveNotice.layer.cornerRadius = 9
        quickSaveNotice.layer.borderWidth = 1.5
        quickSaveNotice.layer.borderColor = ControlTheme.border.cgColor
        quickSaveNotice.isUserInteractionEnabled = false
        addSubview(quickSaveNotice)

        quickSaveNoticeLabel.font = VaultUI.label(10, weight: .semibold)
        quickSaveNoticeLabel.textColor = VaultUI.controlContent
        quickSaveNoticeLabel.numberOfLines = 2
        quickSaveNoticeLabel.textAlignment = .center
        quickSaveNoticeLabel.adjustsFontSizeToFitWidth = true
        quickSaveNoticeLabel.minimumScaleFactor = 0.7
        quickSaveNoticeLabel.isUserInteractionEnabled = false
        quickSaveNotice.addSubview(quickSaveNoticeLabel)

        movieShield.isHidden = true
        addSubview(movieShield)

        lookButton.isHidden = true
        lookButton.accessibilityLabel = "Inspect"
        lookButton.addTarget(self, action: #selector(lookPressed), for: .touchUpInside)
        addSubview(lookButton)

        barterButton.isHidden = true
        barterButton.tag = 20
        barterButton.accessibilityLabel = "Barter"
        barterButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(barterButton)

        tellAboutButton.isHidden = true
        tellAboutButton.tag = 22
        tellAboutButton.accessibilityLabel = "Tell me about"
        tellAboutButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(tellAboutButton)

        offerButton.isHidden = true
        offerButton.accessibilityLabel = "Offer"
        offerButton.solidBackground = true
        // One second: a trade closes for both sides, so the hold is deliberate
        // without feeling stuck.
        offerButton.holdSeconds = 1
        offerButton.onHold = { [weak self] in
            fallout_ios_press_action(23)
            self?.refreshControls()
            self?.successFeedback()
        }
        addSubview(offerButton)

        talkButton.isHidden = true
        talkButton.tag = 24
        talkButton.accessibilityLabel = "Talk"
        talkButton.solidBackground = true
        talkButton.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
        addSubview(talkButton)

        // The called shot panel's own rows: one plate per body part, sitting on
        // the chance the game prints for it.
        for (index, name) in GameControlsOverlay.aimSlotNames.enumerated() {
            let button = OverlayPlateButton(frame: .zero)
            button.tag = index
            button.accessibilityLabel = name
            button.isHidden = true
            button.addTarget(self, action: #selector(aimSlotPressed(_:)), for: .touchUpInside)
            aimButtons.append(button)
            addSubview(button)
        }

        // Two joined plates beside the engine's own "MOVE ITEMS" window, each
        // the size of BACK: ALL over DONE, then + over −. A half draws no plate
        // of its own; the assembly behind it supplies the fill and the divider.
        for (assembly, divider) in [(amountAssembly, amountDivider), (stepAssembly, stepDivider)] {
            assembly.isHidden = true
            assembly.fill = ControlTheme.panel
            assembly.edge = ControlTheme.border
            assembly.lineWidth = 1.25
            assembly.innerEdge = ControlTheme.innerEdge
            assembly.innerInset = 2
            assembly.shadowOpacity = 0.25
            assembly.corner = 10
            addSubview(assembly)

            divider.isHidden = true
            divider.isUserInteractionEnabled = false
            divider.backgroundColor = ControlTheme.border.withAlphaComponent(0.7)
            addSubview(divider)
        }

        for (button, tag, label) in [
            (amountAllButton, 28, "Give all"),
            (amountDoneButton, 29, "Done"),
            (amountPlusButton, 30, "One more"),
            (amountMinusButton, 31, "One less"),
        ] {
            button.isHidden = true
            button.tag = tag
            button.accessibilityLabel = label
            button.backgroundOpacity = 0.9
            button.drawsOwnPlate = false
            button.addTarget(self, action: #selector(sideActionPressed(_:)), for: .touchUpInside)
            addSubview(button)
        }

        keyboardIsUp = false

        NotificationCenter.default.addObserver(self,
                                               selector: #selector(keyboardWillShow),
                                               name: UIResponder.keyboardWillShowNotification,
                                               object: nil)
        NotificationCenter.default.addObserver(self,
                                               selector: #selector(keyboardWillHide),
                                               name: UIResponder.keyboardWillHideNotification,
                                               object: nil)

        // The help button is the same square as INSPECT, so the two read as one
        // column against the menu's edge.
        helpButton.isHidden = true
        helpButton.accessibilityLabel = "Inventory help"
        helpButton.addTarget(self, action: #selector(helpPressed), for: .touchUpInside)
        addSubview(helpButton)

        helpBackdrop.isHidden = true
        helpBackdrop.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(dismissHelp)))
        addSubview(helpBackdrop)

        helpCard.isHidden = true
        updateHelpText(for: .inventory)
        helpCard.onClose = { [weak self] in
            self?.setHelp(visible: false)
        }
        addSubview(helpCard)

        tutorialBackdrop.isHidden = true
        addSubview(tutorialBackdrop)

        tutorialCard.isHidden = true
        tutorialCard.onFinished = { [weak self] in
            self?.finishTutorial()
        }
        addSubview(tutorialCard)

        skipMovieButton.isHidden = true
        skipMovieButton.onTrigger = { [weak self] in
            // Asked again here because the overlay is not refreshed while the
            // engine is busy: this button can outlive the movie, and ESC in the
            // main menu is the key that closes the game.
            if fallout_ios_movie_state() != 0 {
                fallout_ios_back()
            }
            self?.hideMovieControls()
        }
        addSubview(skipMovieButton)

        // One line on the interface's top bar: the world map is panned with two
        // fingers, which the game itself never says.
        worldMapHint.text = L.t("Two-finger drag pans the map")
        worldMapHint.textAlignment = .center
        worldMapHint.textColor = ControlTheme.content
        worldMapHint.shadowColor = .black
        worldMapHint.shadowOffset = CGSize(width: 0, height: 1)
        worldMapHint.adjustsFontSizeToFitWidth = true
        worldMapHint.minimumScaleFactor = 0.7
        worldMapHint.isUserInteractionEnabled = false
        worldMapHint.isHidden = true
        addSubview(worldMapHint)

        refreshControls()
        // No timer: polling from an NSTimer inside the engine's own loop crashed
        // (__NSFireTimer on the main thread, then a read through a null
        // pointer), so the engine is asked only when the player presses
        // something.
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func safeAreaInsetsDidChange() {
        super.safeAreaInsetsDidChange()
        setNeedsLayout()
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        let profile = ControlLayout.profileForCurrentResolution()

        place(joystick, at: .joystick, profile: profile, size: scaledSize(for: .joystick, in: bounds.size, profile: profile))
        place(backButton, at: .back, profile: profile, size: scaledSize(for: .back, in: bounds.size, profile: profile))
        place(pipButton, at: .pip, profile: profile, size: scaledSize(for: .pip, in: bounds.size, profile: profile))
        place(actionButton, at: .action, profile: profile, size: scaledSize(for: .action, in: bounds.size, profile: profile))
        place(skipButton, at: .skip, profile: profile, size: scaledSize(for: .skip, in: bounds.size, profile: profile))

        let row = TouchControl.bottomRow(for: profile)
        for (index, control) in row.enumerated() where index < sideButtons.count {
            place(sideButtons[index], at: control, profile: profile,
                  size: scaledSize(for: control, in: bounds.size, profile: profile))
        }

        place(skillButton, at: .skill, profile: profile, size: scaledSize(for: .skill, in: bounds.size, profile: profile))
        place(swapButton, at: .swap, profile: profile, size: scaledSize(for: .swap, in: bounds.size, profile: profile))
        place(endButton, at: .end, profile: profile, size: scaledSize(for: .end, in: bounds.size, profile: profile))

        place(reloadButton, at: .reload, profile: profile, size: scaledSize(for: .reload, in: bounds.size, profile: profile))
        place(fireModeButton, at: .fireMode, profile: profile, size: scaledSize(for: .fireMode, in: bounds.size, profile: profile))

        place(savesButton, at: .saves, profile: profile, size: scaledSize(for: .saves, in: bounds.size, profile: profile))
        place(loadButton, at: .load, profile: profile, size: scaledSize(for: .load, in: bounds.size, profile: profile))
        place(quickSaveButton, at: .quickSave, profile: profile, size: scaledSize(for: .quickSave, in: bounds.size, profile: profile))
        place(trayButton, at: .tray, profile: profile, size: scaledSize(for: .tray, in: bounds.size, profile: profile))
        placeSaveAssembly()

        if trayButton.glyphName != traySymbol {
            trayButton.set(symbol: traySymbol, title: "",
                           accessibilityLabel: trayOpen ? "Close the save tray" : "Open the save tray")
        }

        let unit = TouchControl.sizeUnit(in: bounds.size)

        if !quickSaveNotice.isHidden {
            let noticeWidth = min(220 * unit, bounds.width * 0.32)
            quickSaveNotice.frame = CGRect(x: quickSaveButton.frame.minX,
                                           y: quickSaveButton.frame.maxY + 6 * unit,
                                           width: max(120 * unit, noticeWidth),
                                           height: 42 * unit)
            quickSaveNoticeLabel.frame = quickSaveNotice.bounds.insetBy(dx: 8 * unit, dy: 4 * unit)
        }

        movieShield.frame = bounds
        helpBackdrop.frame = bounds
        tutorialBackdrop.frame = bounds

        if !tutorialCard.isHidden {
            layoutTutorial()
        }

        // The wide plates over the game's own CANCEL carry the glyph beside the
        // word; every other BACK stacks the two, and only those plates paint an
        // opaque one, so BACK matches the controls beside it elsewhere.
        backButton.layout = currentScreen == .skilldex || currentScreen == .calledShot
            ? .horizontal
            : .stacked
        backButton.solidBackground = currentScreen == .skilldex
            || currentScreen == .options
            || currentScreen == .calledShot

        // The map has no way out of its own, so BACK is its TOWN/WORLD button
        // instead: a magnifier that opens the town view.
        let mapView = currentScreen == .worldmap
        if backButton.glyphName != (mapView ? "magnifyingglass" : "chevron.backward") {
            backButton.set(symbol: mapView ? "magnifyingglass" : "chevron.backward",
                           title: mapView ? "VIEW" : "BACK",
                           accessibilityLabel: mapView ? "Town map" : "Back")
        }

        if currentScreen.isMenu {
            layoutMenuControls()
        }

        if !helpCard.isHidden {
            layoutHelpCard()
        }

        let skipWidth = 120 * unit
        let skipHeight = 40 * unit
        skipMovieButton.frame = CGRect(x: bounds.width - skipWidth - 44 * unit,
                                       y: bounds.height - skipHeight - 58 * unit,
                                       width: skipWidth,
                                       height: skipHeight)
    }

    private func layoutMenuControls() {
        let panel = menuRectCache ?? engineMenuRect()
        let surface = gameSurface()
        let box = panel.map(gameRect) ?? menuBox(for: currentScreen)

        let gap: CGFloat = 6
        let side = min(max(48, surface.height * 0.17), 84)

        if currentScreen == .skilldex, let panel = panel {
            // The skill panel's own CANCEL sits at 48,338 in panel pixels.
            // BACK covers it, dark enough to hide it, so the panel does not
            // offer two ways out.
            let width = min(152, panel.width - 30)
            backButton.solidBackground = true
            backButton.frame = gameRect(CGRect(x: panel.midX - width / 2 + 2, y: panel.minY + 332,
                                               width: max(96, width), height: 34))
            return
        }
        backButton.solidBackground = false

        let clampLeft = max(10, safeAreaInsets.left + 6)
        let clampRight = bounds.width - max(10, safeAreaInsets.right + 6) - side
        let clampTop = max(10, safeAreaInsets.top + 6)
        let clampBottom = bounds.height - max(10, safeAreaInsets.bottom + 6)

        if currentScreen == .calledShot {
            // BACK covers the panel's own CANCEL, as it does on the skill panel,
            // with the glyph beside the word; the aim plates sit on the chances
            // the panel prints.
            if let panel = panel {
                let width = min(190, panel.width - 40)
                backButton.solidBackground = true
                backButton.frame = gameRect(CGRect(x: panel.midX - width / 2 + 1,
                                                  y: panel.minY + 256,
                                                  width: max(120, width),
                                                  height: 40))
            } else {
                backButton.solidBackground = false
                backButton.layout = .stacked
                backButton.frame = clampFrame(CGRect(x: clampLeft, y: clampBottom - side,
                                                    width: side, height: side))
            }
            placeAimButtons(in: panel)
            return
        }

        if currentScreen == .worldmap {
            placeWorldMapHint()
        }

        if currentScreen == .options {
            // The preference window covers the screen. Back keeps the left side,
            // clear of the DEFAULT, DONE and CANCEL row at its bottom, on a plate
            // of its own so it covers whatever it lands on.
            backButton.solidBackground = true
            backButton.frame = clampFrame(CGRect(x: clampLeft, y: clampBottom - side,
                                                width: side, height: side))
            return
        }

        if currentScreen == .pickAmount {
            // BACK keeps its place left of the window. On its right stand two
            // joined plates the size of BACK: ALL over DONE, then + over −.
            let pairHeight = side * 2 + gap
            let top = min(max(clampTop, box.midY - pairHeight / 2), max(clampTop, clampBottom - pairHeight))
            let backY = min(max(clampTop, box.midY - side / 2), max(clampTop, clampBottom - side))
            let rightX = min(max(box.maxX + gap, clampLeft), clampRight)
            let leftX = min(max(box.minX - gap - side, clampLeft), clampRight)
            backButton.frame = CGRect(x: leftX, y: backY, width: side, height: side)

            let half = side / 2
            placeJoined(amountAssembly, amountDivider, at: CGRect(x: rightX, y: top, width: side, height: side))
            amountDoneButton.frame = CGRect(x: rightX, y: top, width: side, height: half)
            amountAllButton.frame = CGRect(x: rightX, y: top + half, width: side, height: half)

            let stepY = top + side + gap
            placeJoined(stepAssembly, stepDivider, at: CGRect(x: rightX, y: stepY, width: side, height: side))
            amountPlusButton.frame = CGRect(x: rightX, y: stepY, width: side, height: half)
            amountMinusButton.frame = CGRect(x: rightX, y: stepY + half, width: side, height: half)
            return
        }

        if currentScreen == .dialogue {
            placeDialogueButtons(in: box)
            return
        }

        if currentScreen == .barter {
            placeBarterControls(in: menuBox(for: .barter), gap: gap, side: side)
            return
        }

        let middle = min(max(box.midY, side / 2 + clampTop), clampBottom - side / 2)

        var leftColumn: [UIView] = [backButton]
        if !offerButton.isHidden {
            leftColumn.append(offerButton)
        }
        let leftHeight = CGFloat(leftColumn.count) * side + CGFloat(leftColumn.count - 1) * gap
        var leftY = min(max(clampTop, middle - leftHeight / 2), max(clampTop, clampBottom - leftHeight))
        let leftX = min(max(box.minX - gap - side, clampLeft), clampRight)
        for view in leftColumn {
            view.frame = CGRect(x: leftX, y: leftY, width: side, height: side)
            leftY += side + gap
        }

        let rightX = max(min(box.maxX + gap, clampRight), clampLeft)
        var column: [UIView] = []
        if !lookButton.isHidden {
            column.append(lookButton)
        }
        if !talkButton.isHidden {
            column.append(talkButton)
        }
        let stackHeight = CGFloat(column.count) * side + CGFloat(max(0, column.count - 1)) * gap
        var y = max(clampTop, middle - stackHeight / 2)
        for view in column {
            view.frame = CGRect(x: rightX, y: y, width: side, height: side)
            y += side + gap
        }

        let helpSide = max(26, min(38, side * 0.5))
        helpButton.frame = clampFrame(CGRect(x: rightX, y: max(clampTop, box.minY + 4),
                                             width: helpSide, height: helpSide))
        helpButton.layer.cornerRadius = max(6, helpSide * 0.20)
    }

    /// A plate split in half by a divider, with one press above it and one below.
    private func placeJoined(_ assembly: VaultPanelView, _ divider: UIView, at frame: CGRect) {
        assembly.frame = frame
        assembly.corner = max(6, min(18, frame.height * 0.20))
        divider.frame = CGRect(x: frame.minX, y: frame.midY, width: frame.width, height: 1)
    }

    private func placeSaveAssembly() {
        let quick = quickSaveButton.frame
        let tray = trayButton.frame
        let height = max(quick.height, tray.height)
        let top = min(quick.minY, tray.minY)
        let left = min(quick.minX, tray.minX)
        let right = max(quick.maxX, tray.maxX)
        saveAssembly.frame = CGRect(x: left, y: top, width: right - left, height: height)
        saveAssembly.corner = max(6, min(min(18, height * 0.20), (right - left) * 0.28))

        let dividerX = tray.midX > quick.midX ? tray.minX - 0.5 : tray.maxX - 0.5
        let dividerHeight = height * 0.62
        saveDivider.frame = CGRect(x: dividerX,
                                   y: saveAssembly.frame.midY - dividerHeight / 2,
                                   width: 1,
                                   height: dividerHeight)
    }

    private func placeBarterControls(in table: CGRect, gap: CGFloat, side: CGFloat) {
        let small = max(34, side * 0.72)
        let middle = table.midY + 6
        let bottom = bounds.height - small - 7

        let offerX = table.minX - gap - small
        let backX = offerX - gap - side
        let innerX = table.maxX + gap
        let outerX = innerX + small + gap

        backButton.frame = clampFrame(CGRect(x: backX, y: middle - side / 2, width: side, height: side))
        offerButton.frame = clampFrame(CGRect(x: offerX + 2, y: bottom + 2, width: small, height: small))
        talkButton.frame = clampFrame(CGRect(x: innerX - 2, y: bottom + 2, width: small, height: small))
        lookButton.frame = clampFrame(CGRect(x: outerX, y: middle - side / 2, width: side, height: side))

        let helpSide = max(26, min(38, side * 0.5))
        helpButton.frame = clampFrame(CGRect(x: outerX, y: max(8, table.minY + 4),
                                             width: helpSide, height: helpSide))
        helpButton.layer.cornerRadius = max(6, helpSide * 0.20)
    }

    /// The called shot panel's own lines, each with the chance the game prints
    /// for that body part, so picking one is a tap instead of a cursor to place.
    private func refreshAimButtons() {
        let open = currentScreen == .calledShot && fallout_ios_aim_chance(0) >= 0
        var changed = false

        for (index, button) in aimButtons.enumerated() {
            let chance = open ? Int(fallout_ios_aim_chance(Int32(index))) : -1
            button.title = chance > 0 ? "\(chance)%" : "X"
            button.isOff = chance <= 0
            button.isEnabled = chance > 0

            let shown = chance >= 0
            if button.isHidden == shown {
                button.isHidden = !shown
                changed = true
            }
        }

        // A button that has just been taken out of hiding needs its place before
        // it is drawn, since it is laid out from the panel the engine reports.
        if changed {
            setNeedsLayout()
        }
    }

    /// Four plates, each centred on the chance the game prints for the body part
    /// it takes. The right column is the left one mirrored about the panel's
    /// centre, so both stand the same distance from their edge.
    private func placeAimButtons(in panel: CGRect?) {
        guard aimButtons.count == GameControlsOverlay.aimSlotNames.count else {
            return
        }

        let unit = gameRect(CGRect(x: 0, y: 0, width: 1, height: 1)).width
        let width = max(42, min(84, 34 * unit))
        let panelBox = panel.map(gameRect)

        for (index, button) in aimButtons.enumerated() where !button.isHidden {
            let readoutIndex = panelBox == nil ? index : index % 4
            var x: Int32 = 0
            var y: Int32 = 0
            var rowWidth: Int32 = 0
            var rowHeight: Int32 = 0
            guard fallout_ios_aim_row_rect(Int32(readoutIndex), &x, &y, &rowWidth, &rowHeight) != 0 else {
                continue
            }

            let row = gameRect(CGRect(x: CGFloat(x), y: CGFloat(y),
                                      width: CGFloat(rowWidth), height: CGFloat(rowHeight)))
            let height = max(28, min(84, row.height * 1.5))
            let centreX = panelBox.map { index < 4 ? row.midX : $0.minX + $0.maxX - row.midX }
                ?? row.midX
            let top = min(max(row.midY - height / 2, 8), max(8, bounds.height - height - 8))
            button.frame = CGRect(x: centreX - width / 2, y: top, width: width, height: height)
        }
    }

    /// One line in the interface's top bar, above the map and centred on it:
    /// the map view is 22..472 of the 640-wide map window, so its middle stands
    /// 73 pixels left of the window's, and the bar is the window's first 21
    /// rows. The map itself is left uncovered.
    private func placeWorldMapHint() {
        let surface = gameSurface()
        let unit = gameRect(CGRect(x: 0, y: 0, width: 1, height: 1)).width
        let windowTop = surface.midY - 240 * unit
        let height = max(14, min(20, 17 * unit))
        let width = max(140, min(surface.width - 24, 260 * unit))
        let centreX = surface.midX - 73 * unit
        let x = min(max(centreX - width / 2, 8), max(8, bounds.width - width - 8))
        worldMapHint.frame = CGRect(x: x,
                                    y: windowTop + max(1, (21 * unit - height) / 2),
                                    width: width,
                                    height: height)
        worldMapHint.font = VaultUI.label(max(10, min(15, 10 * unit)), weight: .semibold)
    }

    private func clampFrame(_ frame: CGRect) -> CGRect {
        let x = min(max(frame.minX, 8), max(8, bounds.width - frame.width - 8))
        let y = min(max(frame.minY, 8), max(8, bounds.height - frame.height - 8))
        return CGRect(x: x, y: y, width: frame.width, height: frame.height)
    }

    private func placeDialogueButtons(in box: CGRect) {
        let unit = gameRect(CGRect(x: 0, y: 0, width: 1, height: 1)).width
        let barterSlot = actionButtonRect(20) ?? CGRect(x: box.minX + 593 * unit,
                                                       y: box.minY + 41 * unit,
                                                       width: 14 * unit,
                                                       height: 14 * unit)
        let aboutSlot = actionButtonRect(22) ?? CGRect(x: box.minX + 593 * unit,
                                                       y: box.minY + 116 * unit,
                                                       width: 14 * unit,
                                                       height: 14 * unit)

        var side = max(30, barterSlot.height + 20)
        let span = abs(aboutSlot.midY - barterSlot.midY)
        if span > 1 {
            side = min(side, span - 6)
        }
        side = max(24, min(side, 44))

        barterButton.solidBackground = true
        tellAboutButton.solidBackground = true
        place(barterButton, on: barterSlot, side: side, extraWidth: 6)
        place(tellAboutButton, on: aboutSlot, side: side, extraWidth: 6)
    }

    private func place(_ button: UIView, on slot: CGRect, side: CGFloat, extraWidth: CGFloat = 0) {
        let width = side + extraWidth
        let x = min(max(slot.midX - width / 2, 8), bounds.width - width - 8)
        let y = min(max(slot.midY - side / 2, 8), bounds.height - side - 8)
        button.frame = CGRect(x: x, y: y, width: width, height: side)
    }

    private func actionButtonRect(_ action: Int32) -> CGRect? {
        var x: Int32 = 0
        var y: Int32 = 0
        var width: Int32 = 0
        var height: Int32 = 0

        guard fallout_ios_action_button_rect(action, &x, &y, &width, &height) != 0,
              width > 1, height > 1 else {
            return nil
        }

        return gameRect(CGRect(x: CGFloat(x), y: CGFloat(y), width: CGFloat(width), height: CGFloat(height)))
    }

    private func updateHelpText(for screen: ScreenMode) {
        if screen == .barter {
            helpCard.text = L.t("Drag an item onto the table to offer it.")
                + "\n\n"
                + L.t("Hold OFFER to make the trade.")
                + "\n\n"
                + L.t("TALK goes back to the conversation.")
                + "\n\n"
                + L.t("Drag your finger to scroll the inventory.")
            return
        }

        helpCard.text = L.t("Hold and drag an item to equip or move it.")
            + "\n\n"
            + L.t("Tap an item while INSPECT is toggled on to see its characteristics.")
            + "\n\n"
            + L.t("Hold an item with INSPECT on to open its extra actions: use, look, unload and drop.")
            + "\n\n"
            + L.t("Drag your finger to scroll the inventory.")
    }

    /// Explained once per game, the first time a world is on screen, and never
    /// again in that install: a new game started later stays quiet.
    private func showTutorialIfNeeded() {
        guard !tutorialHandled else {
            return
        }
        tutorialHandled = true

        guard !UserDefaults.standard.bool(forKey: GameControlsOverlay.tutorialKey) else {
            return
        }

        tutorialCard.show(tips: GameControlsOverlay.tutorialTips)
        tutorialBackdrop.isHidden = false
        tutorialCard.isHidden = false
        setNeedsLayout()
    }

    /// The third tick ends it: the card goes away by itself and the flag keeps it
    /// away for the rest of that game.
    private func finishTutorial() {
        tutorialCard.isHidden = true
        tutorialBackdrop.isHidden = true
        UserDefaults.standard.set(true, forKey: GameControlsOverlay.tutorialKey)
    }

    private func layoutTutorial() {
        // Laid out inside the safe area, so no notch or home indicator sits on
        // the panel and the card stays clear of both.
        let safe = CGRect(x: 0,
                          y: safeAreaInsets.top,
                          width: bounds.width,
                          height: max(0, bounds.height - safeAreaInsets.top - safeAreaInsets.bottom))
        let availableWidth = bounds.width - safeAreaInsets.left - safeAreaInsets.right - 32
        let availableHeight = safe.height - 16

        var width = min(availableWidth, 460)
        var size = tutorialCard.preferredSize(maxWidth: width, maxHeight: availableHeight)

        // A screen too short for the tips trades some width for height before it
        // scrolls, so the smallest phone scrolls as little as possible.
        let widest = min(availableWidth, 520)
        if size.height >= availableHeight, widest > width {
            width = widest
            size = tutorialCard.preferredSize(maxWidth: width, maxHeight: availableHeight)
        }

        let top = max(safe.minY + 8, safe.midY - size.height / 2)
        tutorialCard.frame = CGRect(x: (bounds.width - size.width) / 2,
                                    y: top,
                                    width: size.width,
                                    height: size.height)
    }

    /// One flag per game, so both games teach their own controls the first time
    /// they are played.
    private static var tutorialKey: String {
        return LauncherModel.optionKey("tutorialShown", for: ControlLayout.activeGame())
    }

    /// The called shot panel's rows, down its left column and then its right
    /// one: the order the game prints them in.
    private static let aimSlotNames = ["Head", "Eyes", "Right arm", "Right leg",
                                       "Torso", "Groin", "Left arm", "Left leg"]

    /// The three things the game itself never says out loud.
    private static var tutorialTips: [(String, String)] {
        return [
            (L.t("Camera"),
             L.t("The joystick pad controls the direction you pan. You can also pan using a two-finger drag. Move either in any direction to look around the world.")),
            (L.t("Pointer"),
             L.t("Drag to move the pointer and tap to interact. Some menus let you hold an item to pick it up and drag to scroll through lists, such as Inventory and Barter.")),
            (L.t("Actions"),
             L.t("The on-screen buttons provide contextual actions such as Move, Actions and Use Skills. Target appears during combat, while Use Skills appears when a skill is selected. Available buttons change depending on what you're doing.")),
        ]
    }

    private func layoutHelpCard() {
        let width = min(bounds.width - 60, 520)
        let size = helpCard.preferredSize(maxWidth: width)
        helpCard.frame = CGRect(x: (bounds.width - size.width) / 2,
                                y: (bounds.height - size.height) / 2,
                                width: size.width,
                                height: size.height)
    }

    /// The panel the engine says is on screen, in game pixels.
    private func engineMenuRect() -> CGRect? {
        var x: Int32 = 0
        var y: Int32 = 0
        var width: Int32 = 0
        var height: Int32 = 0

        guard fallout_ios_menu_rect(&x, &y, &width, &height) != 0, width > 1, height > 1 else {
            return nil
        }

        return CGRect(x: CGFloat(x), y: CGFloat(y), width: CGFloat(width), height: CGFloat(height))
    }

    /// A rectangle in game pixels, drawn where the engine draws its screen on
    /// this display.
    private func gameRect(_ rect: CGRect) -> CGRect {
        let surface = gameSurface()
        let defaults = UserDefaults.standard
        let width = CGFloat(defaults.object(forKey: LauncherModel.optionKey("width", for: game)) as? Int ?? 640)
        let height = CGFloat(defaults.object(forKey: LauncherModel.optionKey("height", for: game)) as? Int ?? 480)
        guard width > 1, height > 1 else {
            return surface
        }

        let scale = surface.width / width
        return CGRect(x: surface.minX + rect.minX * scale,
                      y: surface.minY + rect.minY * scale,
                      width: rect.width * scale,
                      height: rect.height * scale)
    }

    private func menuBox(for screen: ScreenMode) -> CGRect {
        let surface = gameSurface()
        let defaults = UserDefaults.standard
        let width = CGFloat(defaults.object(forKey: LauncherModel.optionKey("width", for: game)) as? Int ?? 0)
        let height = CGFloat(defaults.object(forKey: LauncherModel.optionKey("height", for: game)) as? Int ?? 0)
        guard width > 1, height > 1 else {
            return surface
        }

        let design = menuDesignBox(for: screen)
        let scale = surface.width / width
        let originX = surface.minX + (width - 640) / 2 * scale
        let originY = surface.minY + (height - 480) / 2 * scale
        return CGRect(x: originX + design.minX * scale,
                      y: originY + design.minY * scale,
                      width: design.width * scale,
                      height: design.height * scale)
    }

    private func menuDesignBox(for screen: ScreenMode) -> CGRect {
        switch screen {
        case .inventory:
            return CGRect(x: 80, y: 0, width: 499, height: 377)
        case .loot:
            return CGRect(x: 80, y: 0, width: 537, height: 376)
        case .barter:
            return CGRect(x: 80, y: 290, width: 480, height: 180)
        case .automap:
            return CGRect(x: 60, y: 0, width: 519, height: 480)
        case .dialogue:
            return CGRect(x: 127, y: 225, width: 393, height: 227)
        default:
            return CGRect(x: 0, y: 0, width: 640, height: 480)
        }
    }

    /// A rectangle in the game's own 640x480 design space, drawn where the
    /// engine draws that space on this display.
    private func designRect(_ design: CGRect) -> CGRect {
        let surface = gameSurface()
        let scale = surface.width / 640
        return CGRect(x: surface.minX + design.minX * scale,
                      y: surface.minY + design.minY * scale,
                      width: design.width * scale,
                      height: design.height * scale)
    }

    private func gameSurface() -> CGRect {
        let defaults = UserDefaults.standard
        let width = CGFloat(defaults.object(forKey: LauncherModel.optionKey("width", for: game)) as? Int ?? 0)
        let height = CGFloat(defaults.object(forKey: LauncherModel.optionKey("height", for: game)) as? Int ?? 0)
        guard width > 1, height > 1 else {
            return bounds
        }

        let scale = min(bounds.width / width, bounds.height / height)
        let shown = CGSize(width: width * scale, height: height * scale)
        return CGRect(x: (bounds.width - shown.width) / 2,
                      y: (bounds.height - shown.height) / 2,
                      width: shown.width,
                      height: shown.height)
    }

    private func scaledSize(for control: TouchControl, in bounds: CGSize, profile: LayoutProfile) -> CGSize {
        return ControlLayout.displaySize(for: control, in: bounds, profile: profile, game: game)
    }

    private func place(_ view: UIView, at control: TouchControl, profile: LayoutProfile, size: CGSize) {
        let point = ControlLayout.centerPoint(for: control, profile: profile, game: game, in: bounds.size)
        let halfWidth = size.width / 2
        let halfHeight = size.height / 2
        // The whole screen, safe area included: pulling the controls inside the
        // insets squeezed the side columns into each other on a notched phone.
        let x: CGFloat
        let y: CGFloat
        if control == .tray {
            x = point.x
            y = point.y
        } else {
            x = min(max(point.x, halfWidth), bounds.width - halfWidth)
            y = min(max(point.y, halfHeight), bounds.height - halfHeight)
        }
        view.frame = CGRect(x: x - halfWidth, y: y - halfHeight, width: size.width, height: size.height)
    }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        // Empty parts of the overlay must not eat touches intended for SDL.
        for subview in subviews where !subview.isHidden
            && subview.alpha > 0.01
            && subview.isUserInteractionEnabled {
            if subview.frame.contains(point) {
                return true
            }
        }
        return false
    }

    @objc private func primaryAction() {
        // USE SKILL is a mode the game's own cycle does not leave, so this puts
        // it back into movement, or into combat targeting during a fight.
        if currentScreen == .game && fallout_ios_cursor_mode() == 3 {
            fallout_ios_press_action(fallout_ios_action_available(5) != 0 ? 12 : 13)
        } else {
            fallout_ios_right_click()
        }
        refreshControls()
        selectionFeedback()
    }

    @objc private func goBack() {
        if currentScreen == .worldmap {
            // The map's own TOWN/WORLD button is the way between its views,
            // and BACK has nothing of its own to do here.
            fallout_ios_map_view()
        } else {
            fallout_ios_back()
        }
        refreshControls()
        impactFeedback()
    }

    /// One row of the called shot panel: the slot the game would otherwise take
    /// from its own line, a tap away.
    @objc private func aimSlotPressed(_ sender: OverlayPlateButton) {
        guard sender.tag >= 0, sender.tag < GameControlsOverlay.aimSlotNames.count else {
            return
        }

        aimChosen = true
        fallout_ios_aim_press(Int32(sender.tag))
        refreshControls()
        selectionFeedback()
    }

    @objc private func sideActionPressed(_ sender: LabeledControlButton) {
        // The reload mode is the reload button's own job, so the mode button
        // steps past it: shoot, aimed shot, shoot again, with reload left to
        // the button that reloads.
        if sender === fireModeButton {
            fallout_ios_fire_mode_next()
        } else {
            fallout_ios_press_action(Int32(sender.tag))
        }
        if sender.tag == 6 {
            skipPressedAt = Date()
        }
        if sender === loadButton || sender === savesButton {
            setTray(open: false)
        }
        refreshControls()
        selectionFeedback()
    }

    /// The chevron beside QUICK SAVE slides LOAD and SAVE out of the tray and
    /// back; QUICK SAVE stays put as its neighbour.
    @objc private func trayPressed() {
        setTray(open: !trayOpen)
        selectionFeedback()
    }

    private func setTray(open: Bool) {
        let wasOpen = trayOpen
        trayOpen = open
        trayButton.set(symbol: traySymbol,
                       title: "",
                       accessibilityLabel: open ? "Close the save tray" : "Open the save tray")

        let views: [UIView] = [loadButton, savesButton]
        for view in views {
            view.layer.removeAllAnimations()
            view.alpha = 1
            view.transform = .identity
            view.isHidden = !open
        }

        guard open, !wasOpen, !UIAccessibility.isReduceMotionEnabled else {
            return
        }

        for view in views {
            view.alpha = 0
            view.transform = CGAffineTransform(translationX: -12, y: 0)
                .scaledBy(x: 0.9, y: 0.9)
        }
        UIView.animate(withDuration: 0.20,
                       delay: 0,
                       options: [.beginFromCurrentState, .curveEaseOut]) {
            for view in views {
                view.alpha = 1
                view.transform = .identity
            }
        }
    }

    @objc private func quickSavePressed() {
        let result = fallout_ios_quick_save()

        if result == -2 {
            // The engine cannot report a result: ask it the old way and claim
            // nothing.
            fallout_ios_press_action(19)
            selectionFeedback()
            return
        }

        // The count moved with this press, so the refresh must not show it twice.
        quickSaveSerial = fallout_ios_quick_save_serial()
        showQuickSaveResult(saved: result == 1)
    }

    // A tick means the game was written and a cross that it was not, whichever
    // asked: a finger or the launcher's own clock.
    private func showQuickSaveResult(saved: Bool) {
        quickSaveButton.set(symbol: saved ? "checkmark" : "xmark",
                            title: TouchControl.quickSave.label,
                            accessibilityLabel: L.t(saved ? "Saved" : "Save failed"))
        if saved {
            hideSaveNotice()
        } else {
            showSaveNotice(L.t("Save failed") + "\n" + L.t("Clear one in SAVES."))
        }
        if saveHaptics {
            LauncherHaptics.notification(saved ? .success : .error)
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.4) { [weak self] in
            self?.quickSaveButton.set(symbol: "bolt.fill", title: TouchControl.quickSave.label,
                                      accessibilityLabel: L.t("Quick save"))
        }
    }

    private func showSaveNotice(_ text: String) {
        quickSaveNoticeLabel.text = text
        quickSaveNotice.isHidden = false
        quickSaveNoticeUntil = Date().addingTimeInterval(6)
        setNeedsLayout()
    }

    private func hideSaveNotice() {
        quickSaveNotice.isHidden = true
        quickSaveNoticeUntil = nil
    }

    private var saveHaptics: Bool {
        let key = LauncherModel.optionKey("saveHaptics", for: game)
        return UserDefaults.standard.object(forKey: key) as? Bool ?? true
    }

    private var buttonHaptics: Bool {
        let key = LauncherModel.optionKey("buttonHaptics", for: game)
        return UserDefaults.standard.object(forKey: key) as? Bool ?? true
    }

    private func selectionFeedback() {
        if buttonHaptics {
            LauncherHaptics.selection()
        }
    }

    private func impactFeedback() {
        if buttonHaptics {
            LauncherHaptics.impact()
        }
    }

    private func successFeedback() {
        if buttonHaptics {
            LauncherHaptics.notification(.success)
        }
    }

    private var traySymbol: String {
        let onLeft = ControlLayout.traySide(profile: ControlLayout.profileForCurrentResolution(), game: game) == .left
        if trayOpen {
            return onLeft ? "chevron.right" : "chevron.left"
        }
        return onLeft ? "chevron.left" : "chevron.right"
    }

    private func showAutoSaveNotice() {
        showSaveNotice(L.t("Auto save found no free slot.") + "\n" + L.t("Clear one in SAVES."))
    }

    @objc private func lookPressed() {
        fallout_ios_press_action(16)
        // The game keeps this mode to itself, so the button carries it; the
        // engine is told as well, since in look mode a touch clicks an item
        // instead of dragging it, and that click shows its description.
        inspectOn.toggle()
        fallout_ios_press_action(inspectOn ? 17 : 18)
        lookButton.showsSelection = inspectOn
        selectionFeedback()
    }

    @objc private func helpPressed() {
        setHelp(visible: helpCard.isHidden)
        selectionFeedback()
    }

    @objc private func keyboardWillShow(_ notification: Notification) {
        keyboardIsUp = true

        let frame = (notification.userInfo?[UIResponder.keyboardFrameEndUserInfoKey] as? NSValue)?.cgRectValue
        let height = frame?.height ?? 0

        if keyboardTap == nil, let window = self.window ?? GameControlsOverlay.sdlWindow() {
            let tap = UITapGestureRecognizer(target: self, action: #selector(keyboardDismissRequested))
            tap.cancelsTouchesInView = false
            window.addGestureRecognizer(tap)
            keyboardTap = tap

            let swipe = UISwipeGestureRecognizer(target: self, action: #selector(keyboardDismissRequested))
            swipe.direction = .down
            swipe.cancelsTouchesInView = false
            window.addGestureRecognizer(swipe)
            keyboardSwipe = swipe
        }

        if currentScreen == .dialogue {
            pushGameUp(by: height)
        }
    }

    @objc private func keyboardWillHide(_ notification: Notification) {
        keyboardIsUp = false

        if let tap = keyboardTap {
            tap.view?.removeGestureRecognizer(tap)
            keyboardTap = nil
        }
        if let swipe = keyboardSwipe {
            swipe.view?.removeGestureRecognizer(swipe)
            keyboardSwipe = nil
        }

        pushGameUp(by: 0)
    }

    @objc private func keyboardDismissRequested() {
        fallout_ios_hide_keyboard()
    }

    private func pushGameUp(by keyboardHeight: CGFloat) {
        let surface = gameSurface()
        let keyboardTop = bounds.height - keyboardHeight
        let needed = keyboardHeight > 0 ? max(0, surface.maxY - keyboardTop + 12) : 0
        let shift = needed
        guard abs(shift - pushedUp) > 0.5 else {
            return
        }

        pushedUp = shift
        fallout_ios_present_shift(Double(shift))
        refreshControls()
        setNeedsLayout()
    }

    @objc private func dismissHelp() {
        setHelp(visible: false)
    }

    private func setHelp(visible: Bool) {
        helpCard.isHidden = !visible
        helpBackdrop.isHidden = !visible
        if visible {
            setNeedsLayout()
        }
    }

    /// Also refreshed when a finger lands: the player is about to act, so what
    /// is on offer is looked up then rather than from a clock.
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        refreshControls()
        super.touchesBegan(touches, with: event)
    }

    /// Pushes the player's opacity into the controls they place. The plates laid
    /// over the game's own buttons stay solid, so they keep hiding what the game
    /// draws underneath them at any setting.
    private func applyControlOpacity(_ value: CGFloat) {
        joystick.controlOpacity = value
        actionButton.controlOpacity = value
        backButton.controlOpacity = value
        pipButton.controlOpacity = value
        skipButton.controlOpacity = value
        skillButton.controlOpacity = value
        swapButton.controlOpacity = value
        endButton.controlOpacity = value
        reloadButton.controlOpacity = value
        fireModeButton.controlOpacity = value
        savesButton.controlOpacity = value
        loadButton.controlOpacity = value
        quickSaveButton.controlOpacity = value
        trayButton.controlOpacity = value
        lookButton.controlOpacity = value
        amountAllButton.controlOpacity = value
        amountDoneButton.controlOpacity = value
        amountPlusButton.controlOpacity = value
        amountMinusButton.controlOpacity = value
        for button in sideButtons {
            button.controlOpacity = value
        }
    }

    private func refreshControls() {
        // No view hierarchy work here beyond what the overlay already owns: this
        // runs on the engine's own loop, and attaching is the static refresh's
        // job, which only runs from that loop.
        applyControlOpacity(ControlLayout.controlsOpacity())

        // The save notice's deadline is checked here rather than from a timer of
        // its own, so no code of the launcher's runs while the engine works.
        if let until = quickSaveNoticeUntil, Date() >= until {
            quickSaveNoticeUntil = nil
            quickSaveNotice.isHidden = true
        }

        var controls: [UIView] = [joystick, actionButton, backButton, pipButton, skipButton, skillButton, swapButton, endButton, reloadButton, fireModeButton, savesButton, loadButton, quickSaveButton, trayButton, saveAssembly, saveDivider, amountAssembly, amountDivider, stepAssembly, stepDivider, amountAllButton, amountDoneButton, amountPlusButton, amountMinusButton]
        controls.append(contentsOf: sideButtons as [UIView])

        if keyboardIsUp {
            for control in controls {
                control.isHidden = true
            }
            for button in aimButtons {
                button.isHidden = true
            }
            worldMapHint.isHidden = true
            helpCard.isHidden = true
            helpBackdrop.isHidden = true
            CATransaction.flush()
            return
        }

        let movie = fallout_ios_movie_state()
        skipMovieButton.isHidden = movie == 0
        skipMovieButton.requiresHold = movie != 1
        skipMovieButton.holdSeconds = 2
        movieShield.isHidden = movie == 0
        if movie != 0 {
            movieWasPlaying = true
            for control in controls {
                control.isHidden = true
            }
            lookButton.isHidden = true
            helpButton.isHidden = true
            barterButton.isHidden = true
            tellAboutButton.isHidden = true
            offerButton.isHidden = true
            talkButton.isHidden = true
            for button in aimButtons {
                button.isHidden = true
            }
            worldMapHint.isHidden = true
            helpCard.isHidden = true
            helpBackdrop.isHidden = true
            quickSaveNotice.isHidden = true
            if isHidden {
                isHidden = false
            }
            // The engine usually blocks on the loading screen after a movie, and
            // UIKit would only commit these hides once it gets the run loop
            // back, long after that screen is drawn; flushing sends them now.
            CATransaction.flush()
            return
        }

        if movieWasPlaying {
            movieWasPlaying = false
            // The loading screen after a movie does not hand the run loop back
            // for a while, so flush the hides that just went through.
            CATransaction.flush()
        }

        for control in controls {
            control.isHidden = false
        }

        // LOAD and SAVE only exist while the tray beside QUICK SAVE is open.
        loadButton.isHidden = !trayOpen
        savesButton.isHidden = !trayOpen

        var screen = ScreenMode(rawValue: Int(fallout_ios_screen())) ?? .game
        if aimChosen {
            // The panel closes on the engine's next frame, behind the attack the
            // press started: the game's controls come back now, so the player is
            // not left without them while the attack plays out.
            if screen == .calledShot {
                screen = .game
            } else {
                aimChosen = false
            }
        }

        if screen != currentScreen {
            currentScreen = screen
            setTray(open: false)
            if screen == .worldmap {
                // The map opens with the pointer wherever the world left it,
                // usually a corner: it starts in the middle of the map instead.
                fallout_ios_center_cursor()
            }
            if inspectOn {
                inspectOn = false
                fallout_ios_press_action(18)
            }
            lookButton.showsSelection = false
            updateHelpText(for: screen)
            setNeedsLayout()
        }

        refreshAimButtons()
        worldMapHint.isHidden = currentScreen != .worldmap

        if screen == .death || screen == .menu {
            for control in controls {
                control.isHidden = true
            }
            lookButton.isHidden = true
            helpButton.isHidden = true
            barterButton.isHidden = true
            tellAboutButton.isHidden = true
            offerButton.isHidden = true
            talkButton.isHidden = true
            for button in aimButtons {
                button.isHidden = true
            }
            helpCard.isHidden = true
            helpBackdrop.isHidden = true
            CATransaction.flush()
            return
        }

        let itemScreen = screen.listsItems
        lookButton.isHidden = !itemScreen
        helpButton.isHidden = !itemScreen
        amountAllButton.isHidden = true
        amountDoneButton.isHidden = true
        amountPlusButton.isHidden = true
        amountMinusButton.isHidden = true
        amountAssembly.isHidden = true
        amountDivider.isHidden = true
        stepAssembly.isHidden = true
        stepDivider.isHidden = true
        if !itemScreen {
            helpCard.isHidden = true
            helpBackdrop.isHidden = true
        }

        let dialogueBarter = screen == .dialogue && fallout_ios_action_available(20) != 0
        barterButton.isHidden = !dialogueBarter
        tellAboutButton.isHidden = !(screen == .dialogue && fallout_ios_action_available(22) != 0)
        let barterScreen = screen == .barter
        offerButton.isHidden = !(barterScreen && fallout_ios_action_available(23) != 0)
        talkButton.isHidden = !(barterScreen && fallout_ios_action_available(24) != 0)

        if screen.isMenu {
            if menuRectScreen != screen {
                menuRectScreen = screen
                menuRectCache = nil
            }

            if menuRectCache == nil {
                menuRectCache = engineMenuRect()
                if menuRectCache != nil {
                    setNeedsLayout()
                }
            }

            if screen == .dialogue {
                setNeedsLayout()
            }

            if !ControlLayout.touchControls() {
                helpButton.isHidden = true
                helpCard.isHidden = true
                helpBackdrop.isHidden = true
                isHidden = true
                return
            }

            // A menu carries the game's own buttons, so only the way out is
            // kept; item screens also keep INSPECT and its help.
            for control in controls where control !== backButton {
                control.isHidden = true
            }
            lookButton.isHidden = !itemScreen
            helpButton.isHidden = !itemScreen

            // The "MOVE ITEMS" window is the only menu whose quantity is set
            // from outside: its own loop takes the four presses.
            let pickAmount = screen == .pickAmount && fallout_ios_action_available(28) != 0
            amountAssembly.isHidden = !pickAmount
            stepAssembly.isHidden = !pickAmount
            amountDivider.isHidden = !pickAmount
            stepDivider.isHidden = !pickAmount
            amountAllButton.isHidden = !pickAmount
            amountDoneButton.isHidden = !pickAmount
            amountPlusButton.isHidden = !pickAmount
            amountMinusButton.isHidden = !pickAmount

            if fallout_ios_action_available(21) == 0 {
                backButton.isHidden = true
            }

            if isHidden {
                isHidden = false
            }
            return
        }

        // With the touch controls off the overlay leaves the screen, so the game
        // gets every touch.
        let shown = ControlLayout.touchControls() && fallout_ios_in_game() != 0
        if isHidden == shown {
            isHidden = !shown
        }

        if shown {
            showTutorialIfNeeded()
        }

        let inCombat = fallout_ios_action_available(25) != 0
        if inCombat && !wasInCombat && ControlLayout.autoTarget() && fallout_ios_cursor_mode() != 2 {
            fallout_ios_press_action(12)
            keepTargeting = true
        } else if !inCombat && wasInCombat {
            fallout_ios_press_action(13)
            keepTargeting = false
        }
        wasInCombat = inCombat

        let mode = fallout_ios_cursor_mode()
        if mode != lastCursorMode {
            let requests = fallout_ios_cursor_mode_requests()
            let requested = requests != lastModeRequests
            lastModeRequests = requests
            if requested {
                keepTargeting = mode == 2
                lastCursorMode = mode
            } else if inCombat && keepTargeting && mode == 0 {
                fallout_ios_press_action(12)
                lastCursorMode = mode
            } else {
                if inCombat && mode == 2 {
                    keepTargeting = true
                }
                lastCursorMode = mode
            }
        }

        let savedSerial = fallout_ios_quick_save_serial()
        if quickSaveSerial < 0 {
            quickSaveSerial = savedSerial
        } else if savedSerial > quickSaveSerial {
            quickSaveSerial = savedSerial
            showQuickSaveResult(saved: true)
        }

        let symbol: String
        let title: String
        let accessibilityTitle: String
        switch mode {
        case 0:
            symbol = "arrow.up.and.down.and.arrow.left.and.right"
            title = "MOVE"
            accessibilityTitle = "Move cursor"
        case 2:
            symbol = "scope"
            title = "TARGET"
            accessibilityTitle = "Target"
        case 3:
            symbol = "hand.point.up.left.fill"
            title = "USE SKILL"
            accessibilityTitle = "Use skill"
        default:
            symbol = "hand.tap"
            title = "ACTION"
            accessibilityTitle = "Action"
        }

        if cursorModeIcon != symbol || cursorModeTitle != title {
            cursorModeIcon = symbol
            cursorModeTitle = title
            actionButton.set(symbol: symbol, title: L.t(title))
        }
        actionButton.accessibilityLabel = accessibilityTitle

        for button in sideButtons {
            button.isEnabled = fallout_ios_action_available(Int32(button.tag)) != 0
        }
        pipButton.isEnabled = fallout_ios_action_available(3) != 0
        skillButton.isEnabled = fallout_ios_action_available(4) != 0
        swapButton.isEnabled = fallout_ios_action_available(7) != 0
        endButton.isEnabled = fallout_ios_action_available(5) != 0

        let startsCombat = !inCombat
        skipButton.tag = startsCombat ? 27 : 6
        var skipReady = true
        if let pressed = skipPressedAt {
            if Date().timeIntervalSince(pressed) < 0.45 {
                skipReady = false
            } else {
                skipPressedAt = nil
            }
        }
        skipButton.isEnabled = skipReady && fallout_ios_action_available(startsCombat ? 27 : 6) != 0
        if startsCombat != startCombatShown {
            startCombatShown = startsCombat
            skipButton.set(symbol: startsCombat ? "burst" : "forward.end",
                           title: startsCombat ? "START\nCOMBAT" : "SKIP\nTURN",
                           accessibilityLabel: startsCombat ? "Start combat" : "Skip turn")
        }

        // Reload shows for anything that takes ammunition and dims when it would
        // do nothing; attack mode is always there and dims without a weapon.
        let carriesFirearm = fallout_ios_action_available(26) != 0
        let canReload = fallout_ios_action_available(8) != 0
        let canChangeMode = fallout_ios_action_available(9) != 0
        reloadButton.isHidden = !carriesFirearm
        reloadButton.isEnabled = canReload
        fireModeButton.isEnabled = canChangeMode

        if canChangeMode {
            let mode = fallout_ios_fire_mode()
            if mode != fireModeValue {
                fireModeValue = mode
                updateFireModeButton(mode)
            }
        }
    }

    /// Takes the movie controls off the screen at once, including the pending
    /// layer commit: the engine blocks its own thread as soon as a movie ends.
    private func hideMovieControls() {
        skipMovieButton.isHidden = true
        movieShield.isHidden = true
        CATransaction.flush()
    }

    /// The attack mode the game reports: primary, primary aiming, secondary
    /// (burst) and secondary aiming. The pictogram carries the mode and the
    /// label says what the button is, since it applies to melee too.
    private func updateFireModeButton(_ mode: Int32) {
        // Aimed steps of the attack mode are the game's VATS - an extra action
        // point and a shown chance to hit - so the label says so.
        let aimed = mode == 2 || mode == 4
        let title = aimed ? "VATS\nMODE" : TouchControl.fireMode.label
        switch mode {
        case 1:
            fireModeButton.set(image: Self.fireModeImage(mode), title: title,
                               accessibilityLabel: "Attack mode: single")
        case 2:
            fireModeButton.set(image: Self.fireModeImage(mode), title: title,
                               accessibilityLabel: "Attack mode: aimed")
        case 3:
            fireModeButton.set(image: Self.fireModeImage(mode), title: title,
                               accessibilityLabel: "Attack mode: burst")
        case 4:
            fireModeButton.set(image: Self.fireModeImage(mode), title: title,
                               accessibilityLabel: "Attack mode: aimed secondary")
        default:
            // No readable mode: a hollow bullet and the same label.
            fireModeButton.set(symbol: "circle", title: title,
                               accessibilityLabel: "Attack mode")
        }
    }

    /// A 42x20 pictogram: one dot for the primary attack, two for the
    /// secondary (burst), a crosshair when the mode is aimed. Centred, so all
    /// four modes line up in the button.
    static func fireModeImage(_ mode: Int32) -> UIImage {
        let size = CGSize(width: 42, height: 20)
        let color = ControlTheme.control

        return UIGraphicsImageRenderer(size: size).image { context in
            let cg = context.cgContext
            cg.setFillColor(color.cgColor)
            cg.setStrokeColor(color.cgColor)

            let aimed = mode == 2 || mode == 4
            let dotCount = (mode == 3 || mode == 4) ? 2 : 1
            let dotRadius: CGFloat = 2.6
            let dotSpacing: CGFloat = 8
            let crosshairRadius: CGFloat = 6
            let gap: CGFloat = 3

            let dotsWidth = dotRadius * 2 + CGFloat(dotCount - 1) * dotSpacing
            let totalWidth = dotsWidth + (aimed ? gap + crosshairRadius * 2 : 0)
            let startX = (size.width - totalWidth) / 2
            let centerY = size.height / 2

            for index in 0..<dotCount {
                let x = startX + dotRadius + CGFloat(index) * dotSpacing
                cg.fillEllipse(in: CGRect(
                    x: x - dotRadius,
                    y: centerY - dotRadius,
                    width: dotRadius * 2,
                    height: dotRadius * 2
                ))
            }

            guard aimed else {
                return
            }

            let centerX = startX + dotsWidth + gap + crosshairRadius
            cg.setLineWidth(1.2)
            cg.strokeEllipse(in: CGRect(
                x: centerX - crosshairRadius,
                y: centerY - crosshairRadius,
                width: crosshairRadius * 2,
                height: crosshairRadius * 2
            ))

            let tick: CGFloat = 2.2
            cg.move(to: CGPoint(x: centerX, y: centerY - crosshairRadius - tick))
            cg.addLine(to: CGPoint(x: centerX, y: centerY - crosshairRadius + 1.2))
            cg.move(to: CGPoint(x: centerX, y: centerY + crosshairRadius - 1.2))
            cg.addLine(to: CGPoint(x: centerX, y: centerY + crosshairRadius + tick))
            cg.move(to: CGPoint(x: centerX - crosshairRadius - tick, y: centerY))
            cg.addLine(to: CGPoint(x: centerX - crosshairRadius + 1.2, y: centerY))
            cg.move(to: CGPoint(x: centerX + crosshairRadius - 1.2, y: centerY))
            cg.addLine(to: CGPoint(x: centerX + crosshairRadius + tick, y: centerY))
            cg.strokePath()
        }
    }
}

/// A plate the overlay lays over one of the game's own buttons: the chance the
/// called shot panel prints for a body part, or the number the dialogue takes for
/// a reply. It has to hide what it lands on, so it is solid whatever the
/// controls' opacity is.
private final class OverlayPlateButton: UIControl {
    private let plate = VaultPanelView()
    private let pressWash = UIView()
    private let titleLabel = UILabel()

    var title: String = "" {
        didSet {
            guard title != oldValue else {
                return
            }

            titleLabel.text = title
        }
    }

    /// A row the game offers nothing for: the plate stays as solid as the rest
    /// and only its number fades, so it still hides what it covers.
    var isOff: Bool = false {
        didSet {
            titleLabel.textColor = isOff
                ? ControlTheme.content.withAlphaComponent(0.45)
                : ControlTheme.control
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = .clear

        plate.fill = ControlTheme.solidPanel
        plate.edge = ControlTheme.border
        plate.lineWidth = 1.25
        plate.innerEdge = ControlTheme.innerEdge
        plate.innerInset = 2
        plate.shadowOpacity = 0.25
        plate.corner = 10
        insertSubview(plate, at: 0)

        pressWash.backgroundColor = ControlTheme.pressed
        pressWash.isUserInteractionEnabled = false
        pressWash.isHidden = true
        insertSubview(pressWash, aboveSubview: plate)

        titleLabel.font = VaultUI.label(15, weight: .bold)
        titleLabel.textAlignment = .center
        titleLabel.adjustsFontSizeToFitWidth = true
        titleLabel.minimumScaleFactor = 0.6
        titleLabel.textColor = ControlTheme.control
        titleLabel.isUserInteractionEnabled = false
        addSubview(titleLabel)

        isAccessibilityElement = true
        accessibilityTraits = .button
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override var isHighlighted: Bool {
        didSet {
            plate.fill = isHighlighted ? ControlTheme.pressed : ControlTheme.solidPanel
            plate.edge = isHighlighted ? ControlTheme.pressedEdge : ControlTheme.border
            pressWash.isHidden = !isHighlighted
        }
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        let radius = max(6, min(min(16, bounds.height * 0.24), bounds.width * 0.26))
        plate.frame = bounds
        plate.corner = radius

        pressWash.frame = bounds
        pressWash.layer.cornerRadius = radius

        let fontSize = max(11, min(20, min(bounds.height * 0.52, bounds.width * 0.38)))
        titleLabel.font = VaultUI.label(fontSize, weight: .bold)
        titleLabel.frame = bounds.insetBy(dx: 1, dy: 1)
    }
}

private final class LabeledControlButton: UIControl {
    /// A stacked control carries its glyph above its label. The horizontal one,
    /// used by QUICK SAVE, puts the glyph beside the label instead.
    enum Layout {
        case stacked
        case horizontal
    }

    private let plate = VaultPanelView()
    private let pressWash = UIView()
    private let selectionView = UIView()
    private let holdFill = UIView()
    private let iconView = UIImageView()
    private let label = UILabel()

    /// A control that has to hide what is under it, such as the skill panel's
    /// CANCEL, paints its panel solid instead of translucent.
    var solidBackground = false {
        didSet {
            plate.fill = normalBackground
        }
    }

    /// Set for an action that must not happen on a stray tap: fills while held
    /// and fires only once the hold is long enough.
    var onHold: (() -> Void)?
    var holdSeconds: TimeInterval = 2

    private var holdStarted: Date?
    private var holdTimer: Timer?

    private var normalBackground: UIColor {
        return solidBackground ? ControlTheme.solidPanel : ControlTheme.panel.withAlphaComponent(backgroundOpacity)
    }

    /// One half of a joined assembly draws no plate of its own: the assembly
    /// behind it supplies the outline and the fill.
    var drawsOwnPlate = true {
        didSet {
            plate.isHidden = !drawsOwnPlate
        }
    }

    var backgroundOpacity: CGFloat = 0.80 {
        didSet {
            plate.fill = normalBackground
        }
    }
    /// The layout its glyph and label take. The wide plates over the game's own
    /// CANCEL put the glyph beside the word; a square control stacks them.
    var layout: Layout {
        didSet {
            guard layout != oldValue else {
                return
            }

            label.textAlignment = layout == .horizontal ? .left : .center
            setNeedsLayout()
        }
    }
    private let iconPointSize: CGFloat
    private let accent: Bool
    private let labelLines: Int

    init(title: String, symbol: String, iconPointSize: CGFloat, accent: Bool = false, labelLines: Int = 1, layout: Layout = .stacked) {
        self.iconPointSize = iconPointSize
        self.accent = accent
        self.labelLines = max(1, labelLines)
        self.layout = layout
        super.init(frame: .zero)

        backgroundColor = .clear
        plate.fill = normalBackground
        plate.edge = ControlTheme.border
        plate.lineWidth = 1.25
        plate.innerEdge = ControlTheme.innerEdge
        plate.innerInset = 2
        plate.shadowOpacity = 0.25
        plate.corner = 10
        insertSubview(plate, at: 0)
        tintColor = ControlTheme.control

        // A wash for a control that is switched on rather than pressed; the
        // plate and its outline stay neutral.
        selectionView.backgroundColor = ControlTheme.wash
        selectionView.isUserInteractionEnabled = false
        selectionView.isHidden = true
        addSubview(selectionView)

        // The sweep of a held control, under the wash and under the label.
        holdFill.backgroundColor = ControlTheme.wash
        holdFill.isUserInteractionEnabled = false
        holdFill.isHidden = true
        insertSubview(holdFill, at: 1)

        iconView.contentMode = .scaleAspectFit
        iconView.isUserInteractionEnabled = false
        addSubview(iconView)

        pressWash.backgroundColor = ControlTheme.pressed
        pressWash.isUserInteractionEnabled = false
        pressWash.isHidden = true
        insertSubview(pressWash, aboveSubview: plate)

        label.font = VaultUI.label(11, weight: .bold)
        label.textAlignment = layout == .horizontal ? .left : .center
        label.numberOfLines = self.labelLines
        label.adjustsFontSizeToFitWidth = true
        label.minimumScaleFactor = 0.7
        label.textColor = ControlTheme.control
        label.isUserInteractionEnabled = false
        addSubview(label)

        isAccessibilityElement = true
        accessibilityTraits = .button
        set(symbol: symbol, title: title)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func set(symbol: String, title: String, accessibilityLabel: String? = nil) {
        setGlyph(symbol)
        label.text = L.t(title)
        self.accessibilityLabel = accessibilityLabel ?? title
        setNeedsLayout()
    }

    func set(image: UIImage, title: String, accessibilityLabel: String? = nil) {
        symbolName = nil
        iconView.image = image.withRenderingMode(.alwaysOriginal)
        label.text = L.t(title)
        self.accessibilityLabel = accessibilityLabel ?? title
        setNeedsLayout()
    }

    private var symbolName: String?
    private var symbolPoint: CGFloat = 0

    var glyphName: String? {
        return symbolName
    }

    private func setGlyph(_ name: String) {
        symbolName = name
        symbolPoint = 0
        applyGlyph(iconPointSize)
    }

    private func applyGlyph(_ point: CGFloat) {
        guard let name = symbolName else {
            return
        }
        if iconView.image != nil && abs(point - symbolPoint) < 0.5 {
            return
        }
        symbolPoint = point
        iconView.image = UIImage(
            systemName: name,
            withConfiguration: UIImage.SymbolConfiguration(pointSize: point, weight: .semibold)
        )
    }

    /// Dimmed, but never below the player's opacity: once the slider goes under
    /// the dimming the two move together.
    private static let disabledOpacity: CGFloat = 0.35
    private var baseOpacity: CGFloat = 1

    var showsSelection: Bool = false {
        didSet {
            selectionView.isHidden = !showsSelection
        }
    }

    var controlOpacity: CGFloat {
        get {
            return baseOpacity
        }
        set {
            baseOpacity = min(max(newValue, 0.1), 1)
            updateAlpha()
        }
    }

    override var isEnabled: Bool {
        didSet {
            updateAlpha()
        }
    }

    private func updateAlpha() {
        alpha = isEnabled ? baseOpacity : min(Self.disabledOpacity, baseOpacity)
    }

    override var isHighlighted: Bool {
        didSet {
            plate.fill = isHighlighted ? ControlTheme.pressed : normalBackground
            plate.edge = isHighlighted ? ControlTheme.pressedEdge : ControlTheme.border
            tintColor = ControlTheme.control
            label.textColor = ControlTheme.control
            if !drawsOwnPlate {
                pressWash.isHidden = !isHighlighted
            }
        }
    }

    // The held fill is a Core Animation interpolation, not a timer redrawing
    // it: the engine keeps the main run loop to itself.
    private var holdFraction: CGFloat {
        guard let holdStarted = holdStarted else {
            return 0
        }
        return min(1, max(0, CGFloat(Date().timeIntervalSince(holdStarted) / holdSeconds)))
    }

    override func beginTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        if onHold == nil {
            return true
        }

        holdTimer?.invalidate()
        holdStarted = Date()
        holdFill.isHidden = false
        holdFill.layer.removeAllAnimations()
        holdFill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
        UIView.animate(withDuration: holdSeconds,
                       delay: 0,
                       options: [.curveLinear, .beginFromCurrentState]) {
            self.holdFill.frame = CGRect(x: 0, y: 0, width: self.bounds.width, height: self.bounds.height)
        }
        CATransaction.flush()

        let timer = Timer(timeInterval: holdSeconds, repeats: false) { [weak self] _ in
            self?.fireHold()
        }
        holdTimer = timer
        RunLoop.main.add(timer, forMode: .common)

        return true
    }

    override func endTracking(_ touch: UITouch?, with event: UIEvent?) {
        if holdFraction >= 1 {
            fireHold()
        } else {
            cancelHold()
        }
    }

    override func cancelTracking(with event: UIEvent?) {
        cancelHold()
    }

    private func fireHold() {
        guard let onHold = onHold else {
            return
        }

        cancelHold()

        // A touch that began before the overlay went away must not reach the
        // engine from here.
        if window == nil {
            return
        }

        onHold()
    }

    private func cancelHold() {
        holdTimer?.invalidate()
        holdTimer = nil
        holdStarted = nil
        holdFill.layer.removeAllAnimations()
        holdFill.isHidden = true
        holdFill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        let radius = max(6, min(min(18, bounds.height * 0.20), bounds.width * 0.28))
        plate.frame = bounds
        plate.corner = radius

        pressWash.frame = bounds
        pressWash.layer.cornerRadius = radius

        selectionView.frame = bounds
        selectionView.layer.cornerRadius = radius

        holdFill.layer.cornerRadius = radius
        if holdStarted == nil {
            holdFill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
        }

        let hasLabel = !(label.text?.isEmpty ?? true)
        label.isHidden = !hasLabel

        switch layout {
        case .stacked:
            // A two-line label gets a smaller font and two line heights so it
            // shares the button with the pictogram.
            let fontSize = labelLines > 1
                ? max(9, min(15, min(bounds.width * 0.30, bounds.height * 0.235)))
                : max(10, min(16, min(bounds.width * 0.26, bounds.height * 0.24)))
            label.font = VaultUI.label(fontSize, weight: .bold)

            let lineHeight = ceil(label.font.lineHeight)
            let labelHeight = hasLabel ? lineHeight * CGFloat(labelLines) + (labelLines > 1 ? 1 : 0) : 0

            iconView.frame = CGRect(
                x: 3,
                y: 2,
                width: bounds.width - 6,
                height: max(0, bounds.height - labelHeight - 4)
            )
            label.frame = CGRect(
                x: 1,
                y: bounds.height - labelHeight - 1,
                width: bounds.width - 2,
                height: labelHeight
            )
            let widthCap = hasLabel ? bounds.width * 0.60 : bounds.width * 0.95
            let heightCap = hasLabel ? bounds.height * 0.55 : bounds.height * 0.70
            applyGlyph(max(11, min(min(iconView.frame.height * 0.92, widthCap), heightCap)))
        case .horizontal:
            let fontSize = labelLines > 1
                ? max(10, min(18, bounds.height * 0.28))
                : max(10, min(24, bounds.height * 0.38))
            label.font = VaultUI.label(fontSize, weight: .bold)

            let iconSide = min(bounds.height * 0.52, bounds.width * 0.34)
            let space = max(4, bounds.height * 0.14)
            let textRoom = max(0, bounds.width - iconSide - space - 6)
            let textWidth = hasLabel
                ? min(textRoom, ceil(label.sizeThatFits(CGSize(width: textRoom, height: bounds.height)).width))
                : 0
            let groupWidth = hasLabel ? iconSide + space + textWidth : iconSide
            let originX = max(2, (bounds.width - groupWidth) / 2)

            iconView.frame = CGRect(x: originX,
                                    y: (bounds.height - iconSide) / 2,
                                    width: iconSide,
                                    height: iconSide)
            label.frame = CGRect(x: originX + iconSide + space,
                                 y: 0,
                                 width: textWidth,
                                 height: bounds.height)
            applyGlyph(max(11, min(iconSide * 0.92, bounds.height * 0.52)))
        }
    }
}

private final class CameraJoystickControl: UIControl {
    private let ring = CAShapeLayer()
    private let rim = CAShapeLayer()
    private let knob = UIView()
    private let shade = CAGradientLayer()
    private let crosshair = CAShapeLayer()

    var controlOpacity: CGFloat = 1 {
        didSet {
            alpha = min(max(controlOpacity, 0.1), 1)
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = .clear
        isMultipleTouchEnabled = false
        isExclusiveTouch = true

        ring.fillColor = VaultUI.controlFill.withAlphaComponent(0.72).cgColor
        ring.strokeColor = ControlTheme.border.cgColor
        ring.lineWidth = 1.6
        ring.shadowColor = UIColor.black.cgColor
        ring.shadowOpacity = 0.4
        ring.shadowRadius = 7
        ring.shadowOffset = CGSize(width: 0, height: 2)
        layer.addSublayer(ring)

        rim.fillColor = UIColor.clear.cgColor
        rim.strokeColor = ControlTheme.innerEdge.cgColor
        rim.lineWidth = 1
        layer.addSublayer(rim)

        crosshair.fillColor = UIColor.clear.cgColor
        crosshair.strokeColor = ControlTheme.content.withAlphaComponent(0.22).cgColor
        crosshair.lineWidth = 1
        crosshair.lineCap = .round
        layer.addSublayer(crosshair)

        knob.isUserInteractionEnabled = false
        knob.backgroundColor = VaultUI.controlKnob.withAlphaComponent(0.95)
        knob.layer.borderWidth = 1.6
        knob.layer.borderColor = ControlTheme.border.withAlphaComponent(0.9).cgColor
        knob.layer.shadowColor = UIColor.black.cgColor
        knob.layer.shadowOpacity = 0.25
        knob.layer.shadowRadius = 4
        knob.layer.shadowOffset = CGSize(width: 0, height: 2)
        addSubview(knob)

        shade.colors = [UIColor(white: 1, alpha: 0.12).cgColor,
                        UIColor(white: 0, alpha: 0.20).cgColor]
        shade.locations = [0, 1]
        shade.masksToBounds = true
        knob.layer.insertSublayer(shade, at: 0)

        accessibilityLabel = "Camera joystick"
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        ring.frame = bounds
        let ringInset: CGFloat = 1.5
        ring.path = UIBezierPath(ovalIn: bounds.insetBy(dx: ringInset, dy: ringInset)).cgPath
        ring.shadowPath = ring.path

        rim.frame = bounds
        rim.path = UIBezierPath(ovalIn: bounds.insetBy(dx: 3.5, dy: 3.5)).cgPath

        let knobSize = max(38, bounds.width * 0.36)
        knob.bounds = CGRect(x: 0, y: 0, width: knobSize, height: knobSize)
        knob.center = CGPoint(x: bounds.midX, y: bounds.midY)
        knob.layer.cornerRadius = knobSize / 2
        knob.layer.shadowPath = UIBezierPath(ovalIn: knob.bounds).cgPath

        shade.frame = knob.bounds
        shade.cornerRadius = knobSize / 2

        let path = UIBezierPath()
        path.move(to: CGPoint(x: bounds.midX, y: bounds.midY - bounds.height * 0.28))
        path.addLine(to: CGPoint(x: bounds.midX, y: bounds.midY - bounds.height * 0.16))
        path.move(to: CGPoint(x: bounds.midX, y: bounds.midY + bounds.height * 0.16))
        path.addLine(to: CGPoint(x: bounds.midX, y: bounds.midY + bounds.height * 0.28))
        path.move(to: CGPoint(x: bounds.midX - bounds.width * 0.28, y: bounds.midY))
        path.addLine(to: CGPoint(x: bounds.midX - bounds.width * 0.16, y: bounds.midY))
        path.move(to: CGPoint(x: bounds.midX + bounds.width * 0.16, y: bounds.midY))
        path.addLine(to: CGPoint(x: bounds.midX + bounds.width * 0.28, y: bounds.midY))
        crosshair.path = path.cgPath
    }

    override func beginTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        update(with: touch)
        return true
    }

    override func continueTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        update(with: touch)
        return true
    }

    override func endTracking(_ touch: UITouch?, with event: UIEvent?) {
        reset()
    }

    override func cancelTracking(with event: UIEvent?) {
        reset()
    }

    private func update(with touch: UITouch) {
        let point = touch.location(in: self)
        let center = CGPoint(x: bounds.midX, y: bounds.midY)
        let maxRadius = max(1, bounds.width / 2 - knob.bounds.width / 2 - 8)

        var dx = point.x - center.x
        var dy = point.y - center.y
        let distance = (dx * dx + dy * dy).squareRoot()
        if distance > maxRadius {
            dx = dx / distance * maxRadius
            dy = dy / distance * maxRadius
        }

        let target = CGPoint(x: center.x + dx, y: center.y + dy)
        UIView.animate(withDuration: 0.07,
                       delay: 0,
                       options: [.allowUserInteraction, .beginFromCurrentState, .curveEaseOut]) {
            self.knob.center = target
            self.knob.transform = CGAffineTransform(scaleX: 1.03, y: 1.03)
        }
        fallout_ios_camera_pan(Double(dx / maxRadius), Double(dy / maxRadius))
    }

    private func reset() {
        UIView.animate(withDuration: 0.12,
                       delay: 0,
                       options: [.allowUserInteraction, .beginFromCurrentState, .curveEaseOut]) {
            self.knob.center = CGPoint(x: self.bounds.midX, y: self.bounds.midY)
            self.knob.transform = .identity
        }
        fallout_ios_camera_stop()
    }
}

@_cdecl("fallout_ios_install_game_controls")
public func falloutIOSInstallGameControls() {
    if Thread.isMainThread {
        GameControlsOverlay.install()
    } else {
        DispatchQueue.main.async {
            GameControlsOverlay.install()
        }
    }
}

// MARK: - Launcher music

/// Music for the launcher, from the MP3s bundled with the app. Stopped when the
/// launcher hands over, so the game plays its own.
final class LauncherMusic {
    static let shared = LauncherMusic()

    private static let volume: Float = 0.32
    /// The track any game without a theme of its own falls back to.
    private static let sharedTrack = "intro music"
    /// Per-game themes, in the order they are looked for in the bundle. A name
    /// is only a file name: one the bundle does not carry is skipped.
    private static let themeNames: [FalloutGame: [String]] = [
        .fallout1: ["fallout1 music"],
        .fallout2: ["fallout2 music"],
    ]

    private var player: AVAudioPlayer?
    private var trackName: String?

    private init() {}

    private static let mutedKey = "launcher.musicMuted"

    /// Kept across launches, so muting the launcher track sticks.
    static var isMuted: Bool {
        get {
            return UserDefaults.standard.bool(forKey: mutedKey)
        }
        set {
            UserDefaults.standard.set(newValue, forKey: mutedKey)
            // The player is main-thread state (M16).
            LauncherMusic.onMain {
                LauncherMusic.shared.player?.volume = newValue ? 0 : LauncherMusic.volume
                if newValue {
                    LauncherMusic.shared.player?.pause()
                }
            }
        }
    }

    /// Runs player work on the main thread, in order, without blocking an
    /// engine thread that called in.
    private static func onMain(_ work: @escaping () -> Void) {
        if Thread.isMainThread {
            work()
        } else {
            DispatchQueue.main.async(execute: work)
        }
    }

    /// The track a game plays, or nil when the app carries no music: its own
    /// theme wins, the shared track covers both games otherwise.
    static func themeName(for game: FalloutGame) -> String? {
        let names = (themeNames[game] ?? []) + [sharedTrack]
        for name in names where !name.isEmpty {
            if Bundle.main.url(forResource: name, withExtension: "mp3") != nil {
                return name
            }
        }
        return nil
    }

    private func play(track: String) {
        guard let url = Bundle.main.url(forResource: track, withExtension: "mp3") else {
            return
        }

        do {
            let session = AVAudioSession.sharedInstance()
            try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
            try session.setActive(true)

            let next = try AVAudioPlayer(contentsOf: url)
            next.numberOfLoops = -1
            next.volume = LauncherMusic.volume
            // Preparing the buffers now keeps the first second from being late;
            // an MP3 starts at once, unlike the game's ACMs.
            next.prepareToPlay()

            // The old track stops only once the new one is ready, and is
            // kept if the new one refuses to play: no overlap, and no
            // silence after a failed switch (L10).
            let previous = player
            let previousTrack = trackName
            previous?.pause()
            guard next.play() else {
                if let previous = previous, previousTrack != nil {
                    previous.play()
                }
                return
            }
            previous?.stop()
            player = next
            trackName = track
        } catch {
            // The launcher still works without music.
        }
    }

    func playIfAvailable() {
        LauncherMusic.onMain { [weak self] in
            guard let self = self else {
                return
            }
            // Muted means silent and not playing, not playing at volume 0.
            guard !LauncherMusic.isMuted else {
                self.player?.pause()
                return
            }
            guard let track = LauncherMusic.themeName(for: ControlLayout.activeGame()) else {
                return
            }

            if let player = self.player, self.trackName == track {
                player.volume = LauncherMusic.volume
                if !player.isPlaying {
                    player.play()
                }
                return
            }

            self.play(track: track)
        }
    }

    func stop() {
        LauncherMusic.onMain { [weak self] in
            guard let self = self else {
                return
            }
            let hadPlayer = self.player != nil
            self.player?.stop()
            self.player = nil
            self.trackName = nil

            if hadPlayer {
                try? AVAudioSession.sharedInstance().setActive(false, options: [.notifyOthersOnDeactivation])
            }
        }
    }
}

// Offered to the engines through the host callbacks, for a main menu that would
// rather play the bundled track than decode its own music. Neither engine asks
// for it yet - both play their menu music themselves - so nothing calls these.
@_cdecl("fallout_ios_menu_music_start")
public func fallout_ios_menu_music_start() {
    LauncherMusic.shared.playIfAvailable()
}

@_cdecl("fallout_ios_menu_music_stop")
public func fallout_ios_menu_music_stop() {
    LauncherMusic.shared.stop()
}

// The engine calls this from its input loop a few times a second, between
// frames: how the controls know what the game can do without a timer of ours.
@_cdecl("fallout_ios_refresh_game_controls")
public func fallout_ios_refresh_game_controls() {
    GameControlsOverlay.refreshInstalled()
}

@_cdecl("fallout_ios_auto_save_failed")
public func falloutIOSAutoSaveFailed() {
    GameControlsOverlay.autoSaveFailed()
}

final class MovieSkipButton: UIControl {
    var onTrigger: (() -> Void)?
    var requiresHold = false {
        didSet {
            caption.text = L.t(requiresHold ? "HOLD TO SKIP" : "TAP TO SKIP")
        }
    }
    var holdSeconds: TimeInterval = 2

    private let fill = UIView()
    private let caption = UILabel()
    private var progressTimer: Timer?
    private var startedAt: Date?

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = VaultUI.controlFill.withAlphaComponent(0.78)
        layer.cornerRadius = 9
        layer.masksToBounds = true
        layer.borderWidth = 1.5
        layer.borderColor = ControlTheme.border.cgColor

        fill.backgroundColor = ControlTheme.wash
        fill.isUserInteractionEnabled = false
        addSubview(fill)

        caption.text = L.t("TAP TO SKIP")
        caption.font = VaultUI.label(11, weight: .bold)
        caption.textColor = VaultUI.controlContent
        caption.textAlignment = .center
        caption.numberOfLines = 2
        caption.adjustsFontSizeToFitWidth = true
        caption.minimumScaleFactor = 0.6
        caption.isUserInteractionEnabled = false
        addSubview(caption)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        caption.frame = bounds
        if startedAt == nil {
            fill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
        }
    }

    override func beginTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        if requiresHold {
            startedAt = Date()
            startProgress()
        } else {
            trigger()
        }
        return true
    }

    override func endTracking(_ touch: UITouch?, with event: UIEvent?) {
        holdReached()
    }

    override func cancelTracking(with event: UIEvent?) {
        cancelProgress()
    }

    private var fraction: CGFloat {
        guard let startedAt = startedAt else {
            return 0
        }
        let elapsed = Date().timeIntervalSince(startedAt)
        return min(1, max(0, CGFloat(elapsed / holdSeconds)))
    }

    private func startProgress() {
        progressTimer?.invalidate()

        // The fill is an interpolation, not a timer redrawing it thirty times a
        // second: the engine blocks the run loop, so a timer crawls and an
        // animation stays smooth. Flushing hands it over now.
        fill.layer.removeAllAnimations()
        fill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
        UIView.animate(withDuration: holdSeconds,
                       delay: 0,
                       options: [.curveLinear, .beginFromCurrentState]) {
            self.fill.frame = CGRect(x: 0, y: 0, width: self.bounds.width, height: self.bounds.height)
        }
        CATransaction.flush()

        // Only the moment the hold completes is timed.
        let timer = Timer(timeInterval: holdSeconds, repeats: false) { [weak self] _ in
            self?.trigger()
        }
        progressTimer = timer
        RunLoop.main.add(timer, forMode: .common)
    }

    /// A hold counts as done the moment the finger comes up, whatever the timer
    /// managed while the run loop was busy.
    private func holdReached() {
        if fraction >= 1 {
            trigger()
        } else {
            cancelProgress()
        }
    }

    private func cancelProgress() {
        progressTimer?.invalidate()
        progressTimer = nil
        startedAt = nil
        fill.layer.removeAllAnimations()
        fill.frame = CGRect(x: 0, y: 0, width: 0, height: bounds.height)
    }

    private func trigger() {
        cancelProgress()

        // A hold that began before the overlay went away must not reach the
        // engine from here.
        if window == nil {
            return
        }

        onTrigger?()
    }
}


final class InventoryHelpCard: UIView {
    static let green = ControlTheme.control

    private let plate = VaultPanelView()
    private let label = UILabel()
    private let closeButton = UIButton(type: .system)

    /// Called by the small cross in the corner.
    var onClose: (() -> Void)?

    private let inset: CGFloat = 18
    private let header: CGFloat = 18

    var text: String {
        get {
            return label.text ?? ""
        }
        set {
            label.text = newValue
            setNeedsLayout()
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = .clear

        plate.fill = VaultUI.controlFill.withAlphaComponent(0.92)
        plate.edge = VaultUI.controlBorder
        plate.corner = 14
        addSubview(plate)

        label.font = VaultUI.label(14, weight: .medium)
        label.textColor = VaultUI.controlContent
        label.numberOfLines = 0
        label.isUserInteractionEnabled = false
        addSubview(label)

        closeButton.setImage(UIImage(systemName: "xmark",
                                     withConfiguration: UIImage.SymbolConfiguration(pointSize: 12, weight: .bold)),
                             for: .normal)
        closeButton.tintColor = .white
        closeButton.accessibilityLabel = "Close"
        closeButton.addTarget(self, action: #selector(close), for: .touchUpInside)
        addSubview(closeButton)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func preferredSize(maxWidth: CGFloat) -> CGSize {
        let textSize = label.sizeThatFits(CGSize(width: maxWidth - inset * 2,
                                                 height: .greatestFiniteMagnitude))
        return CGSize(width: maxWidth, height: textSize.height + inset * 2 + header)
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        plate.frame = bounds

        label.frame = CGRect(x: inset,
                             y: inset + header,
                             width: max(0, bounds.width - inset * 2),
                             height: max(0, bounds.height - inset * 2 - header))

        let side: CGFloat = 30
        closeButton.frame = CGRect(x: bounds.width - side - 6, y: 4, width: side, height: side)
    }

    @objc private func close() {
        onClose?()
    }
}

/// The walkthrough shown the first time a world loads: a heading with a line of
/// help beside it, then a tip per line with a circle to tick. The card closes
/// itself as soon as the last circle is ticked, so it carries no button.
private final class TutorialCard: UIView {
    private final class Row {
        let header = UILabel()
        let body = UILabel()
        let divider = UIView()
        let tick = UIButton(type: .system)
        var ticked = false
    }

    /// Called once every tip is ticked.
    var onFinished: (() -> Void)?

    private let plate = VaultPanelView()
    private let heading = UILabel()
    private let subheading = UILabel()
    private let scroll = UIScrollView()
    private let content = UIView()
    private var rows: [Row] = []

    private let inset: CGFloat = 18
    private let headingGap: CGFloat = 10
    private let headingDetailGap: CGFloat = 8
    private let tickSide: CGFloat = 40
    private let tickGap: CGFloat = 8
    private let titleGap: CGFloat = 4
    private let dividerGap: CGFloat = 12
    private let dividerHeight: CGFloat = 1
    private let circlePoint: CGFloat = 22

    override init(frame: CGRect) {
        super.init(frame: frame)

        backgroundColor = .clear
        accessibilityViewIsModal = true

        plate.fill = VaultUI.controlFill.withAlphaComponent(0.95)
        plate.edge = VaultUI.controlBorder
        plate.corner = 14
        plate.shadowOpacity = 0.35
        addSubview(plate)

        heading.font = VaultUI.label(11, weight: .bold)
        heading.textColor = ControlTheme.control
        heading.isUserInteractionEnabled = false
        addSubview(heading)

        // Beside the heading rather than under it, smaller and muted, so the
        // heading keeps the weight of the row.
        subheading.font = VaultUI.label(10, weight: .medium)
        subheading.textColor = VaultUI.faint
        subheading.numberOfLines = 1
        subheading.adjustsFontSizeToFitWidth = true
        subheading.minimumScaleFactor = 0.8
        subheading.isUserInteractionEnabled = false
        addSubview(subheading)

        // The tips scroll only on a screen too short to hold them, so the card
        // never grows past the safe area on a small phone in landscape.
        scroll.showsHorizontalScrollIndicator = false
        scroll.showsVerticalScrollIndicator = true
        scroll.alwaysBounceVertical = false
        scroll.isScrollEnabled = false
        scroll.addSubview(content)
        addSubview(scroll)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func show(tips: [(String, String)]) {
        for row in rows {
            row.header.removeFromSuperview()
            row.body.removeFromSuperview()
            row.divider.removeFromSuperview()
            row.tick.removeFromSuperview()
        }
        rows.removeAll()

        for (index, tip) in tips.enumerated() {
            let row = Row()

            row.header.font = VaultUI.label(13, weight: .bold)
            row.header.textColor = ControlTheme.content
            row.header.numberOfLines = 0
            row.header.text = tip.0
            row.header.isUserInteractionEnabled = false
            content.addSubview(row.header)

            row.body.font = VaultUI.label(12, weight: .medium)
            row.body.textColor = VaultUI.dim
            row.body.numberOfLines = 0
            row.body.text = tip.1
            row.body.isUserInteractionEnabled = false
            content.addSubview(row.body)

            row.divider.backgroundColor = ControlTheme.border.withAlphaComponent(0.45)
            row.divider.isUserInteractionEnabled = false
            row.divider.isHidden = index == tips.count - 1
            content.addSubview(row.divider)

            row.tick.tag = index
            row.tick.tintColor = ControlTheme.control
            row.tick.accessibilityLabel = tip.0
            row.tick.addTarget(self, action: #selector(tickPressed(_:)), for: .touchUpInside)
            content.addSubview(row.tick)

            rows.append(row)
            apply(ticked: false, to: row)
        }

        heading.text = L.t("STARTER TIPS")
        subheading.text = L.t("Tap each circle when done")
        setNeedsLayout()
    }

    private func apply(ticked: Bool, to row: Row) {
        row.ticked = ticked

        let configuration = UIImage.SymbolConfiguration(pointSize: circlePoint,
                                                        weight: ticked ? .bold : .regular)
        row.tick.setImage(UIImage(systemName: ticked ? "checkmark.circle.fill" : "circle",
                                  withConfiguration: configuration),
                          for: .normal)
        // VoiceOver reads a ticked tip as selected rather than as a bare button.
        row.tick.accessibilityTraits = ticked ? [.button, .selected] : .button
    }

    @objc private func tickPressed(_ sender: UIButton) {
        guard sender.tag >= 0, sender.tag < rows.count else {
            return
        }

        let row = rows[sender.tag]
        apply(ticked: !row.ticked, to: row)
        LauncherHaptics.selection()

        // The third tick ends it, so there is no button to press afterwards.
        if !rows.isEmpty, rows.allSatisfy({ $0.ticked }) {
            onFinished?()
        }
    }

    private func headerHeight() -> CGFloat {
        return ceil(max(heading.font.lineHeight, subheading.font.lineHeight))
    }

    private func textWidth(for width: CGFloat) -> CGFloat {
        return max(0, width - inset * 2 - tickSide - tickGap)
    }

    private func rowHeights(for width: CGFloat) -> [CGFloat] {
        let text = textWidth(for: width)
        return rows.map { row in
            let header = row.header.sizeThatFits(CGSize(width: text,
                                                       height: .greatestFiniteMagnitude)).height
            let body = row.body.sizeThatFits(CGSize(width: text,
                                                   height: .greatestFiniteMagnitude)).height
            return max(tickSide, ceil(header) + titleGap + ceil(body))
        }
    }

    /// The tips alone, with the hairline between each pair.
    private func tipsHeight(for width: CGFloat) -> CGFloat {
        return rowHeights(for: width).reduce(0, +)
            + CGFloat(max(0, rows.count - 1)) * (dividerGap * 2 + dividerHeight)
    }

    /// Tall enough for every tip, and never taller than the room it is given: a
    /// screen too short to hold them scrolls the rest instead of clipping it.
    func preferredSize(maxWidth: CGFloat, maxHeight: CGFloat) -> CGSize {
        let room = max(0, maxHeight - inset * 2 - headerHeight() - headingGap)
        let height = inset * 2 + headerHeight() + headingGap
            + min(tipsHeight(for: maxWidth), room)
        return CGSize(width: maxWidth, height: height)
    }

    override func layoutSubviews() {
        super.layoutSubviews()

        plate.frame = bounds

        let full = max(0, bounds.width - inset * 2)
        let line = headerHeight()

        let titleWidth = min(full, ceil(heading.sizeThatFits(CGSize(width: full,
                                                                    height: .greatestFiniteMagnitude)).width))
        let titleHeight = ceil(heading.sizeThatFits(CGSize(width: max(titleWidth, 1),
                                                           height: .greatestFiniteMagnitude)).height)
        heading.frame = CGRect(x: inset,
                               y: inset + (line - titleHeight) / 2,
                               width: titleWidth,
                               height: titleHeight)

        let detailX = inset + titleWidth + headingDetailGap
        let detailWidth = max(0, bounds.width - inset - detailX)
        let detailHeight = ceil(subheading.sizeThatFits(CGSize(width: detailWidth,
                                                               height: .greatestFiniteMagnitude)).height)
        subheading.frame = CGRect(x: detailX,
                                  y: inset + (line - detailHeight) / 2,
                                  width: detailWidth,
                                  height: detailHeight)

        let top = inset + line + headingGap
        let tips = tipsHeight(for: bounds.width)
        let room = max(0, bounds.height - top - inset)

        scroll.frame = CGRect(x: 0, y: top, width: bounds.width, height: room)
        content.frame = CGRect(x: 0, y: 0, width: bounds.width, height: max(tips, room))
        scroll.contentSize = content.bounds.size
        scroll.isScrollEnabled = tips > room + 0.5

        let text = textWidth(for: bounds.width)
        let heights = rowHeights(for: bounds.width)
        var y: CGFloat = 0

        for (index, row) in rows.enumerated() {
            let height = index < heights.count ? heights[index] : tickSide
            let header = ceil(row.header.sizeThatFits(CGSize(width: text,
                                                             height: .greatestFiniteMagnitude)).height)
            let body = ceil(row.body.sizeThatFits(CGSize(width: text,
                                                         height: .greatestFiniteMagnitude)).height)

            row.header.frame = CGRect(x: inset, y: y, width: text, height: header)
            row.body.frame = CGRect(x: inset, y: y + header + titleGap, width: text, height: body)
            // The circle is centred against the whole tip, title and description.
            row.tick.frame = CGRect(x: bounds.width - inset - tickSide,
                                    y: y + (height - tickSide) / 2,
                                    width: tickSide,
                                    height: tickSide)

            if !row.divider.isHidden {
                row.divider.frame = CGRect(x: inset,
                                           y: y + height + dividerGap,
                                           width: full,
                                           height: dividerHeight)
            }

            y += height + dividerGap * 2 + dividerHeight
        }
    }
}

