import Foundation
import UIKit
import Combine
import SwiftUI

enum FalloutGame: String, CaseIterable, Identifiable {
    case fallout1
    case fallout2

    var id: String { rawValue }

    var title: String {
        switch self {
        case .fallout1: return "FALLOUT"
        case .fallout2: return "FALLOUT 2"
        }
    }

    var shortTitle: String {
        switch self {
        case .fallout1: return "F1"
        case .fallout2: return "F2"
        }
    }

    var tagline: String {
        switch self {
        case .fallout1: return "A post-nuclear classic"
        case .fallout2: return "The wasteland continues"
        }
    }

    var installFolder: String {
        switch self {
        case .fallout1: return ""
        case .fallout2: return "Fallout2"
        }
    }
}

/// What the file picker was opened for.
enum LauncherImport {
    case game
    case language
    case saves
}

/// The colours the on-screen controls can be drawn in; white is the default for
/// both games.
enum ControlColour: Int, CaseIterable, Identifiable {
    case white
    case orange
    case green
    case blue

    var id: Int {
        return rawValue
    }

    /// English; the launcher translates it when it shows the menu.
    var title: String {
        switch self {
        case .white: return "White"
        case .orange: return "Orange"
        case .green: return "Green"
        case .blue: return "Blue"
        }
    }

    var uiColor: UIColor {
        switch self {
        case .white: return .white
        case .orange: return UIColor(red: 0.89, green: 0.64, blue: 0.29, alpha: 0.95)
        case .green: return UIColor(red: 0.55, green: 0.96, blue: 0.45, alpha: 0.95)
        case .blue: return UIColor(red: 0.42, green: 0.75, blue: 1.0, alpha: 0.95)
        }
    }

    var color: Color {
        return Color(uiColor)
    }
}

struct DisplayPreset: Identifiable, Hashable {
    let id: String
    let label: String
    let width: Int
    let height: Int
}

/// Owns the launcher state and talks to the C++ install core.
///
/// Both games keep their own installation and options, stored per game:
/// switching saves the outgoing values and loads the incoming ones.
final class LauncherModel: ObservableObject {
    @Published var width = 1280 { didSet { store(width, "width") } }
    @Published var height = 720 { didSet { store(height, "height") } }
    @Published var sound = true { didSet { store(sound, "sound") } }
    @Published var music = true { didSet { store(music, "music") } }
    @Published var speech = true { didSet { store(speech, "speech") } }
    @Published var masterVolume: Double = 70 { didSet { store(masterVolume, "masterVolume") } }
    @Published var musicVolume: Double = 70 { didSet { store(musicVolume, "musicVolume") } }
    @Published var sfxVolume: Double = 70 { didSet { store(sfxVolume, "sfxVolume") } }
    @Published var speechVolume: Double = 70 { didSet { store(speechVolume, "speechVolume") } }
    @Published var language = 0 { didSet { store(language, "language") } }
    @Published var subtitles = true { didSet { store(subtitles, "subtitles") } }
    /// A run is the only way to get anywhere at a decent pace on a phone, and
    /// the touch controls have no Shift to walk with, so running is the default.
    @Published var alwaysRun = true { didSet { store(alwaysRun, "alwaysRun") } }
    @Published var targetHighlight = 1 { didSet { store(targetHighlight, "targetHighlight") } }
    /// The two preferences a new game is started with; the game can change them
    /// later from its own preferences screen.
    @Published var gameDifficulty = 1 { didSet { store(gameDifficulty, "gameDifficulty") } }
    @Published var combatDifficulty = 1 { didSet { store(combatDifficulty, "combatDifficulty") } }
    /// Hexes around the player the white item glow reaches, 0 for off.
    @Published var glowDistance = 4 { didSet { store(glowDistance, "glowDistance") } }
    @Published var joystickScale: Double = 1 { didSet { store(joystickScale, "joystickScale") } }
    @Published var buttonScale: Double = 1 { didSet { store(buttonScale, "buttonScale") } }
    /// Opacity of the in-game touch controls, 0.10 (barely there) to 1.
    @Published var controlsOpacity: Double = 1 { didSet { store(controlsOpacity, "controlsOpacity") } }
    /// Whether the touch controls are drawn over the game at all; off leaves the
    /// whole screen to the game.
    @Published var touchControls = true { didSet { store(touchControls, "touchControls") } }
    @Published var autoTarget = true { didSet { store(autoTarget, "autoTarget") } }
    @Published var autoSaveMinutes = 5 { didSet { store(autoSaveMinutes, "autoSaveMinutes") } }
    @Published var saveHaptics = true { didSet { store(saveHaptics, "saveHaptics") } }
    @Published var buttonHaptics = false { didSet { store(buttonHaptics, "buttonHaptics") } }
    /// How a finished frame is scaled: 0 sharp, 1 smooth, 2 enhanced. The
    /// presenter reads it every frame.
    @Published var imageScaling = 2 { didSet { store(imageScaling, "imageScaling") } }
    /// The frame rate the game is capped to in play: 60 or 30.
    @Published var frameRate = 60 { didSet { store(frameRate, "frameRate") } }
    @Published var shaderVibrant = false { didSet { store(shaderVibrant, "shaderVibrant") } }
    /// The colour of the on-screen controls. White unless the player picks one
    /// of the others; stored per game like every other option.
    @Published var buttonColour = ControlColour.white.rawValue {
        didSet { store(buttonColour, "buttonColour") }
    }

    var controlColour: ControlColour {
        return ControlColour(rawValue: buttonColour) ?? .white
    }

    /// Every option is written the moment it changes, so settings survive
    /// closing the app from the launcher, not only pressing Play.
    private func store<T>(_ value: T, _ name: String) {
        guard settingsLoaded else {
            return
        }

        defaults.set(value, forKey: LauncherModel.optionKey(name, for: selectedGame))
    }

    @Published var selectedGame = FalloutGame.fallout1 {
        didSet {
            guard oldValue != selectedGame else {
                return
            }

            defaults.set(selectedGame.rawValue, forKey: "launcher.game")
            savesNotice = nil
            importSummary = nil

            if settingsLoaded {
                saveSettings(for: oldValue)
                refreshInstall()
            }

            // Read the new game's saves: its folder holds them, not the list of
            // the one just left.
            refreshSaves()

            loadSettings(for: selectedGame)
        }
    }

    @Published var install = LauncherInstallInfo()
    @Published private(set) var installInfos: [FalloutGame: LauncherInstallInfo] = [:]
    @Published private(set) var installedGames: Set<FalloutGame> = []
    @Published var isInstalling = false
    /// Set when an engine has already run in this process. The engines share
    /// global state and are documented as one-per-process, so a second launch
    /// (same game or the other) is refused until the app is restarted rather
    /// than risking stale engine/SDL state. Browsing, imports and backups
    /// remain available.
    @Published var relaunchBlocked = false

    /// The only route the view uses to switch games: switching mid-operation
    /// would let a completion land on the wrong game's page (M1).
    func selectGame(_ game: FalloutGame) {
        guard !isInstalling else {
            return
        }
        selectedGame = game
    }

    @Published var progress: Double = 0
    @Published var statusText = ""
    @Published var errorMessage: String?
    /// Whether the archive picker is open. Its kind lives in the view, so a dismissal
    /// cannot clear it before the chosen file arrives.
    @Published var showImporter = false

    private let documentsDirectory: URL
    private var progressTimer: Timer?
    private let defaults = UserDefaults.standard
    private var settingsLoaded = false

    var installDirectory: URL {
        return installDirectory(for: selectedGame)
    }

    func installDirectory(for game: FalloutGame) -> URL {
        if game.installFolder.isEmpty {
            return documentsDirectory
        }
        return documentsDirectory.appendingPathComponent(game.installFolder, isDirectory: true)
    }

    /// Shown in each language's own words, whatever the launcher is set to.
    private static let languageNames = ["ENGLISH", "FRANÇAIS", "DEUTSCH", "ITALIANO", "ESPAÑOL"]

    /// A fresh installation starts in the device's language; the GAME page's own
    /// choice overrides it from then on.
    static let deviceLanguage: Int = {
        for tag in Locale.preferredLanguages {
            switch String(tag.prefix(2)).lowercased() {
            case "fr": return 1
            case "de": return 2
            case "it": return 3
            case "es": return 4
            default: continue
            }
        }
        return 0
    }()

    init() {
        ControlLayout.migrateIfNeeded()
        LauncherModel.migrateSettings()
        LauncherModel.applyDefaultResolution()
        LauncherModel.applyDefaultSubtitles()
        LauncherModel.applyDefaultAutoTarget()
        documentsDirectory = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        LauncherModel.prepareInstallFolders(documents: documentsDirectory)
        // A fresh install starts both games in the device language. Persist
        // that fallback now: loadSettings runs with store() suppressed, and
        // the launcher text reads the stored value directly, so without this
        // a French/German/Italian/Spanish device showed an English launcher
        // over a device-language game (L2).
        for game in FalloutGame.allCases
        where UserDefaults.standard.object(forKey: LauncherModel.optionKey("language", for: game)) == nil {
            UserDefaults.standard.set(LauncherModel.deviceLanguage,
                                      forKey: LauncherModel.optionKey("language", for: game))
        }
        // Put back saves an interrupted save import left beside the active
        // folder, before anything scans or imports over them (H4).
        for game in FalloutGame.allCases {
            let folder = game.installFolder.isEmpty
                ? documentsDirectory
                : documentsDirectory.appendingPathComponent(game.installFolder, isDirectory: true)
            LauncherModel.recoverInterruptedSaveImport(installDirectory: folder)
        }
        selectedGame = FalloutGame(rawValue: UserDefaults.standard.string(forKey: "launcher.game") ?? "") ?? .fallout1
        loadSettings(for: selectedGame)
        settingsLoaded = true
        if let failure = LauncherModel.recoverInstallations(documents: documentsDirectory) {
            errorMessage = failure
        }
        refreshInstall()
    }

    /// Finishes or rolls back an installation the app stopped before it ended,
    /// before the first scan decides what is installed.
    private static func recoverInstallations(documents: URL) -> String? {
        var failure: String?

        for game in FalloutGame.allCases {
            let folder = game.installFolder.isEmpty
                ? documents
                : documents.appendingPathComponent(game.installFolder, isDirectory: true)

            if launcher_recover_install(folder.path) != 0, failure == nil {
                let message = String(cString: launcher_last_error())
                failure = message.isEmpty
                    ? "An interrupted installation could not be recovered."
                    : message
            }
        }

        return failure
    }

    /// Creates both installation folders with a note in each. iOS only lists an
    /// app in the Files app once its Documents folder holds something, and a
    /// fresh installation holds nothing until a game has run. The notes say what
    /// belongs in each.
    private static func prepareInstallFolders(documents: URL) {
        let manager = FileManager.default
        let folders = [
            documents,
            documents.appendingPathComponent("Fallout2", isDirectory: true),
        ]
        let games = ["Fallout", "Fallout 2"]
        let files = [
            "master.dat, critter.dat and the data folder",
            "master.dat, critter.dat, patch000.dat and the data folder",
        ]

        for (index, folder) in folders.enumerated() {
            try? manager.createDirectory(at: folder, withIntermediateDirectories: true)

            let note = folder.appendingPathComponent("PUT GAME FILES HERE.txt")
            guard !manager.fileExists(atPath: note.path) else {
                continue
            }

            let text = "VaultOS - \(games[index])\n\n"
                + "Copy \(files[index]) into this folder, or import an archive of them in the launcher.\n"
            try? text.write(to: note, atomically: true, encoding: .utf8)
        }
    }

    // MARK: - Screen size

    /// The screen's real pixel size in landscape, the basis for the FULL/HALF
    /// logical sizes rather than a game resolution by itself.
    static func nativeResolution() -> (Int, Int) {
        let nativeBounds = UIScreen.main.nativeBounds
        let scale = max(UIScreen.main.nativeScale, 1)
        let pixelWidth = nativeBounds.width > 0 ? nativeBounds.width : UIScreen.main.bounds.width * scale
        let pixelHeight = nativeBounds.height > 0 ? nativeBounds.height : UIScreen.main.bounds.height * scale
        let longSide = Int(max(pixelWidth, pixelHeight).rounded())
        let shortSide = Int(min(pixelWidth, pixelHeight).rounded())

        return (max(640, longSide), max(480, shortSide))
    }

    /// Logical game sizes matched to the screen's aspect. Rendering at every
    /// physical pixel made the world tiny; two pixels per game pixel keeps the
    /// HUD readable and is still sharp on Retina.
    static func displayResolution(divisor: Int, native: (Int, Int)? = nil) -> (Int, Int) {
        let screen = native ?? LauncherModel.nativeResolution()
        let aspect = Double(screen.0) / Double(max(screen.1, 1))

        // Keep FULL and HALF distinct even on shorter screens, where both
        // would otherwise be clamped to the engine's 480 pixel minimum.
        let minimumHeight = divisor == 2 ? 540 : 480
        let height = max(minimumHeight, (screen.1 / divisor) & ~1)
        let width = max(640, min(4096, Int((Double(height) * aspect).rounded()) & ~1))
        return (width, height)
    }

    /// The preset to start on: HALF everywhere, on a phone and on a tablet
    /// alike. FULL stays one tap away and is marked experimental, so the game's
    /// interface is never smaller than iOS draws its own text.
    static func defaultPresetId() -> String {
        return "half"
    }

    /// The size to start on, and the one RESET returns to.
    static func defaultResolution() -> (Int, Int) {
        return displayResolution(divisor: defaultPresetId() == "full" ? 2 : 3)
    }

    var presets: [DisplayPreset] {
        let native = LauncherModel.nativeResolution()
        let full = LauncherModel.displayResolution(divisor: 2, native: native)
        let half = LauncherModel.displayResolution(divisor: 3, native: native)

        return [
            DisplayPreset(id: "full", label: "FULL  \(full.0)x\(full.1)", width: full.0, height: full.1),
            DisplayPreset(id: "half", label: "HALF  \(half.0)x\(half.1)", width: half.0, height: half.1),
        ]
    }

    /// The size stored for a game. Anything but FULL or HALF (a custom size from
    /// an earlier build, or one saved on another screen) becomes the preset this
    /// screen starts on.
    private func storedResolution(for game: FalloutGame) -> (Int, Int) {
        let fallback = LauncherModel.defaultResolution()
        let storedWidth = storedInt("width", for: game, fallback: fallback.0)
        let storedHeight = storedInt("height", for: game, fallback: fallback.1)

        let presets = self.presets
        let preset = presets.first {
            abs($0.width - storedWidth) <= 2 && abs($0.height - storedHeight) <= 2
        } ?? startingPreset

        return (preset.width, preset.height)
    }

    /// The tile the launcher starts on for this screen.
    var startingPreset: DisplayPreset {
        let id = LauncherModel.defaultPresetId()
        return presets.first { $0.id == id } ?? presets[presets.count - 1]
    }

    func selected(preset: DisplayPreset) -> Bool {
        // A pixel or two of slack: a size saved on another screen still means
        // that preset.
        return abs(width - preset.width) <= 2 && abs(height - preset.height) <= 2
    }

    func apply(preset: DisplayPreset) {
        width = preset.width
        height = preset.height
        // Persist at once so the overlay can pick the matching FULL/HALF layout
        // even if the editor is closed without pressing Play.
        defaults.set(width, forKey: LauncherModel.optionKey("width", for: selectedGame))
        defaults.set(height, forKey: LauncherModel.optionKey("height", for: selectedGame))
    }

    var languageNames: [String] {
        return LauncherModel.languageNames
    }

    // MARK: - Per-game settings

    private static let settingsVersionKey = "launcher.settingsVersion"
    private static let settingsVersion = 1

    /// Every option the launcher stores for one game.
    private static let optionNames = [
        "width",
        "height",
        "sound",
        "music",
        "speech",
        "masterVolume",
        "musicVolume",
        "sfxVolume",
        "speechVolume",
        "language",
        "subtitles",
        "alwaysRun",
        "targetHighlight",
        "gameDifficulty",
        "combatDifficulty",
        "tutorialShown",
        "glowDistance",
        "joystickScale",
        "buttonScale",
        "controlsOpacity",
        "touchControls",
        "autoTarget",
        "autoSaveMinutes",
        "saveHaptics",
        "buttonHaptics",
        "imageScaling",
        "frameRate",
        "shaderVibrant",
        "buttonColour",
    ]

    /// The defaults key that holds one option of one game. The in-game overlay
    /// reads the same keys, so it always sees the settings of the game it runs.
    static func optionKey(_ name: String, for game: FalloutGame) -> String {
        return "launcher.\(game.rawValue).\(name)"
    }

    private static let displayVersionKey = "launcher.displayVersion"
    private static let displayVersion = 3

    /// Both games start at the preset matching this screen's points. Earlier
    /// builds stored HALF or FULL for every device, so the resolution is reset
    /// once here; a preset picked afterwards is kept.
    private static func applyDefaultResolution() {
        let defaults = UserDefaults.standard
        guard defaults.integer(forKey: displayVersionKey) < displayVersion else {
            return
        }

        let start = defaultResolution()
        for game in FalloutGame.allCases {
            defaults.set(start.0, forKey: optionKey("width", for: game))
            defaults.set(start.1, forKey: optionKey("height", for: game))
        }
        defaults.set(displayVersion, forKey: displayVersionKey)
    }

    /// Subtitles ship on. Earlier builds stored them off, so they are switched on
    /// once here for both games, and the version is raised so an install left
    /// with them off goes back on.
    private static let subtitlesVersionKey = "launcher.subtitlesVersion"
    private static let subtitlesVersion = 2

    private static func applyDefaultSubtitles() {
        let defaults = UserDefaults.standard
        guard defaults.integer(forKey: subtitlesVersionKey) < subtitlesVersion else {
            return
        }

        for game in FalloutGame.allCases {
            defaults.set(true, forKey: optionKey("subtitles", for: game))
        }
        defaults.set(subtitlesVersion, forKey: subtitlesVersionKey)
    }

    /// Auto target ships on. Earlier builds stored it off, so it is switched on
    /// once here for both games.
    private static let autoTargetVersionKey = "launcher.autoTargetVersion"
    private static let autoTargetVersion = 1

    private static func applyDefaultAutoTarget() {
        let defaults = UserDefaults.standard
        guard defaults.integer(forKey: autoTargetVersionKey) < autoTargetVersion else {
            return
        }

        for game in FalloutGame.allCases {
            defaults.set(true, forKey: optionKey("autoTarget", for: game))
        }
        defaults.set(autoTargetVersion, forKey: autoTargetVersionKey)
    }

    /// Earlier builds stored one set of options for the only game the app had.
    /// Those values belong to Fallout 1; Fallout 2 starts from defaults.
    private static func migrateSettings() {
        let defaults = UserDefaults.standard
        guard defaults.integer(forKey: settingsVersionKey) < settingsVersion else {
            return
        }

        for name in optionNames {
            let legacyKey = "launcher.\(name)"
            guard let value = defaults.object(forKey: legacyKey) else {
                continue
            }

            let target = optionKey(name, for: .fallout1)
            if defaults.object(forKey: target) == nil {
                defaults.set(value, forKey: target)
            }
            defaults.removeObject(forKey: legacyKey)
        }

        defaults.removeObject(forKey: "launcher.resolutionVersion")
        defaults.set(settingsVersion, forKey: settingsVersionKey)
    }

    private func loadSettings(for game: FalloutGame) {
        (width, height) = storedResolution(for: game)
        sound = storedBool("sound", for: game, fallback: true)
        music = storedBool("music", for: game, fallback: true)
        speech = storedBool("speech", for: game, fallback: true)
        masterVolume = LauncherModel.clamped(storedDouble("masterVolume", for: game, fallback: 70), 0, 100, fallback: 70)
        musicVolume = LauncherModel.clamped(storedDouble("musicVolume", for: game, fallback: 70), 0, 100, fallback: 70)
        sfxVolume = LauncherModel.clamped(storedDouble("sfxVolume", for: game, fallback: 70), 0, 100, fallback: 70)
        speechVolume = LauncherModel.clamped(storedDouble("speechVolume", for: game, fallback: 70), 0, 100, fallback: 70)
        language = min(max(storedInt("language", for: game, fallback: LauncherModel.deviceLanguage), 0),
                       LauncherModel.languageNames.count - 1)
        subtitles = storedBool("subtitles", for: game, fallback: true)
        alwaysRun = storedBool("alwaysRun", for: game, fallback: true)
        targetHighlight = min(max(storedInt("targetHighlight", for: game, fallback: 1), 0), 2)
        gameDifficulty = min(max(storedInt("gameDifficulty", for: game, fallback: 1), 0), 2)
        combatDifficulty = min(max(storedInt("combatDifficulty", for: game, fallback: 1), 0), 2)
        glowDistance = min(max(storedInt("glowDistance", for: game, fallback: 4), 0), 6)
        joystickScale = LauncherModel.clamped(storedDouble("joystickScale", for: game, fallback: 1), 0.55, 2.0, fallback: 1)
        buttonScale = LauncherModel.clamped(storedDouble("buttonScale", for: game, fallback: 1), 0.55, 2.0, fallback: 1)
        controlsOpacity = LauncherModel.clamped(storedDouble("controlsOpacity", for: game, fallback: 1), 0.10, 1, fallback: 1)
        touchControls = storedBool("touchControls", for: game, fallback: true)
        autoTarget = storedBool("autoTarget", for: game, fallback: true)
        autoSaveMinutes = min(max(storedInt("autoSaveMinutes", for: game, fallback: 5), 0), 10)
        saveHaptics = storedBool("saveHaptics", for: game, fallback: true)
        buttonHaptics = storedBool("buttonHaptics", for: game, fallback: false)
        imageScaling = min(max(storedInt("imageScaling", for: game, fallback: 2), 0), 2)
        frameRate = storedInt("frameRate", for: game, fallback: 60) == 30 ? 30 : 60
        shaderVibrant = storedBool("shaderVibrant", for: game, fallback: false)
        let storedColour = storedInt("buttonColour", for: game, fallback: ControlColour.white.rawValue)
        buttonColour = ControlColour(rawValue: storedColour)?.rawValue ?? ControlColour.white.rawValue
    }

    private func saveSettings(for game: FalloutGame) {
        defaults.set(width, forKey: LauncherModel.optionKey("width", for: game))
        defaults.set(height, forKey: LauncherModel.optionKey("height", for: game))
        defaults.set(sound, forKey: LauncherModel.optionKey("sound", for: game))
        defaults.set(music, forKey: LauncherModel.optionKey("music", for: game))
        defaults.set(speech, forKey: LauncherModel.optionKey("speech", for: game))
        defaults.set(masterVolume, forKey: LauncherModel.optionKey("masterVolume", for: game))
        defaults.set(musicVolume, forKey: LauncherModel.optionKey("musicVolume", for: game))
        defaults.set(sfxVolume, forKey: LauncherModel.optionKey("sfxVolume", for: game))
        defaults.set(speechVolume, forKey: LauncherModel.optionKey("speechVolume", for: game))
        defaults.set(language, forKey: LauncherModel.optionKey("language", for: game))
        defaults.set(subtitles, forKey: LauncherModel.optionKey("subtitles", for: game))
        defaults.set(alwaysRun, forKey: LauncherModel.optionKey("alwaysRun", for: game))
        defaults.set(targetHighlight, forKey: LauncherModel.optionKey("targetHighlight", for: game))
        defaults.set(gameDifficulty, forKey: LauncherModel.optionKey("gameDifficulty", for: game))
        defaults.set(combatDifficulty, forKey: LauncherModel.optionKey("combatDifficulty", for: game))
        defaults.set(glowDistance, forKey: LauncherModel.optionKey("glowDistance", for: game))
        defaults.set(joystickScale, forKey: LauncherModel.optionKey("joystickScale", for: game))
        defaults.set(buttonScale, forKey: LauncherModel.optionKey("buttonScale", for: game))
        defaults.set(controlsOpacity, forKey: LauncherModel.optionKey("controlsOpacity", for: game))
        defaults.set(touchControls, forKey: LauncherModel.optionKey("touchControls", for: game))
        defaults.set(autoTarget, forKey: LauncherModel.optionKey("autoTarget", for: game))
        defaults.set(autoSaveMinutes, forKey: LauncherModel.optionKey("autoSaveMinutes", for: game))
        defaults.set(saveHaptics, forKey: LauncherModel.optionKey("saveHaptics", for: game))
        defaults.set(buttonHaptics, forKey: LauncherModel.optionKey("buttonHaptics", for: game))
        defaults.set(imageScaling, forKey: LauncherModel.optionKey("imageScaling", for: game))
        defaults.set(frameRate, forKey: LauncherModel.optionKey("frameRate", for: game))
        defaults.set(shaderVibrant, forKey: LauncherModel.optionKey("shaderVibrant", for: game))
        defaults.set(buttonColour, forKey: LauncherModel.optionKey("buttonColour", for: game))
    }

    private func storedInt(_ name: String, for game: FalloutGame, fallback: Int) -> Int {
        return defaults.object(forKey: LauncherModel.optionKey(name, for: game)) as? Int ?? fallback
    }

    private func storedBool(_ name: String, for game: FalloutGame, fallback: Bool) -> Bool {
        return defaults.object(forKey: LauncherModel.optionKey(name, for: game)) as? Bool ?? fallback
    }

    private func storedDouble(_ name: String, for game: FalloutGame, fallback: Double) -> Double {
        let value = defaults.object(forKey: LauncherModel.optionKey(name, for: game)) as? Double ?? fallback
        // A corrupted NaN/infinity must never reach a slider, a frame size or
        // an Int32 conversion (which traps on NaN).
        return value.isFinite ? value : fallback
    }

    /// Finite-safe clamp: min/max alone propagate NaN.
    static func clamped(_ value: Double, _ lower: Double, _ upper: Double, fallback: Double) -> Double {
        guard value.isFinite else {
            return fallback
        }
        return min(max(value, lower), upper)
    }

    // MARK: - Installation

    func refreshInstall() {
        var ready: Set<FalloutGame> = []
        var snapshots: [FalloutGame: LauncherInstallInfo] = [:]
        for game in FalloutGame.allCases {
            var gameInfo = LauncherInstallInfo()
            launcher_scan(installDirectory(for: game).path,
                          Int32(game == .fallout2 ? LAUNCHER_GAME_FALLOUT2 : LAUNCHER_GAME_FALLOUT1),
                          &gameInfo)
            snapshots[game] = gameInfo
            if gameInfo.installed == 1 {
                ready.insert(game)
            }
        }
        installInfos = snapshots
        installedGames = ready
        install = snapshots[selectedGame] ?? LauncherInstallInfo()
    }

    var installRows: [(String, Bool)] {
        return installRows(for: selectedGame, info: install)
    }

    func installRows(for game: FalloutGame, info: LauncherInstallInfo) -> [(String, Bool)] {
        switch game {
        case .fallout1:
            return [
                ("master.dat", info.has_master_dat == 1),
                ("critter.dat", info.has_critter_dat == 1),
                ("data folder", info.has_data_folder == 1),
            ]
        case .fallout2:
            return [
                ("master.dat", info.has_master_dat == 1),
                ("critter.dat", info.has_critter_dat == 1),
                ("patch000.dat", info.has_patch_dat == 1),
                ("data folder", info.has_data_folder == 1),
            ]
        }
    }

    func importZip(from url: URL) {
        guard !isInstalling else {
            return
        }

        let game = selectedGame
        LauncherModel.recoverInterruptedSaveImport(installDirectory: installDirectory(for: game))
        let options = makeRawOptions(for: game)
        let destination = installDirectory(for: game).path
        let accessed = url.startAccessingSecurityScopedResource()
        LauncherLog.write("import game: \(url.lastPathComponent) scope: \(accessed) readable: \(FileManager.default.isReadableFile(atPath: url.path))")

        isInstalling = true
        progress = 0
        statusText = "Opening game archive..."
        errorMessage = nil

        startProgressUpdates()

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var raw = options
            let result = launcher_install_zip(url.path, destination, &raw)
            let failure = String(cString: launcher_last_error())

            if accessed {
                url.stopAccessingSecurityScopedResource()
            }

            LauncherModel.discardTemporaryCopy(of: url)

            DispatchQueue.main.async {
                guard let self = self else {
                    return
                }

                self.stopProgressUpdates()
                self.isInstalling = false
                self.refreshInstall()

                // Completion state belongs to the game the import was
                // started for, never to whichever game is on screen now.
                guard self.selectedGame == game else {
                    self.statusText = ""
                    if result != 0 {
                        self.errorMessage = failure.isEmpty ? "Installation failed." : failure
                    }
                    return
                }
                if result == 0 {
                    self.progress = 1
                    self.statusText = "Game data installed."
                } else {
                    self.errorMessage = failure.isEmpty ? "Installation failed." : failure
                    self.statusText = ""
                }
            }
        }
    }

    /// Adds a translation pack to the game's installation, in the game's own text
    /// tree, which the engine reads from `data` before the archive.
    func importLanguagePack(from url: URL) {
        guard !isInstalling else {
            return
        }

        let game = selectedGame
        LauncherModel.recoverInterruptedSaveImport(installDirectory: installDirectory(for: game))
        let destination = installDirectory(for: game).path
        let accessed = url.startAccessingSecurityScopedResource()
        LauncherLog.write("import language: \(url.lastPathComponent) scope: \(accessed) readable: \(FileManager.default.isReadableFile(atPath: url.path))")

        isInstalling = true
        progress = 0
        statusText = "Opening language pack..."
        errorMessage = nil

        startProgressUpdates()

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var languages: Int32 = 0
            let result = launcher_install_language_pack(url.path, destination, &languages)
            let failure = String(cString: launcher_last_error())

            if accessed {
                url.stopAccessingSecurityScopedResource()
            }

            LauncherModel.discardTemporaryCopy(of: url)

            DispatchQueue.main.async {
                guard let self = self else {
                    return
                }

                self.stopProgressUpdates()
                self.isInstalling = false
                self.refreshInstall()

                if result == 0 {
                    // The pack's language is selected for the game it was
                    // imported into, even if another game is on screen.
                    let chosen = self.selectInstalledLanguage(mask: languages, for: game)
                    guard self.selectedGame == game else {
                        self.statusText = ""
                        return
                    }
                    self.progress = 1
                    self.statusText = "Language files added."
                    self.importSummary = LauncherModel.languagePackSummary(language: chosen)
                } else {
                    self.errorMessage = failure.isEmpty ? "Installation failed." : failure
                    self.statusText = ""
                }
            }
        }
    }

    /// Picks the language the pack carried for `game`: the one already
    /// selected for that game, else the only one in the pack, else the
    /// device's. A pack with several leaves the choice alone. The choice is
    /// persisted against `game`; the on-screen language only changes when
    /// that game is the selected one.
    @discardableResult
    private func selectInstalledLanguage(mask: Int32, for game: FalloutGame) -> Int {
        let current = game == selectedGame
            ? language
            : min(max(storedInt("language", for: game, fallback: LauncherModel.deviceLanguage), 0),
                  LauncherModel.languageNames.count - 1)
        guard mask != 0 else {
            return current
        }

        func has(_ index: Int) -> Bool {
            let bit = Int32(1) << Int32(index)
            return mask & bit != 0
        }

        var chosen = current
        if !has(current) {
            let carried = [0, 1, 2, 3, 4].filter { has($0) }
            if carried.count == 1 {
                chosen = carried[0]
            } else if has(LauncherModel.deviceLanguage) {
                chosen = LauncherModel.deviceLanguage
            }
        }

        if game == selectedGame {
            language = chosen
        } else {
            defaults.set(chosen, forKey: LauncherModel.optionKey("language", for: game))
        }
        return chosen
    }

    /// A confirmation that takes the Savegames subtitle's place while it lasts,
    /// kept until the page or the game changes.
    @Published var savesNotice: String?

    @Published var importSummary: String?

    /// The backup just written, offered to the share sheet so a copy can be
    /// dropped into Files, iCloud or anywhere else that takes a file.
    @Published var shareFile: URL?

    /// Zips this game's SAVEGAME folder into a file beside the game data, so it
    /// can be copied out of the app, kept, or brought back later.
    func backupSaves() {
        guard !isInstalling else {
            return
        }
        LauncherModel.recoverInterruptedSaveImport(installDirectory: installDirectory)
        refreshInstall()
        guard install.has_saves == 1 else {
            return
        }

        let capturedGame = selectedGame
        let destination = installDirectory(for: capturedGame).path
        // The archive is named after the game, so a Fallout and a Fallout 2
        // backup are told apart at a glance in the Files app.
        let game = Int32(capturedGame == .fallout2 ? LAUNCHER_GAME_FALLOUT2 : LAUNCHER_GAME_FALLOUT1)

        isInstalling = true
        errorMessage = nil
        savesNotice = nil
        statusText = "Backing up saves..."

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var path = [CChar](repeating: 0, count: 1024)
            let result = launcher_backup_saves(destination, game, &path, Int32(path.count))
            let failure = String(cString: launcher_last_error())

            DispatchQueue.main.async {
                guard let self = self else {
                    return
                }

                self.isInstalling = false
                self.statusText = ""

                if result == 0 {
                    // The notice and share sheet belong to the backed-up
                    // game's page; the file itself is on disk either way.
                    guard self.selectedGame == capturedGame else {
                        return
                    }
                    self.notice("Saves backed up.")

                    let created = String(cString: path)
                    if !created.isEmpty {
                        self.shareFile = URL(fileURLWithPath: created)
                    }
                } else {
                    self.errorMessage = failure.isEmpty ? "Installation failed." : failure
                }
            }
        }
    }

    /// Replaces this game's savegames with the ones in a backup the player picks.
    func importSaves(from url: URL) {
        guard !isInstalling else {
            return
        }

        let game = selectedGame
        // An earlier interrupted import may have left the only copy of the
        // saves beside the active folder: put it back before this import
        // can replace or delete it (H4).
        LauncherModel.recoverInterruptedSaveImport(installDirectory: installDirectory(for: game))
        let destination = installDirectory(for: game).path
        let accessed = url.startAccessingSecurityScopedResource()
        LauncherLog.write("import saves: \(url.lastPathComponent) scope: \(accessed) readable: \(FileManager.default.isReadableFile(atPath: url.path))")

        isInstalling = true
        errorMessage = nil
        savesNotice = nil
        statusText = "Restoring saves..."

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = launcher_import_saves(url.path, destination)
            let failure = String(cString: launcher_last_error())

            if accessed {
                url.stopAccessingSecurityScopedResource()
            }

            LauncherModel.discardTemporaryCopy(of: url)

            DispatchQueue.main.async {
                guard let self = self else {
                    return
                }

                self.isInstalling = false
                self.statusText = ""
                self.refreshInstall()
                // The slots just changed on disk: read them again so the new
                // saves show without restarting the app. Only the imported
                // game's list and notice are touched.
                if self.selectedGame == game {
                    self.refreshSaves()
                } else {
                    self.saveFolders.removeValue(forKey: game)
                }

                if result == 0 {
                    if self.selectedGame == game {
                        self.notice("Saves restored.")
                    }
                } else {
                    self.errorMessage = failure.isEmpty ? "Installation failed." : failure
                }
            }
        }
    }

    private static func discardTemporaryCopy(of url: URL) {
        let temporary = FileManager.default.temporaryDirectory.standardizedFileURL.path
        let path = url.standardizedFileURL.path

        guard path != temporary, path.hasPrefix(temporary + "/") else {
            return
        }

        do {
            try FileManager.default.removeItem(at: url)
            LauncherLog.write("removed the picker's copy of \(url.lastPathComponent)")
        } catch {
            LauncherLog.write("could not remove the picker's copy of \(url.lastPathComponent): \(error.localizedDescription)")
        }
    }

    private func notice(_ text: String) {
        savesNotice = text
    }

    private static func languagePackSummary(language: Int) -> String {
        let names = LauncherModel.languageNames
        let name = names.indices.contains(language) ? names[language] : "ENGLISH"
        let bytes = launcher_language_pack_bytes(Int32(language))
        let largest = max(launcher_language_pack_largest(), bytes)

        let actual = String(format: "%.1f", Double(bytes) / 1_000_000)
        let full = String(format: "%.1f", Double(largest) / 1_000_000)

        var line = L.t("Text in the pack: {size} MB. A full language is about {full} MB.")
        line = line.replacingOccurrences(of: "{size}", with: actual)
        line = line.replacingOccurrences(of: "{full}", with: full)

        let share = largest > 0 ? Double(bytes) / Double(largest) : 0
        let verdict: String
        if share >= 0.75 {
            verdict = "Looks like a complete language pack."
        } else if share >= 0.35 {
            verdict = "Only part of a language pack: some text will stay English."
        } else {
            verdict = "Very little text in this pack: most of it will stay English."
        }

        return name + " — " + line + "\n" + L.t(verdict)
    }

    private func startProgressUpdates() {
        stopProgressUpdates()
        progressTimer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            guard let self = self else {
                return
            }
            self.progress = launcher_progress()
            let status = String(cString: launcher_status())
            if !status.isEmpty {
                self.statusText = status
            }
        }
    }

    private func stopProgressUpdates() {
        progressTimer?.invalidate()
        progressTimer = nil
    }

    // MARK: - Settings

    func makeRawOptions() -> LauncherOptions {
        return makeRawOptions(for: selectedGame)
    }

    func makeRawOptions(for game: FalloutGame) -> LauncherOptions {
        var raw = LauncherOptions()
        raw.width = Int32(min(max(width, 640), 4096))
        raw.height = Int32(min(max(height, 480), 4096))
        raw.scale_2x = 0
        raw.sound = sound ? 1 : 0
        raw.music = music ? 1 : 0
        raw.speech = speech ? 1 : 0
        // Clamped before conversion: Int32(NaN) traps.
        raw.master_volume = Int32(LauncherModel.clamped(masterVolume, 0, 100, fallback: 70).rounded())
        raw.music_volume = Int32(LauncherModel.clamped(musicVolume, 0, 100, fallback: 70).rounded())
        raw.sfx_volume = Int32(LauncherModel.clamped(sfxVolume, 0, 100, fallback: 70).rounded())
        raw.speech_volume = Int32(LauncherModel.clamped(speechVolume, 0, 100, fallback: 70).rounded())
        raw.subtitles = subtitles ? 1 : 0
        raw.always_run = alwaysRun ? 1 : 0
        raw.target_highlight = Int32(min(max(targetHighlight, 0), 2))
        raw.game_difficulty = Int32(min(max(gameDifficulty, 0), 2))
        raw.combat_difficulty = Int32(min(max(combatDifficulty, 0), 2))
        raw.language = Int32(min(max(language, 0), LauncherModel.languageNames.count - 1))
        raw.game = Int32(game == .fallout2 ? LAUNCHER_GAME_FALLOUT2 : LAUNCHER_GAME_FALLOUT1)
        return raw
    }

    private func persist() {
        saveSettings(for: selectedGame)
        defaults.set(selectedGame.rawValue, forKey: "launcher.game")
    }

    @discardableResult
    private func applyOptions() -> Bool {
        var raw = makeRawOptions()
        let result = launcher_write_options(installDirectory.path, &raw)

        if result == 0 {
            persist()
            refreshInstall()
            return true
        }

        let failure = String(cString: launcher_last_error())
        if !failure.isEmpty {
            errorMessage = failure
        }
        return false
    }

    /// A save on disk, as the launcher shows it.
    struct LauncherSave: Identifiable {
        /// Game plus slot: unique across both games, and canonical slots
        /// (SLOT01-SLOT10 only) make it unique within a game too.
        let id: String
        let game: FalloutGame
        /// The exact folder this save was read from; deletion removes this
        /// folder and no other.
        let folder: URL
        let slot: Int
        let name: String
        let detail: String
        let saved: String
        /// Play time when the save has one: absent rather than `0:00` for saves
        /// written before the game kept a time.
        let played: String?
        let level: Int
        let preview: URL?
        let modified: Date
        /// One of LAUNCHER_SAVE_*: the launcher's own three saves have their
        /// names and their slots, and every other save is the player's.
        let kind: Int
    }

    @Published var saves: [LauncherSave] = []

    /// The folder each game's saves were found in, kept once it is known: the
    /// search walks the game's data folder, and the folder does not move.
    private var saveFolders: [FalloutGame: URL] = [:]

    /// The folder the saves were looked in, shown while the list bedded in.
    @Published var savesFolder = ""

    /// The game whose saves are in the list. A list read for one game is
    /// never shown as the other's, however briefly.
    private var savesGame: FalloutGame?

    /// The save the launcher asked the engine to load, once Play is pressed.
    var launchSlot: Int?

    func refreshSaves() {
        if !isInstalling {
            LauncherModel.recoverInterruptedSaveImport(installDirectory: installDirectory)
        }
        let known = saveFolders[selectedGame].flatMap {
            LauncherModel.hasSlots(in: $0) ? $0 : nil
        }
        let folder = LauncherModel.saveFolder(installDirectory: installDirectory,
                                              game: selectedGame,
                                              known: known)
        if let folder = folder {
            saveFolders[selectedGame] = folder
        } else {
            saveFolders.removeValue(forKey: selectedGame)
        }

        let found = LauncherModel.readSaves(folder: folder, game: selectedGame)

        // A folder that cannot be listed for a moment is not an empty one: the
        // same game's list stands until it can be read again, and another
        // game's list is never left in its place.
        if found == nil && savesGame == selectedGame {
            return
        }

        saves = found ?? []
        savesGame = selectedGame

        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0].path
        savesFolder = "\(folder?.path.replacingOccurrences(of: documents, with: "") ?? "no SAVEGAME") · \(saves.count)"
    }

    /// Deletes exactly the folder the save was read from, for the game it
    /// belongs to — never a canonical name rebuilt against whichever game
    /// is selected now (M9).
    func delete(save: LauncherSave) {
        guard !isInstalling, LauncherModel.saveSlots.contains(save.slot) else {
            return
        }
        let folder = save.folder.standardizedFileURL
        let install = installDirectory(for: save.game).standardizedFileURL
        guard folder.lastPathComponent.uppercased() == String(format: "SLOT%02d", save.slot),
              folder.path.hasPrefix(install.path + "/") else {
            errorMessage = "The save could not be removed."
            return
        }

        do {
            try FileManager.default.removeItem(at: folder)
        } catch {
            errorMessage = "The save could not be removed."
            return
        }

        // The save is gone from the list at once, so the row does not show it
        // again if the folder cannot be read for a moment.
        saves = saves.filter { $0.id != save.id }
        if selectedGame == save.game {
            refreshSaves()
        }
    }

    /// Finishes or rolls back a save import the app stopped before it ended,
    /// through the core's journal-aware recovery. Called before save
    /// discovery, import, and backup so a surviving `.previous` copy is
    /// restored — never deleted while it is the only copy (H4).
    static func recoverInterruptedSaveImport(installDirectory: URL) {
        if launcher_recover_saves(installDirectory.path) != 0 {
            let message = String(cString: launcher_last_error())
            LauncherLog.write(message.isEmpty
                ? "could not recover an interrupted save import"
                : "could not recover an interrupted save import: \(message)")
        }
    }

    /// The folder the game writes its saves into. The game can leave an empty
    /// SAVEGAME behind and write its slots into another, so the folder holding
    /// slots is the one read.
    private static func saveFolder(installDirectory: URL,
                                   game: FalloutGame,
                                   known: URL?) -> URL? {
        if let known = known, FileManager.default.fileExists(atPath: known.path) {
            return known
        }

        let candidates = ["data/SAVEGAME", "SAVEGAME", "DATA/SAVEGAME", "data/savegame", "savegame"]
            .map { installDirectory.appendingPathComponent($0, isDirectory: true) }
            .filter { FileManager.default.fileExists(atPath: $0.path) }

        if let folder = candidates.first(where: { hasSlots(in: $0) }) {
            return folder
        }

        if let folder = folders(in: installDirectory, depth: 2).first(where: {
            $0.lastPathComponent.caseInsensitiveCompare("SAVEGAME") == .orderedSame
                && hasSlots(in: $0)
        }) {
            return folder
        }

        return candidates.first
    }

    private static func hasSlots(in folder: URL) -> Bool {
        let entries = try? FileManager.default.contentsOfDirectory(
            at: folder,
            includingPropertiesForKeys: nil,
            options: [.skipsHiddenFiles])

        return (entries ?? []).contains { LauncherModel.canonicalSlotNumber($0.lastPathComponent) != nil }
    }

    /// The folders inside one, down to a depth and no further: the game's data
    /// folder holds hundreds of files, and nothing below this holds saves.
    private static func folders(in directory: URL, depth: Int) -> [URL] {
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles],
            errorHandler: { _, _ in true }) else {
            return []
        }

        var result: [URL] = []
        for case let url as URL in enumerator {
            // A crafted data folder must not turn discovery into an
            // unbounded walk.
            if result.count >= 512 {
                break
            }
            let values = try? url.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey])
            guard values?.isDirectory == true, values?.isSymbolicLink != true else {
                continue
            }

            result.append(url)

            if enumerator.level >= depth {
                enumerator.skipDescendants()
            }
        }

        return result
    }

    /// How a save's own time is shown: the time first, then the date, each in
    /// the device's own order and its 12 or 24-hour setting, separated by a dot
    /// rather than a comma.
    private static let saveClock: DateFormatter = {
        let formatter = DateFormatter()
        formatter.dateStyle = .none
        formatter.timeStyle = .short
        return formatter
    }()

    private static let saveDay: DateFormatter = {
        let formatter = DateFormatter()
        formatter.dateStyle = .short
        formatter.timeStyle = .none
        return formatter
    }()

    /// The slots the game writes. A folder named for another number is not a
    /// save, and converting one the engine cannot hold would trap.
    private static let saveSlots = 1...10

    /// The slot a folder name means, or nil unless it is exactly the
    /// canonical SLOT01-SLOT10 (any case). SLOT1 and SLOT001 are not saves:
    /// accepting them gave several folders one identity and let deletion
    /// remove a different folder from the one shown (M9).
    static func canonicalSlotNumber(_ name: String) -> Int? {
        let upper = name.uppercased()
        guard upper.hasPrefix("SLOT"), upper.count == 6,
              let number = Int(upper.dropFirst(4)),
              saveSlots.contains(number),
              upper == String(format: "SLOT%02d", number) else {
            return nil
        }
        return number
    }

    private static func readSaves(folder: URL?, game: FalloutGame) -> [LauncherSave]? {
        guard let root = folder else {
            return []
        }

        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: root,
            includingPropertiesForKeys: [.contentModificationDateKey, .isDirectoryKey, .isSymbolicLinkKey],
            options: [.skipsHiddenFiles]) else {
            return nil
        }

        var result: [LauncherSave] = []
        var seenSlots: Set<Int> = []
        for entry in entries {
            // Ten canonical slots exist; nothing beyond them can be a save.
            if result.count >= saveSlots.count {
                break
            }
            guard let slot = LauncherModel.canonicalSlotNumber(entry.lastPathComponent),
                  !seenSlots.contains(slot) else {
                continue
            }
            let values = try? entry.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey])
            guard values?.isDirectory == true, values?.isSymbolicLink != true else {
                continue
            }

            // The file is what makes a slot a save. A header that cannot be
            // read for a moment is read again next time rather than dropped.
            guard let saveFile = LauncherModel.saveFile(in: entry) else {
                continue
            }
            seenSlots.insert(slot)

            let data = LauncherModel.readHead(of: saveFile, length: 91)

            // The character's name is written beside the save's; the player's own
            // name for the save wins, with the character's when it has none.
            let character = readString(data, at: 29, length: 32)
            let saveName = readString(data, at: 61, length: 30)
            let sidecar = readSidecar(entry)
            let modified = (try? entry.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? Date.distantPast

            // The file's own date, not the game's header dates, which read as
            // meaningless numbers.
            let saved = LauncherModel.saveClock.string(from: modified)
                + " • "
                + LauncherModel.saveDay.string(from: modified)

            // The game writes a PNG; the BMP an earlier build wrote is still
            // read. Decoding is bounded, downsampled, cached and off the
            // main thread in the view (M8); here only the URL is carried.
            let previewPNG = entry.appendingPathComponent("preview.png")
            let previewBMP = entry.appendingPathComponent("preview.bmp")
            let preview: URL?
            if FileManager.default.fileExists(atPath: previewPNG.path) {
                preview = previewPNG
            } else if FileManager.default.fileExists(atPath: previewBMP.path) {
                preview = previewBMP
            } else {
                preview = nil
            }

            result.append(LauncherSave(id: "\(game.rawValue)-\(slot)",
                                       game: game,
                                       folder: entry,
                                       slot: slot,
                                       name: saveName.isEmpty ? character : saveName,
                                       detail: character,
                                       saved: saved,
                                       played: sidecar.played,
                                       level: sidecar.level,
                                       preview: preview,
                                       modified: modified,
                                       kind: max(Int(launcher_save_slot_kind(Int32(slot))),
                                                 Int(launcher_save_kind(saveName)))))
        }

        return result.sorted { $0.modified > $1.modified }
    }

    /// SAVE.DAT in a slot folder, found without listing an unbounded
    /// directory: the usual names first, then a shallow scan capped at
    /// 1024 entries for an unusual case spelling.
    private static func saveFile(in folder: URL) -> URL? {
        for name in ["SAVE.DAT", "save.dat", "Save.dat"] {
            let candidate = folder.appendingPathComponent(name)
            if FileManager.default.fileExists(atPath: candidate.path) {
                return candidate
            }
        }
        guard let enumerator = FileManager.default.enumerator(
            at: folder,
            includingPropertiesForKeys: nil,
            options: [.skipsHiddenFiles, .skipsSubdirectoryDescendants],
            errorHandler: { _, _ in true }) else {
            return nil
        }
        var scanned = 0
        for case let url as URL in enumerator {
            scanned += 1
            if scanned > 1024 {
                break
            }
            if url.lastPathComponent.uppercased() == "SAVE.DAT" {
                return url
            }
        }
        return nil
    }

    /// The part of SAVE.DAT the launcher reads, rather than the whole save: a
    /// full save is megabytes the launcher never needs.
    private static func readHead(of file: URL, length: Int) -> Data {
        guard let handle = try? FileHandle(forReadingFrom: file) else {
            return Data()
        }
        defer { try? handle.close() }
        return (try? handle.read(upToCount: length)) ?? Data()
    }

    private static func readString(_ data: Data, at offset: Int, length: Int) -> String {
        guard offset >= 0, offset + length <= data.count else {
            return ""
        }

        let bytes = [UInt8](data[offset ..< offset + length])
        return String(decoding: bytes.prefix { $0 != 0 }, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// Sidecars already parsed, keyed by path and invalidated by size and
    /// modification date, so a foreground refresh does not re-read them.
    private static var sidecarCache: [String: (size: Int, modified: Date, played: String?, level: Int)] = [:]

    /// Time and level as the game wrote them. A save from before it kept them
    /// has neither, said by the time being absent rather than `0:00`. Only a
    /// bounded prefix is ever read: a crafted VaultOS.json cannot hang or
    /// exhaust the launcher on refresh (M8).
    private static func readSidecar(_ folder: URL) -> (played: String?, level: Int) {
        let file = folder.appendingPathComponent("VaultOS.json")
        let values = try? file.resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey, .isSymbolicLinkKey])
        guard values?.isSymbolicLink != true else {
            return (nil, 0)
        }
        let size = values?.fileSize ?? 0
        let modified = values?.contentModificationDate ?? Date.distantPast
        let cacheKey = file.path + "|" + LauncherLanguage.selected.rawValue
        if let cached = sidecarCache[cacheKey], cached.size == size, cached.modified == modified {
            return (cached.played, cached.level)
        }

        let limit = 64 * 1024
        let data = LauncherModel.readHead(of: file, length: limit)
        guard !data.isEmpty, let text = String(data: data, encoding: .utf8) else {
            return (nil, 0)
        }

        // Sane bounds: a crafted sidecar cannot print absurd values.
        let seconds = min(max(number(in: text, key: "playSeconds"), 0), 10 * 365 * 24 * 3600)
        let level = min(max(number(in: text, key: "level"), 0), 999)

        // Minutes alone until the first hour, then tenths of an hour: 20.6 HRS
        // at 37 minutes past the twentieth hour, never a rounded 21.
        let hours = seconds / 3600
        let minutes = seconds / 60 % 60
        let played: String
        if hours == 0 {
            played = "\(minutes) " + L.t("MIN")
        } else {
            let tenths = (seconds % 3600) * 10 / 3600
            played = String(format: "%d.%d ", hours, tenths) + L.t("HRS")
        }

        if sidecarCache.count >= 64 {
            sidecarCache.removeAll()
        }
        sidecarCache[cacheKey] = (size, modified, played, level)
        return (played, level)
    }

    private static func number(in text: String, key: String) -> Int {
        guard let anchor = text.range(of: "\"\(key)\"") else {
            return 0
        }

        var seenColon = false
        var digits = ""
        for character in text[anchor.upperBound...] {
            if !seenColon {
                if character == ":" {
                    seenColon = true
                } else if !character.isWhitespace {
                    return 0
                }
                continue
            }

            if character.isNumber {
                // More digits than any real value: stop rather than build
                // an unbounded string.
                if digits.count >= 12 {
                    break
                }
                digits.append(character)
            } else if !digits.isEmpty {
                break
            }
        }

        return Int(digits) ?? 0
    }

    @discardableResult
    func play(onPlay: () -> Void) -> Bool {
        return play(onPlay: onPlay, loadSlot: nil)
    }

    /// Starts the game if the options apply. The launcher music is stopped
    /// only once success is known (and resumed if applying fails), so a
    /// failed Play never leaves a silent launcher (L10). A second engine in
    /// one process is refused outright (H1).
    @discardableResult
    func play(onPlay: () -> Void, loadSlot: Int?) -> Bool {
        guard install.installed == 1, !isInstalling, !relaunchBlocked else {
            return false
        }
        if let loadSlot = loadSlot, !LauncherModel.saveSlots.contains(loadSlot) {
            return false
        }
        launchSlot = loadSlot
        importSummary = nil
        if applyOptions() {
            stopProgressUpdates()
            LauncherMusic.shared.stop()
            onPlay()
            return true
        }
        launchSlot = nil
        if !LauncherMusic.isMuted {
            LauncherMusic.shared.playIfAvailable()
        }
        return false
    }

    func dismissError() {
        errorMessage = nil
    }

    /// RESET ALL: every launcher setting for both games, as its warning
    /// promises — per-game options (difficulties and tutorial flags
    /// included, via optionNames), both games' control layouts in both
    /// profiles, launcher-music mute, the update-check opt-out/skip and
    /// the swipe hint. Game files and saves are untouched. The selected
    /// game itself is kept; its language returns to the device default
    /// through loadSettings' fallback.
    func resetEverything() {
        for game in FalloutGame.allCases {
            for name in LauncherModel.optionNames {
                defaults.removeObject(forKey: LauncherModel.optionKey(name, for: game))
            }
        }
        ControlLayout.resetEverything()
        LauncherMusic.isMuted = false
        defaults.removeObject(forKey: "launcher.updateCheckEnabled")
        defaults.removeObject(forKey: "launcher.updateSkipped")
        defaults.removeObject(forKey: "launcher.swipeHintShown")

        loadSettings(for: selectedGame)
        saveSettings(for: selectedGame)
    }

    /// Writes the launcher's own settings without touching the game's config,
    /// so a change survives quitting the app without pressing Play.
    func saveSettingsNow() {
        saveSettings(for: selectedGame)
        defaults.set(selectedGame.rawValue, forKey: "launcher.game")
    }
}
