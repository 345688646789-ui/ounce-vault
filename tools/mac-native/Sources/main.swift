//
//  main.swift — OunceVault MTP, native macOS companion (Swift / AppKit + WKWebView)
//
//  Build (done by build_and_install.sh):
//    swiftc -swift-version 5 -O -framework Cocoa -framework WebKit -o OunceVaultMTP Sources/main.swift
//
//  The window hosts the existing web UI (Resources/app/ui/index.html) served by the
//  bundled Python backend (Resources/app/app_server.py) on 127.0.0.1.
//  Finder / Desktop file drops are captured natively (real absolute paths) and handed
//  to the page through window.__ovNativeDrop(paths, x, y, forceDirectInstall).
//

import Cocoa
import WebKit
import Darwin

// MARK: - Small helpers

enum OVLog {
    static let supportDir: URL = {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Library/Application Support")
        let dir = base.appendingPathComponent("OunceVault MTP", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }()

    static let logURL = supportDir.appendingPathComponent("app.log")
    static let setupLogURL = supportDir.appendingPathComponent("setup.log")
    private static let lock = NSLock()

    private static let stamp: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "yyyy-MM-dd HH:mm:ss"
        return f
    }()

    static func write(_ message: String) {
        lock.lock()
        defer { lock.unlock() }
        let line = "\(stamp.string(from: Date())) [native] \(message)\n"
        guard let data = line.data(using: .utf8) else { return }
        if !FileManager.default.fileExists(atPath: logURL.path) {
            FileManager.default.createFile(atPath: logURL.path, contents: nil)
        }
        if let handle = try? FileHandle(forWritingTo: logURL) {
            _ = try? handle.seekToEnd()
            try? handle.write(contentsOf: data)
            try? handle.close()
        }
    }

    /// FileHandle opened for appending (created if missing).
    static func appendHandle(for url: URL) -> FileHandle? {
        if !FileManager.default.fileExists(atPath: url.path) {
            FileManager.default.createFile(atPath: url.path, contents: nil)
        }
        guard let h = try? FileHandle(forWritingTo: url) else { return nil }
        _ = try? h.seekToEnd()
        return h
    }
}

func ovEscapeHTML(_ s: String) -> String {
    return s.replacingOccurrences(of: "&", with: "&amp;")
        .replacingOccurrences(of: "<", with: "&lt;")
        .replacingOccurrences(of: ">", with: "&gt;")
        .replacingOccurrences(of: "\"", with: "&quot;")
}

/// JSON text safe to embed into JavaScript source.
func ovJSONLiteral(_ object: Any) -> String {
    guard JSONSerialization.isValidJSONObject(object),
          let data = try? JSONSerialization.data(withJSONObject: object, options: []),
          var s = String(data: data, encoding: .utf8) else { return "[]" }
    s = s.replacingOccurrences(of: "\u{2028}", with: "\\u2028")
    s = s.replacingOccurrences(of: "\u{2029}", with: "\\u2029")
    return s
}

func ovFormatCoord(_ v: CGFloat) -> String {
    if !v.isFinite { return "0" }
    return String(format: "%.1f", Double(v))
}

// MARK: - Finder drag & drop

protocol NativeDropDelegate: AnyObject {
    func nativeDrop(paths: [String], cssPoint: CGPoint, forceDirectInstall: Bool)
    func nativeDragState(active: Bool, cssPoint: CGPoint)
}

/// Reads file URLs from a dragging pasteboard.
func ovFilePaths(from pasteboard: NSPasteboard) -> [String] {
    let options: [NSPasteboard.ReadingOptionKey: Any] = [.urlReadingFileURLsOnly: true]
    var paths: [String] = []
    if let urls = pasteboard.readObjects(forClasses: [NSURL.self], options: options) as? [URL] {
        paths = urls.filter { $0.isFileURL }.map { $0.path }
    }
    if paths.isEmpty {
        // Legacy Finder type (list of POSIX paths).
        let legacy = NSPasteboard.PasteboardType("NSFilenamesPboardType")
        if let list = pasteboard.propertyList(forType: legacy) as? [String] {
            paths = list
        }
    }
    return paths
}

/// Transparent overlay placed above the WKWebView.
///
/// Why an overlay: on macOS the NSDraggingDestination methods of WKWebView are handled by
/// WebKit's internal content subview, so overriding draggingEntered/performDragOperation in a
/// WKWebView subclass does not receive Finder drops. The overlay returns itself from hitTest
/// only while a file drag from Finder is in progress (current event is a left-mouse drag and
/// the drag pasteboard holds file URLs); for every normal click, scroll or in-page drag it
/// returns nil, so the web UI stays fully interactive.
final class FileDropOverlayView: NSView {
    weak var dropDelegate: NativeDropDelegate?

    override var isFlipped: Bool { return false }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        registerForDraggedTypes([.fileURL, NSPasteboard.PasteboardType("NSFilenamesPboardType")])
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        registerForDraggedTypes([.fileURL, NSPasteboard.PasteboardType("NSFilenamesPboardType")])
    }

    private func isFinderFileDragInProgress() -> Bool {
        guard let event = window?.currentEvent ?? NSApp.currentEvent else { return false }
        guard event.type == .leftMouseDragged else { return false }
        let pb = NSPasteboard(name: .drag)
        if pb.availableType(from: [.fileURL]) != nil { return true }
        if pb.availableType(from: [NSPasteboard.PasteboardType("NSFilenamesPboardType")]) != nil { return true }
        return false
    }

    override func hitTest(_ point: NSPoint) -> NSView? {
        guard isFinderFileDragInProgress() else { return nil }
        guard let superview = self.superview else { return nil }
        let local = convert(point, from: superview)
        return bounds.contains(local) ? self : nil
    }

    /// draggingLocation is in window base coordinates; CSS coordinates are top-left based.
    private func cssPoint(for sender: NSDraggingInfo) -> CGPoint {
        let local = convert(sender.draggingLocation, from: nil)
        let y = isFlipped ? local.y : bounds.height - local.y
        return CGPoint(x: local.x, y: y)
    }

    private func accepts(_ sender: NSDraggingInfo) -> Bool {
        return !ovFilePaths(from: sender.draggingPasteboard).isEmpty
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard accepts(sender) else { return [] }
        dropDelegate?.nativeDragState(active: true, cssPoint: cssPoint(for: sender))
        return .copy
    }

    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard accepts(sender) else { return [] }
        dropDelegate?.nativeDragState(active: true, cssPoint: cssPoint(for: sender))
        return .copy
    }

    override func draggingExited(_ sender: NSDraggingInfo?) {
        dropDelegate?.nativeDragState(active: false, cssPoint: .zero)
    }

    override func prepareForDragOperation(_ sender: NSDraggingInfo) -> Bool {
        return accepts(sender)
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let paths = ovFilePaths(from: sender.draggingPasteboard)
        let pt = cssPoint(for: sender)
        dropDelegate?.nativeDragState(active: false, cssPoint: pt)
        guard !paths.isEmpty else { return false }
        dropDelegate?.nativeDrop(paths: paths, cssPoint: pt, forceDirectInstall: false)
        return true
    }

    override func concludeDragOperation(_ sender: NSDraggingInfo?) {
        dropDelegate?.nativeDragState(active: false, cssPoint: .zero)
    }
}

/// WKWebView subclass that also implements the NSDraggingDestination overrides, as a second
/// line of defence in case a WebKit version delivers drag messages to the web view itself.
final class NativeDropWebView: WKWebView {
    weak var dropDelegate: NativeDropDelegate?

    func enableFileDrops() {
        registerForDraggedTypes([.fileURL, NSPasteboard.PasteboardType("NSFilenamesPboardType")])
    }

    private func cssPoint(for sender: NSDraggingInfo) -> CGPoint {
        let local = convert(sender.draggingLocation, from: nil)
        let y = isFlipped ? local.y : bounds.height - local.y
        return CGPoint(x: local.x, y: y)
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        let paths = ovFilePaths(from: sender.draggingPasteboard)
        if paths.isEmpty { return super.draggingEntered(sender) }
        dropDelegate?.nativeDragState(active: true, cssPoint: cssPoint(for: sender))
        return .copy
    }

    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        let paths = ovFilePaths(from: sender.draggingPasteboard)
        if paths.isEmpty { return super.draggingUpdated(sender) }
        dropDelegate?.nativeDragState(active: true, cssPoint: cssPoint(for: sender))
        return .copy
    }

    override func draggingExited(_ sender: NSDraggingInfo?) {
        dropDelegate?.nativeDragState(active: false, cssPoint: .zero)
        super.draggingExited(sender)
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let paths = ovFilePaths(from: sender.draggingPasteboard)
        if paths.isEmpty { return super.performDragOperation(sender) }
        let pt = cssPoint(for: sender)
        dropDelegate?.nativeDragState(active: false, cssPoint: pt)
        dropDelegate?.nativeDrop(paths: paths, cssPoint: pt, forceDirectInstall: false)
        return true
    }
}

final class ContainerView: NSView {
    let webView: NativeDropWebView
    let overlay: FileDropOverlayView

    init(frame: NSRect, webView: NativeDropWebView) {
        self.webView = webView
        self.overlay = FileDropOverlayView(frame: NSRect(origin: .zero, size: frame.size))
        super.init(frame: frame)
        webView.frame = bounds
        webView.autoresizingMask = [.width, .height]
        overlay.frame = bounds
        overlay.autoresizingMask = [.width, .height]
        addSubview(webView)
        addSubview(overlay, positioned: .above, relativeTo: webView)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) is not supported")
    }
}

// MARK: - Python backend

final class BackendManager {
    enum BackendError: LocalizedError {
        case message(String)
        var errorDescription: String? {
            switch self {
            case .message(let m): return m
            }
        }
    }

    let appDir: URL
    let supportDir = OVLog.supportDir
    var venvDir: URL { return supportDir.appendingPathComponent(".venv", isDirectory: true) }
    var venvPython: URL { return venvDir.appendingPathComponent("bin/python") }

    private(set) var serverProcess: Process?
    private(set) var port: Int = 0
    private var stopping = false
    private let lock = NSLock()

    /// Called on the main thread if the server exits while the app is running.
    var onUnexpectedExit: ((Int32) -> Void)?

    init(appDir: URL) {
        self.appDir = appDir
    }

    static var childEnvironment: [String: String] {
        var env = ProcessInfo.processInfo.environment
        let basePath = "/opt/homebrew/bin:/usr/local/bin:/Library/Frameworks/Python.framework/Versions/Current/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        if let p = env["PATH"], !p.isEmpty {
            env["PATH"] = basePath + ":" + p
        } else {
            env["PATH"] = basePath
        }
        let libs = "/opt/homebrew/lib:/usr/local/lib:/opt/local/lib:/opt/homebrew/opt/libusb/lib:/usr/local/opt/libusb/lib"
        if let d = env["DYLD_FALLBACK_LIBRARY_PATH"], !d.isEmpty {
            env["DYLD_FALLBACK_LIBRARY_PATH"] = libs + ":" + d
        } else {
            env["DYLD_FALLBACK_LIBRARY_PATH"] = libs
        }
        env["PYTHONUNBUFFERED"] = "1"
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        return env
    }

    @discardableResult
    private func runSync(_ executable: String, _ arguments: [String], logTo url: URL?, cwd: URL? = nil) -> Int32 {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: executable)
        p.arguments = arguments
        p.environment = BackendManager.childEnvironment
        if let cwd = cwd { p.currentDirectoryURL = cwd }
        var handle: FileHandle? = nil
        if let url = url, let h = OVLog.appendHandle(for: url) {
            handle = h
            p.standardOutput = h
            p.standardError = h
        } else {
            p.standardOutput = FileHandle.nullDevice
            p.standardError = FileHandle.nullDevice
        }
        p.standardInput = FileHandle.nullDevice
        do {
            try p.run()
        } catch {
            OVLog.write("failed to run \(executable): \(error.localizedDescription)")
            try? handle?.close()
            return -1
        }
        p.waitUntilExit()
        try? handle?.close()
        return p.terminationStatus
    }

    private func findPython() -> String? {
        let candidates = [
            "/opt/homebrew/bin/python3",
            "/usr/local/bin/python3",
            "/Library/Frameworks/Python.framework/Versions/Current/bin/python3",
            "/usr/bin/python3",
        ]
        for c in candidates where FileManager.default.isExecutableFile(atPath: c) {
            let rc = runSync(c, ["-c", "import sys, venv; sys.exit(0 if sys.version_info >= (3, 8) else 1)"], logTo: nil)
            if rc == 0 { return c }
        }
        return nil
    }

    private func libusbPresent() -> Bool {
        let paths = [
            "/opt/homebrew/lib/libusb-1.0.dylib",
            "/usr/local/lib/libusb-1.0.dylib",
            "/opt/local/lib/libusb-1.0.dylib",
            "/opt/homebrew/opt/libusb/lib/libusb-1.0.dylib",
            "/usr/local/opt/libusb/lib/libusb-1.0.dylib",
        ]
        return paths.contains { FileManager.default.fileExists(atPath: $0) }
    }

    private func sha256OfFile(_ url: URL) -> String {
        // Use shasum to avoid a CryptoKit dependency on older toolchains.
        let pipe = Pipe()
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/shasum")
        p.arguments = ["-a", "256", url.path]
        p.standardOutput = pipe
        p.standardError = FileHandle.nullDevice
        do { try p.run() } catch { return "" }
        let data = ((try? pipe.fileHandleForReading.readToEnd()) ?? nil) ?? Data()
        p.waitUntilExit()
        let out = String(data: data, encoding: .utf8) ?? ""
        return out.split(separator: " ").first.map(String.init) ?? ""
    }

    /// Creates / updates the virtualenv in Application Support. Returns the python to run the server.
    func prepareEnvironment(status: @escaping (String) -> Void) throws -> String {
        let fm = FileManager.default
        guard fm.fileExists(atPath: appDir.appendingPathComponent("app_server.py").path),
              fm.fileExists(atPath: appDir.appendingPathComponent("ui/index.html").path) else {
            throw BackendError.message("Приложение повреждено: внутри OunceVault MTP.app не найдены файлы программы. Соберите его заново.")
        }

        let requirements = appDir.appendingPathComponent("requirements.txt")
        let stampFile = supportDir.appendingPathComponent("requirements.sha256")
        let reqHash = sha256OfFile(requirements)
        let oldHash = (try? String(contentsOf: stampFile, encoding: .utf8)) ?? ""

        var venvOK = fm.isExecutableFile(atPath: venvPython.path)
        if venvOK {
            venvOK = runSync(venvPython.path, ["-c", "import usb.core"], logTo: nil) == 0
        }
        if venvOK && !reqHash.isEmpty && oldHash.trimmingCharacters(in: .whitespacesAndNewlines) != reqHash {
            venvOK = false
        }

        if !venvOK {
            status("Первая настройка окружения...")
            guard let py = findPython() else {
                throw BackendError.message("Не найден Python 3. Установите его командой в Терминале: brew install python (или скачайте с python.org), затем снова откройте OunceVault MTP.")
            }
            OVLog.write("setup with python: \(py)")
            if !fm.isExecutableFile(atPath: venvPython.path) {
                try? fm.removeItem(at: venvDir)
                let rc = runSync(py, ["-m", "venv", venvDir.path], logTo: OVLog.setupLogURL)
                if rc != 0 {
                    throw BackendError.message("Не удалось создать окружение Python (код \(rc)). Подробности: \(OVLog.setupLogURL.path)")
                }
            }
            status("Первая настройка окружения: устанавливаю pyusb...")
            _ = runSync(venvPython.path, ["-m", "pip", "install", "--quiet", "--disable-pip-version-check", "--upgrade", "pip"], logTo: OVLog.setupLogURL)
            let rc = runSync(venvPython.path, ["-m", "pip", "install", "--quiet", "--disable-pip-version-check", "-r", requirements.path], logTo: OVLog.setupLogURL)
            if rc != 0 || runSync(venvPython.path, ["-c", "import usb.core"], logTo: nil) != 0 {
                throw BackendError.message("Не удалось установить pyusb (код \(rc)). Проверьте подключение к интернету и откройте приложение ещё раз. Подробности: \(OVLog.setupLogURL.path)")
            }
            try? reqHash.write(to: stampFile, atomically: true, encoding: .utf8)
            OVLog.write("setup done")
        }

        if !libusbPresent() {
            let brews = ["/opt/homebrew/bin/brew", "/usr/local/bin/brew"]
            if let brew = brews.first(where: { fm.isExecutableFile(atPath: $0) }) {
                status("Устанавливаю libusb через Homebrew...")
                OVLog.write("libusb missing -> brew install libusb")
                _ = runSync(brew, ["install", "libusb"], logTo: OVLog.setupLogURL)
            }
            if !libusbPresent() {
                OVLog.write("libusb still missing (USB access may fail)")
            }
        }
        return venvPython.path
    }

    // ---- stale servers from older launches -------------------------------------

    private final class JSONResultBox {
        private let lock = NSLock()
        private var stored: [String: Any]? = nil
        var value: [String: Any]? {
            get { lock.lock(); defer { lock.unlock() }; return stored }
            set { lock.lock(); stored = newValue; lock.unlock() }
        }
    }

    private func httpJSON(_ path: String, port: Int, method: String = "GET", timeout: TimeInterval = 1.5) -> [String: Any]? {
        guard let url = URL(string: "http://127.0.0.1:\(port)\(path)") else { return nil }
        var req = URLRequest(url: url)
        req.httpMethod = method
        req.timeoutInterval = timeout
        req.cachePolicy = .reloadIgnoringLocalCacheData
        if method == "POST" {
            req.httpBody = Data("{}".utf8)
            req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        }
        let sem = DispatchSemaphore(value: 0)
        let box = JSONResultBox()
        let task = URLSession.shared.dataTask(with: req) { data, response, _ in
            if let http = response as? HTTPURLResponse, http.statusCode == 200, let data = data,
               let obj = try? JSONSerialization.jsonObject(with: data, options: []) as? [String: Any] {
                box.value = obj
            }
            sem.signal()
        }
        task.resume()
        _ = sem.wait(timeout: .now() + timeout + 1.0)
        return box.value
    }

    private func isPortFree(_ port: Int) -> Bool {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { return false }
        defer { close(fd) }
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(port).bigEndian)
        addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))
        let rc = withUnsafePointer(to: &addr) { ptr -> Int32 in
            return ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                return Darwin.bind(fd, sa, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        return rc == 0
    }

    private func pickFreePort() -> Int {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { return 8765 }
        defer { close(fd) }
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))
        let bound = withUnsafePointer(to: &addr) { ptr -> Int32 in
            return ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                return Darwin.bind(fd, sa, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if bound != 0 { return 8765 }
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let got = withUnsafeMutablePointer(to: &addr) { ptr -> Int32 in
            return ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                return getsockname(fd, sa, &len)
            }
        }
        if got != 0 { return 8765 }
        return Int(UInt16(bigEndian: addr.sin_port))
    }

    /// Stops an OunceVault MTP server left over from the old browser launcher, so the USB
    /// device is not claimed by two processes.
    func stopStaleServers() {
        var candidates: [Int] = [8765]
        let portFile = supportDir.appendingPathComponent("server.port")
        if let s = try? String(contentsOf: portFile, encoding: .utf8), let p = Int(s.trimmingCharacters(in: .whitespacesAndNewlines)) {
            candidates.append(p)
        }
        for p in Set(candidates) {
            guard let info = httpJSON("/api/version", port: p), (info["app"] as? String) == "OunceVault MTP" else { continue }
            OVLog.write("stopping stale OunceVault MTP server on port \(p) (pid \(info["pid"] ?? "?"))")
            _ = httpJSON("/api/quit", port: p, method: "POST", timeout: 3)
            for _ in 0..<20 {
                if httpJSON("/api/version", port: p, timeout: 0.5) == nil { break }
                Thread.sleep(forTimeInterval: 0.2)
            }
            if let pid = info["pid"] as? Int, httpJSON("/api/version", port: p, timeout: 0.5) != nil {
                kill(pid_t(pid), SIGTERM)
                Thread.sleep(forTimeInterval: 0.5)
            }
        }
    }

    func releasePTPCamera() {
        _ = runSync("/usr/bin/killall", ["-9", "PTPCamera"], logTo: nil)
    }

    // ---- server ------------------------------------------------------------------

    func startServer(python: String) throws -> Int {
        var chosen = 8765
        if !isPortFree(chosen) { chosen = pickFreePort() }
        if chosen <= 0 { chosen = pickFreePort() }

        let p = Process()
        p.executableURL = URL(fileURLWithPath: python)
        p.arguments = ["-u", appDir.appendingPathComponent("app_server.py").path, "--port", String(chosen), "--no-browser"]
        p.environment = BackendManager.childEnvironment
        p.currentDirectoryURL = appDir
        if let h = OVLog.appendHandle(for: OVLog.logURL) {
            p.standardOutput = h
            p.standardError = h
        }
        p.standardInput = FileHandle.nullDevice
        p.terminationHandler = { [weak self] proc in
            guard let self = self else { return }
            self.lock.lock()
            let intentional = self.stopping
            self.lock.unlock()
            if intentional { return }
            let code = proc.terminationStatus
            OVLog.write("server exited unexpectedly with status \(code)")
            DispatchQueue.main.async { self.onUnexpectedExit?(code) }
        }
        try p.run()
        lock.lock()
        serverProcess = p
        stopping = false
        lock.unlock()
        port = chosen
        OVLog.write("started server pid \(p.processIdentifier) on port \(chosen)")
        return chosen
    }

    /// Polls /api/version until the server answers. Returns false on timeout or if the server died.
    func waitUntilReady(port: Int, timeout: TimeInterval) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if let info = httpJSON("/api/version", port: port, timeout: 1.0), (info["app"] as? String) == "OunceVault MTP" {
                return true
            }
            lock.lock()
            let proc = serverProcess
            lock.unlock()
            if let proc = proc, !proc.isRunning { return false }
            Thread.sleep(forTimeInterval: 0.2)
        }
        return false
    }

    func stopServer() {
        lock.lock()
        stopping = true
        let proc = serverProcess
        serverProcess = nil
        lock.unlock()
        guard let proc = proc, proc.isRunning else { return }
        OVLog.write("stopping server pid \(proc.processIdentifier)")
        if port > 0 {
            _ = httpJSON("/api/quit", port: port, method: "POST", timeout: 1.0)
        }
        for _ in 0..<15 {
            if !proc.isRunning { return }
            Thread.sleep(forTimeInterval: 0.1)
        }
        proc.terminate()
        for _ in 0..<10 {
            if !proc.isRunning { return }
            Thread.sleep(forTimeInterval: 0.1)
        }
        if proc.isRunning { kill(proc.processIdentifier, SIGKILL) }
    }
}

// MARK: - App delegate

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate, NativeDropDelegate {
    var window: NSWindow!
    var webView: NativeDropWebView!
    var overlay: FileDropOverlayView!
    var backend: BackendManager!

    private var uiLoaded = false
    private var pendingDockDrops: [[String]] = []
    private var pendingJS: [String] = []
    private var quitting = false

    // MARK: lifecycle

    func applicationWillFinishLaunching(_ notification: Notification) {
        buildMenu()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.regular)
        OVLog.write("--- native launch")

        let resources = Bundle.main.resourcePath ?? (Bundle.main.bundlePath + "/Contents/Resources")
        backend = BackendManager(appDir: URL(fileURLWithPath: resources).appendingPathComponent("app", isDirectory: true))
        backend.onUnexpectedExit = { [weak self] code in
            guard let self = self, !self.quitting else { return }
            self.uiLoaded = false
            self.showError("Фоновый сервер OunceVault MTP остановился (код \(code)).",
                           details: "Журнал: \(OVLog.logURL.path)")
        }

        let config = WKWebViewConfiguration()
        config.websiteDataStore = WKWebsiteDataStore.nonPersistent()
        let frame = NSRect(x: 0, y: 0, width: 1240, height: 800)
        webView = NativeDropWebView(frame: frame, configuration: config)
        webView.navigationDelegate = self
        webView.uiDelegate = self
        webView.dropDelegate = self
        webView.enableFileDrops()
        if #available(macOS 12.0, *) {
            webView.underPageBackgroundColor = NSColor(calibratedRed: 0.055, green: 0.078, blue: 0.063, alpha: 1)
        }

        let container = ContainerView(frame: frame, webView: webView)
        overlay = container.overlay
        overlay.dropDelegate = self

        window = NSWindow(contentRect: frame,
                          styleMask: [.titled, .closable, .miniaturizable, .resizable],
                          backing: .buffered,
                          defer: false)
        window.title = "OunceVault MTP"
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = NSColor(calibratedRed: 0.055, green: 0.078, blue: 0.063, alpha: 1)
        window.minSize = NSSize(width: 920, height: 600)
        window.contentView = container
        window.delegate = self
        window.isReleasedWhenClosed = false
        window.center()
        window.setFrameAutosaveName("OunceVaultMTPMainWindow")
        window.makeKeyAndOrderFront(nil)
        window.makeFirstResponder(webView)

        showLoading("Запуск OunceVault MTP...")
        activateApp()
        startBackend()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        return true
    }

    func applicationWillTerminate(_ notification: Notification) {
        quitting = true
        backend?.stopServer()
        OVLog.write("native exit")
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if !flag { window?.makeKeyAndOrderFront(nil) }
        return true
    }

    /// .nup dropped onto the Dock icon, or opened with "Open With".
    func application(_ application: NSApplication, open urls: [URL]) {
        let paths = urls.filter { $0.isFileURL }.map { $0.path }
        guard !paths.isEmpty else { return }
        window?.makeKeyAndOrderFront(nil)
        activateApp()
        let force = paths.contains { let l = $0.lowercased(); return l.hasSuffix(".nup") || l.hasSuffix(".nsp") || l.hasSuffix(".nsz") || l.hasSuffix(".xci") || l.hasSuffix(".xcz") }
        if uiLoaded {
            nativeDrop(paths: paths, cssPoint: CGPoint(x: -1, y: -1), forceDirectInstall: force)
        } else {
            pendingDockDrops.append(paths)
        }
    }

    private func activateApp() {
        if #available(macOS 14.0, *) {
            NSApp.activate()
        }
        // On macOS 12/13 a newly launched regular app is activated by the system itself.
    }

    // MARK: backend bootstrap

    private func startBackend() {
        let backend = self.backend!
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            do {
                backend.stopStaleServers()
                let python = try backend.prepareEnvironment { text in
                    DispatchQueue.main.async { self?.showLoading(text) }
                }
                backend.releasePTPCamera()
                DispatchQueue.main.async { self?.showLoading("Запуск OunceVault MTP...") }
                let port = try backend.startServer(python: python)
                let ready = backend.waitUntilReady(port: port, timeout: 40)
                DispatchQueue.main.async {
                    guard let self = self else { return }
                    if ready {
                        OVLog.write("server ready on port \(port)")
                        if let url = URL(string: "http://127.0.0.1:\(port)/") {
                            self.webView.load(URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData))
                        }
                    } else {
                        self.showError("OunceVault MTP не смог запуститься.", details: "Журнал: \(OVLog.logURL.path)")
                    }
                }
            } catch {
                let message = error.localizedDescription
                OVLog.write("backend error: \(message)")
                DispatchQueue.main.async { self?.showError(message, details: "") }
            }
        }
    }

    // MARK: screens

    private func pageShell(body: String) -> String {
        return """
        <!doctype html><html><head><meta charset="utf-8"><style>
        html,body{margin:0;height:100%;background:#0e1410;color:#F1F3E8;font-family:-apple-system,BlinkMacSystemFont,"Helvetica Neue",sans-serif;}
        .wrap{height:100%;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:18px;text-align:center;padding:0 40px;}
        .spinner{width:42px;height:42px;border-radius:50%;border:4px solid rgba(200,181,122,0.25);border-top-color:#c8b57a;animation:spin 0.9s linear infinite;}
        @keyframes spin{to{transform:rotate(360deg);}}
        .title{font-size:20px;font-weight:700;}
        .status{font-size:14px;color:#b9c2ad;}
        .details{font-size:12px;color:#8b9584;white-space:pre-wrap;max-width:720px;}
        .err{color:#e7a08c;}
        </style></head><body><div class="wrap">\(body)</div></body></html>
        """
    }

    func showLoading(_ text: String) {
        uiLoaded = false
        let body = "<div class=\"spinner\"></div><div class=\"title\">OunceVault MTP</div><div class=\"status\" id=\"s\">\(ovEscapeHTML(text))</div>"
        webView.loadHTMLString(pageShell(body: body), baseURL: nil)
    }

    func showError(_ text: String, details: String) {
        uiLoaded = false
        var body = "<div class=\"title err\">Не удалось запустить OunceVault MTP</div><div class=\"status\">\(ovEscapeHTML(text))</div>"
        if !details.isEmpty {
            body += "<div class=\"details\">\(ovEscapeHTML(details))</div>"
        }
        webView.loadHTMLString(pageShell(body: body), baseURL: nil)
    }

    // MARK: navigation

    private func isLocal(_ url: URL?) -> Bool {
        guard let url = url else { return false }
        if url.isFileURL || url.absoluteString == "about:blank" { return true }
        let host = url.host?.lowercased() ?? ""
        return host == "127.0.0.1" || host == "localhost" || host == "::1"
    }

    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        let url = navigationAction.request.url
        if isLocal(url) || url?.scheme == "about" || url?.scheme == "data" {
            decisionHandler(.allow)
            return
        }
        if let url = url, let scheme = url.scheme?.lowercased(), ["http", "https", "mailto"].contains(scheme) {
            NSWorkspace.shared.open(url)
        }
        decisionHandler(.cancel)
    }

    // JavaScript dialogs: without these WKUIDelegate methods WKWebView makes
    // confirm() return false and prompt() return nil without showing anything.
    func webView(_ webView: WKWebView, runJavaScriptAlertPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping () -> Void) {
        let alert = NSAlert()
        alert.messageText = "OunceVault MTP"
        alert.informativeText = message
        alert.addButton(withTitle: "OK")
        if let window = webView.window {
            alert.beginSheetModal(for: window) { _ in completionHandler() }
        } else {
            alert.runModal()
            completionHandler()
        }
    }

    func webView(_ webView: WKWebView, runJavaScriptConfirmPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
        let alert = NSAlert()
        alert.messageText = "OunceVault MTP"
        alert.informativeText = message
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Отмена")
        if let window = webView.window {
            alert.beginSheetModal(for: window) { response in completionHandler(response == .alertFirstButtonReturn) }
        } else {
            completionHandler(alert.runModal() == .alertFirstButtonReturn)
        }
    }

    func webView(_ webView: WKWebView, runJavaScriptTextInputPanelWithPrompt prompt: String,
                 defaultText: String?, initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (String?) -> Void) {
        let alert = NSAlert()
        alert.messageText = "OunceVault MTP"
        alert.informativeText = prompt
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Отмена")
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 280, height: 24))
        field.stringValue = defaultText ?? ""
        alert.accessoryView = field
        alert.window.initialFirstResponder = field
        let finish: (NSApplication.ModalResponse) -> Void = { response in
            completionHandler(response == .alertFirstButtonReturn ? field.stringValue : nil)
        }
        if let window = webView.window {
            alert.beginSheetModal(for: window, completionHandler: finish)
        } else {
            finish(alert.runModal())
        }
    }

    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration,
                 for navigationAction: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        if let url = navigationAction.request.url {
            if isLocal(url) {
                webView.load(URLRequest(url: url))
            } else {
                NSWorkspace.shared.open(url)
            }
        }
        return nil
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        guard let url = webView.url, isLocal(url), url.scheme?.lowercased() == "http" else { return }
        uiLoaded = true
        let queued = pendingJS
        pendingJS.removeAll()
        for js in queued { webView.evaluateJavaScript(js, completionHandler: nil) }
        let drops = pendingDockDrops
        pendingDockDrops.removeAll()
        for paths in drops {
            let force = paths.contains { let l = $0.lowercased(); return l.hasSuffix(".nup") || l.hasSuffix(".nsp") || l.hasSuffix(".nsz") || l.hasSuffix(".xci") || l.hasSuffix(".xcz") }
            nativeDrop(paths: paths, cssPoint: CGPoint(x: -1, y: -1), forceDirectInstall: force)
        }
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        let nsError = error as NSError
        if nsError.code == NSURLErrorCancelled { return }
        OVLog.write("navigation failed: \(nsError.localizedDescription)")
    }

    // MARK: native drops -> JavaScript

    private func runJS(_ js: String) {
        if uiLoaded {
            webView.evaluateJavaScript(js, completionHandler: nil)
        } else {
            pendingJS.append(js)
        }
    }

    func nativeDrop(paths: [String], cssPoint: CGPoint, forceDirectInstall: Bool) {
        let json = ovJSONLiteral(paths)
        let js = "window.__ovNativeDrop && window.__ovNativeDrop(\(json), \(ovFormatCoord(cssPoint.x)), \(ovFormatCoord(cssPoint.y)), \(forceDirectInstall ? "true" : "false"));"
        OVLog.write("native drop: \(paths.count) item(s), forceDirect=\(forceDirectInstall)")
        runJS(js)
    }

    func nativeDragState(active: Bool, cssPoint: CGPoint) {
        let js = "window.__ovNativeDragState && window.__ovNativeDragState(\(active ? "true" : "false"), \(ovFormatCoord(cssPoint.x)), \(ovFormatCoord(cssPoint.y)));"
        runJS(js)
    }

    // MARK: menu actions

    @objc func reloadPage(_ sender: Any?) {
        if uiLoaded {
            webView.reload()
        } else if backend != nil && backend.port > 0, let url = URL(string: "http://127.0.0.1:\(backend.port)/") {
            webView.load(URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData))
        }
    }

    @objc func showLog(_ sender: Any?) {
        NSWorkspace.shared.activateFileViewerSelecting([OVLog.logURL])
    }

    private func buildMenu() {
        let mainMenu = NSMenu()

        // App menu
        let appItem = NSMenuItem()
        mainMenu.addItem(appItem)
        let appMenu = NSMenu(title: "OunceVault MTP")
        appItem.submenu = appMenu
        appMenu.addItem(withTitle: "About OunceVault MTP", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        appMenu.addItem(NSMenuItem.separator())
        appMenu.addItem(withTitle: "Hide OunceVault MTP", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let hideOthers = appMenu.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        hideOthers.keyEquivalentModifierMask = [.command, .option]
        appMenu.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        appMenu.addItem(NSMenuItem.separator())
        appMenu.addItem(withTitle: "Quit OunceVault MTP", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")

        // Edit menu (so Cmd+C / Cmd+V / Cmd+A / undo work inside the web view)
        let editItem = NSMenuItem()
        mainMenu.addItem(editItem)
        let editMenu = NSMenu(title: "Edit")
        editItem.submenu = editMenu
        editMenu.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
        let redo = editMenu.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "z")
        redo.keyEquivalentModifierMask = [.command, .shift]
        editMenu.addItem(NSMenuItem.separator())
        editMenu.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        editMenu.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        editMenu.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        editMenu.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")

        // Window menu
        let windowItem = NSMenuItem()
        mainMenu.addItem(windowItem)
        let windowMenu = NSMenu(title: "Window")
        windowItem.submenu = windowMenu
        windowMenu.addItem(withTitle: "Minimize", action: #selector(NSWindow.miniaturize(_:)), keyEquivalent: "m")
        windowMenu.addItem(withTitle: "Zoom", action: #selector(NSWindow.zoom(_:)), keyEquivalent: "")
        let reload = windowMenu.addItem(withTitle: "Reload", action: #selector(AppDelegate.reloadPage(_:)), keyEquivalent: "r")
        reload.target = self
        let logItem = windowMenu.addItem(withTitle: "Show Log in Finder", action: #selector(AppDelegate.showLog(_:)), keyEquivalent: "")
        logItem.target = self
        windowMenu.addItem(NSMenuItem.separator())
        windowMenu.addItem(withTitle: "Close", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")

        NSApp.mainMenu = mainMenu
        NSApp.windowsMenu = windowMenu
    }
}

// MARK: - Entry point

let ovApplication = NSApplication.shared
let ovDelegate = AppDelegate()
ovApplication.delegate = ovDelegate
ovApplication.setActivationPolicy(.regular)
ovApplication.run()
