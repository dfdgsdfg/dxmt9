#!/usr/bin/env python3
"""macOS Desktop-1 Space exit and Wine window foreground controller.

Spawns a single native Swift helper (AppKit + CoreGraphics + ApplicationServices)
for the lifetime of an experiment run so the harness does not shell out to Swift
repeatedly during benchmark execution. Helper failures are recorded in the
returned summary and never abort the experiment.
"""
from __future__ import annotations

import json
import plistlib
import queue
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping, Sequence

FOREGROUND_ENV = "DXMT9_EXPERIMENT_FOREGROUND"
RESTORE_FOCUS_ENV = "DXMT9_EXPERIMENT_RESTORE_FOCUS"
DEFAULT_HOTKEYS_PLIST = (
    Path.home() / "Library" / "Preferences" / "com.apple.symbolichotkeys.plist"
)

_TRUE_TOKENS = {"on", "1", "true", "yes"}
_FALSE_TOKENS = {"off", "0", "false", "no"}

_SWIFT_WATCHER_SCRIPT = r"""
import AppKit
import ApplicationServices
import CoreGraphics
import Darwin
import Foundation

struct HotkeySpec: Decodable {
    let keycode: Int
    let modifiers: Int
}

struct HotkeysConfig: Decodable {
    let desktop_1: HotkeySpec?
    let move_left: HotkeySpec?
}

struct WatcherConfig: Decodable {
    let expected_title: String
    let restore_focus: Bool
    let hotkeys: HotkeysConfig
    let poll_fast_sec: Double
    let poll_steady_sec: Double
}

struct CandidateWindow {
    let pid: pid_t
    let windowId: Int
    let owner: String
    let title: String
    let layer: Int
    let area: Double
    let onscreen: Bool
    let titleMatch: Bool
    let pgidMatch: Bool

    var key: String { "\(pid):\(windowId)" }
}

func emit(_ payload: [String: Any]) {
    guard JSONSerialization.isValidJSONObject(payload),
          let data = try? JSONSerialization.data(withJSONObject: payload, options: []),
          let line = String(data: data, encoding: .utf8) else {
        return
    }
    print(line)
    fflush(stdout)
}

func parseConfig() -> WatcherConfig {
    guard CommandLine.arguments.count >= 2,
          let data = CommandLine.arguments[1].data(using: .utf8),
          let cfg = try? JSONDecoder().decode(WatcherConfig.self, from: data) else {
        emit(["event": "error", "stage": "config", "message": "invalid watcher JSON config"])
        exit(2)
    }
    return cfg
}

func allWindows(onscreenOnly: Bool) -> [[String: Any]] {
    let scope: CGWindowListOption = onscreenOnly ? .optionOnScreenOnly : .optionAll
    let raw = CGWindowListCopyWindowInfo([scope, .excludeDesktopElements], kCGNullWindowID)
    return (raw as? [[String: Any]]) ?? []
}

func pidSetFromAllWindows() -> Set<pid_t> {
    var result = Set<pid_t>()
    for w in allWindows(onscreenOnly: false) {
        if let pid = w[kCGWindowOwnerPID as String] as? Int32, pid > 0 {
            result.insert(pid)
        } else if let pid = w[kCGWindowOwnerPID as String] as? NSNumber, pid.int32Value > 0 {
            result.insert(pid.int32Value)
        }
    }
    return result
}

func windowPid(_ w: [String: Any]) -> pid_t {
    if let pid = w[kCGWindowOwnerPID as String] as? Int32 { return pid }
    if let pid = w[kCGWindowOwnerPID as String] as? NSNumber { return pid.int32Value }
    return 0
}

func windowNumber(_ w: [String: Any]) -> Int {
    if let num = w[kCGWindowNumber as String] as? Int { return num }
    if let num = w[kCGWindowNumber as String] as? NSNumber { return num.intValue }
    return 0
}

func windowLayer(_ w: [String: Any]) -> Int {
    if let layer = w[kCGWindowLayer as String] as? Int { return layer }
    if let layer = w[kCGWindowLayer as String] as? NSNumber { return layer.intValue }
    return 0
}

func windowBounds(_ w: [String: Any]) -> (width: Double, height: Double) {
    let bounds = (w[kCGWindowBounds as String] as? [String: Any]) ?? [:]
    let width = (bounds["Width"] as? Double) ?? (bounds["Width"] as? NSNumber)?.doubleValue ?? 0
    let height = (bounds["Height"] as? Double) ?? (bounds["Height"] as? NSNumber)?.doubleValue ?? 0
    return (width, height)
}

func isWindowOnScreen(windowId: Int) -> Bool {
    for w in allWindows(onscreenOnly: true) {
        if windowNumber(w) == windowId {
            return true
        }
    }
    return false
}

func isPidLargeWindowOnScreen(pid: pid_t, minSize: Double = 300.0) -> Bool {
    for w in allWindows(onscreenOnly: true) {
        if windowPid(w) != pid { continue }
        let (width, height) = windowBounds(w)
        if width >= minSize && height >= minSize && windowLayer(w) >= 0 {
            return true
        }
    }
    return false
}

func axBoolAttribute(_ element: AXUIElement, _ attribute: String) -> Bool {
    var value: CFTypeRef?
    let err = AXUIElementCopyAttributeValue(element, attribute as CFString, &value)
    guard err == .success, let value = value else { return false }
    if CFGetTypeID(value) == CFBooleanGetTypeID() {
        return CFBooleanGetValue((value as! CFBoolean))
    }
    if let num = value as? NSNumber {
        return num.boolValue
    }
    return false
}

func axStringAttribute(_ element: AXUIElement, _ attribute: String) -> String {
    var value: CFTypeRef?
    let err = AXUIElementCopyAttributeValue(element, attribute as CFString, &value)
    guard err == .success, let value = value else { return "" }
    return (value as? String) ?? ""
}

func axSizeArea(_ element: AXUIElement) -> Double {
    var value: CFTypeRef?
    let err = AXUIElementCopyAttributeValue(element, kAXSizeAttribute as CFString, &value)
    guard err == .success, let value = value,
          CFGetTypeID(value) == AXValueGetTypeID() else {
        return 0
    }
    var size = CGSize.zero
    if AXValueGetValue((value as! AXValue), .cgSize, &size) {
        return max(0, Double(size.width)) * max(0, Double(size.height))
    }
    return 0
}

func axWindows(for appElement: AXUIElement) -> [AXUIElement] {
    var value: CFTypeRef?
    let err = AXUIElementCopyAttributeValue(appElement, kAXWindowsAttribute as CFString, &value)
    guard err == .success, let arr = value as? [AXUIElement] else {
        return []
    }
    return arr
}

func isAppFullscreen(pid: pid_t) -> Bool {
    guard pid > 0 else { return false }
    let appElement = AXUIElementCreateApplication(pid)
    var focused: CFTypeRef?
    if AXUIElementCopyAttributeValue(appElement, kAXFocusedWindowAttribute as CFString, &focused) == .success,
       let focused = focused,
       CFGetTypeID(focused) == AXUIElementGetTypeID() {
        if axBoolAttribute((focused as! AXUIElement), "AXFullScreen") {
            return true
        }
    }
    for win in axWindows(for: appElement) {
        if axBoolAttribute(win, "AXFullScreen") {
            return true
        }
    }
    return false
}

func pumpRunLoop(_ seconds: Double) {
    let deadline = Date(timeIntervalSinceNow: max(0.0, seconds))
    while true {
        let remaining = deadline.timeIntervalSinceNow
        if remaining <= 0.0 {
            break
        }
        _ = RunLoop.main.run(mode: .default, before: deadline)
        let after = deadline.timeIntervalSinceNow
        if after > 0.0 {
            usleep(useconds_t(min(after, 0.02) * 1_000_000.0))
        }
    }
}

func postHotkey(_ spec: HotkeySpec) -> Bool {
    guard let source = CGEventSource(stateID: .hidSystemState),
          let down = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(spec.keycode), keyDown: true),
          let up = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(spec.keycode), keyDown: false) else {
        return false
    }
    let modifierMask: UInt64 = 0x9e0000
    let flags = CGEventFlags(rawValue: UInt64(spec.modifiers) & modifierMask)
    down.flags = flags
    up.flags = flags
    down.post(tap: .cghidEventTap)
    usleep(40_000)
    up.post(tap: .cghidEventTap)
    return true
}

func switchSpaceTowardDesktop1(hotkeys: HotkeysConfig, stillStuck: () -> Bool) -> (method: String, steps: Int, left: Bool) {
    if let d1 = hotkeys.desktop_1 {
        if postHotkey(d1) {
            pumpRunLoop(0.45)
            if !stillStuck() {
                return ("hotkey_desktop_1", 1, true)
            }
        }
    }
    if let left = hotkeys.move_left {
        var steps = 0
        for _ in 0..<3 {
            if !postHotkey(left) {
                break
            }
            steps += 1
            pumpRunLoop(0.45)
            if !stillStuck() {
                return ("hotkey_move_left", steps, true)
            }
        }
        return ("hotkey_move_left", steps, !stillStuck())
    }
    return (hotkeys.desktop_1 != nil ? "hotkey_desktop_1" : "none", hotkeys.desktop_1 != nil ? 1 : 0, !stillStuck())
}

func findBestCandidate(
    expectedTitleLower: String,
    targetPgid: pid_t,
    preexistingPids: Set<pid_t>
) -> CandidateWindow? {
    var candidates: [CandidateWindow] = []
    for w in allWindows(onscreenOnly: false) {
        let pid = windowPid(w)
        if pid <= 0 { continue }
        let layer = windowLayer(w)
        if layer < 0 { continue }
        let (width, height) = windowBounds(w)
        if width < 64.0 || height < 64.0 { continue }
        let owner = (w[kCGWindowOwnerName as String] as? String) ?? ""
        let title = (w[kCGWindowName as String] as? String) ?? ""
        let ownerLower = owner.lowercased()
        let haystackLower = (owner + " " + title).lowercased()
        let titleMatch = !expectedTitleLower.isEmpty && haystackLower.contains(expectedTitleLower)
        let pgidMatch = (targetPgid > 0 && getpgid(pid) == targetPgid)
        let fallbackMatch = (
            !preexistingPids.contains(pid) &&
            (ownerLower.contains("wine") || ownerLower.contains("crossover")) &&
            (expectedTitleLower.isEmpty || titleMatch)
        )
        guard pgidMatch || fallbackMatch else { continue }
        let winId = windowNumber(w)
        if winId <= 0 { continue }
        let onscreen = (w[kCGWindowIsOnscreen as String] as? Bool) ??
            ((w[kCGWindowIsOnscreen as String] as? NSNumber)?.boolValue ?? false)
        candidates.append(CandidateWindow(
            pid: pid,
            windowId: winId,
            owner: owner,
            title: title,
            layer: layer,
            area: width * height,
            onscreen: onscreen,
            titleMatch: titleMatch,
            pgidMatch: pgidMatch
        ))
    }
    candidates.sort { lhs, rhs in
        if lhs.titleMatch != rhs.titleMatch { return lhs.titleMatch && !rhs.titleMatch }
        if lhs.area != rhs.area { return lhs.area > rhs.area }
        return lhs.layer > rhs.layer
    }
    return candidates.first
}

func raiseBestAXWindow(pid: pid_t, expectedTitleLower: String) -> Bool {
    let appElement = AXUIElementCreateApplication(pid)
    _ = AXUIElementSetAttributeValue(appElement, kAXFrontmostAttribute as CFString, kCFBooleanTrue)
    let windows = axWindows(for: appElement)
    guard !windows.isEmpty else { return false }
    var bestWindow = windows[0]
    var bestTitleMatch = false
    var bestArea = -1.0
    for win in windows {
        let title = axStringAttribute(win, kAXTitleAttribute).lowercased()
        let titleMatch = !expectedTitleLower.isEmpty && title.contains(expectedTitleLower)
        let area = axSizeArea(win)
        if (titleMatch && !bestTitleMatch) || (titleMatch == bestTitleMatch && area > bestArea) {
            bestWindow = win
            bestTitleMatch = titleMatch
            bestArea = area
        }
    }
    _ = AXUIElementSetAttributeValue(bestWindow, kAXMainAttribute as CFString, kCFBooleanTrue)
    _ = AXUIElementSetAttributeValue(bestWindow, kAXFocusedAttribute as CFString, kCFBooleanTrue)
    return AXUIElementPerformAction(bestWindow, kAXRaiseAction as CFString) == .success
}

func activateCandidate(
    _ candidate: CandidateWindow,
    expectedTitleLower: String,
    hotkeys: HotkeysConfig
) -> (ok: Bool, onscreen: Bool, frontmost: Bool, attempts: Int, spaceMethod: String, spaceSteps: Int) {
    var attempts = 0
    var spaceMethod = "none"
    var spaceSteps = 0
    var onscreen = isWindowOnScreen(windowId: candidate.windowId)
    var frontmost = (NSWorkspace.shared.frontmostApplication?.processIdentifier == candidate.pid)
    var triedSpaceSwitch = false

    for _ in 0..<4 {
        attempts += 1
        if let app = NSRunningApplication(processIdentifier: candidate.pid), !app.isTerminated {
            _ = app.activate(options: [.activateAllWindows])
        }
        _ = raiseBestAXWindow(pid: candidate.pid, expectedTitleLower: expectedTitleLower)
        pumpRunLoop(0.25)
        onscreen = isWindowOnScreen(windowId: candidate.windowId)
        frontmost = (NSWorkspace.shared.frontmostApplication?.processIdentifier == candidate.pid)
        if onscreen && frontmost {
            return (true, onscreen, frontmost, attempts, spaceMethod, spaceSteps)
        }
        if !onscreen && !triedSpaceSwitch {
            triedSpaceSwitch = true
            let sw = switchSpaceTowardDesktop1(hotkeys: hotkeys) {
                !isWindowOnScreen(windowId: candidate.windowId)
            }
            spaceMethod = sw.method
            spaceSteps = sw.steps
            if let app = NSRunningApplication(processIdentifier: candidate.pid), !app.isTerminated {
                _ = app.activate(options: [.activateAllWindows])
            }
            _ = raiseBestAXWindow(pid: candidate.pid, expectedTitleLower: expectedTitleLower)
            pumpRunLoop(0.25)
            onscreen = isWindowOnScreen(windowId: candidate.windowId)
            frontmost = (NSWorkspace.shared.frontmostApplication?.processIdentifier == candidate.pid)
            if onscreen && frontmost {
                return (true, onscreen, frontmost, attempts, spaceMethod, spaceSteps)
            }
        }
    }
    return (onscreen, onscreen, frontmost, attempts, spaceMethod, spaceSteps)
}

final class CommandQueue {
    private let lock = NSLock()
    private var commands: [String] = []
    private var closed = false

    func push(_ line: String) {
        lock.lock()
        commands.append(line)
        lock.unlock()
    }

    func close() {
        lock.lock()
        closed = true
        lock.unlock()
    }

    func popAll() -> (items: [String], closed: Bool) {
        lock.lock()
        let items = commands
        commands.removeAll(keepingCapacity: true)
        let isClosed = closed
        lock.unlock()
        return (items, isClosed)
    }
}

let cfg = parseConfig()
let expectedTitleLower = cfg.expected_title.lowercased()
let axTrusted = AXIsProcessTrusted()
let prevApp = NSWorkspace.shared.frontmostApplication
let prevPid = prevApp?.processIdentifier ?? 0
let prevName = prevApp?.localizedName ?? ""
let prevBundleId = prevApp?.bundleIdentifier ?? ""
let preexistingPids = pidSetFromAllWindows()
let prevFullscreen = (prevPid > 0) && isAppFullscreen(pid: prevPid)

var didSwitchFocus = false
var leftFullscreenSpace = false
var preSpaceMethod = "none"
var preSpaceSteps = 0

if prevFullscreen && axTrusted {
    if let finder = NSRunningApplication.runningApplications(withBundleIdentifier: "com.apple.finder").first {
        _ = finder.activate(options: [.activateAllWindows])
        didSwitchFocus = true
        preSpaceMethod = "activate_finder"
        pumpRunLoop(0.30)
    }
    let stillFullscreenOnscreen = isPidLargeWindowOnScreen(pid: prevPid) && isAppFullscreen(pid: prevPid)
    if !stillFullscreenOnscreen {
        leftFullscreenSpace = true
    } else {
        let sw = switchSpaceTowardDesktop1(hotkeys: cfg.hotkeys) {
            isPidLargeWindowOnScreen(pid: prevPid) && isAppFullscreen(pid: prevPid)
        }
        preSpaceMethod = sw.method
        preSpaceSteps = sw.steps
        leftFullscreenSpace = sw.left
        if sw.steps > 0 {
            didSwitchFocus = true
        }
    }
}

emit([
    "event": "ready",
    "ax_trusted": axTrusted,
    "prev_pid": Int(prevPid),
    "prev_app": prevName,
    "prev_bundle_id": prevBundleId,
    "prev_fullscreen": prevFullscreen,
    "left_fullscreen_space": leftFullscreenSpace,
    "space_switch_method": preSpaceMethod,
    "space_switch_steps": preSpaceSteps,
    "desktop_1_hotkey": cfg.hotkeys.desktop_1 != nil,
    "move_left_hotkey": cfg.hotkeys.move_left != nil,
])

let cmdQueue = CommandQueue()
let readerThread = Thread {
    while let line = readLine(strippingNewline: true) {
        cmdQueue.push(line)
    }
    cmdQueue.close()
}
readerThread.qualityOfService = .utility
readerThread.start()

var targetPgid: pid_t = 0
var handledWindows = Set<String>()
var ensureDeadline: Date? = nil
var shouldStop = false
var shouldRestore = cfg.restore_focus
var activationCount = 0

let pollFast = max(0.05, cfg.poll_fast_sec)
let pollSteady = max(pollFast, cfg.poll_steady_sec)
var lastScanTime = Date.distantPast

while !shouldStop {
    let batch = cmdQueue.popAll()
    for raw in batch.items {
        let line = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if line.hasPrefix("attach ") {
            let arg = String(line.dropFirst("attach ".count)).trimmingCharacters(in: .whitespaces)
            if let parsed = Int32(arg), parsed > 0 {
                targetPgid = parsed
                lastScanTime = Date.distantPast
            }
        } else if line.hasPrefix("ensure") {
            let parts = line.split(separator: " ")
            let timeoutSec = parts.count >= 2 ? (Double(parts[1]) ?? 3.0) : 3.0
            ensureDeadline = Date(timeIntervalSinceNow: max(0.1, timeoutSec))
            lastScanTime = Date.distantPast
        } else if line == "stop_no_restore" {
            shouldRestore = false
            shouldStop = true
            break
        } else if line == "stop" {
            shouldStop = true
            break
        }
    }
    if shouldStop { break }
    if batch.closed && ensureDeadline == nil {
        shouldStop = true
        break
    }

    let now = Date()
    let activeInterval = (handledWindows.isEmpty || ensureDeadline != nil) ? pollFast : pollSteady
    if now.timeIntervalSince(lastScanTime) >= activeInterval {
        lastScanTime = now
        if let candidate = findBestCandidate(
            expectedTitleLower: expectedTitleLower,
            targetPgid: targetPgid,
            preexistingPids: preexistingPids
        ) {
            let needActivate = (ensureDeadline != nil) || !handledWindows.contains(candidate.key)
            if needActivate {
                let res = activateCandidate(
                    candidate,
                    expectedTitleLower: expectedTitleLower,
                    hotkeys: cfg.hotkeys
                )
                if res.frontmost || res.onscreen {
                    didSwitchFocus = true
                }
                handledWindows.insert(candidate.key)
                if res.ok {
                    activationCount += 1
                }
                emit([
                    "event": "activated",
                    "pid": Int(candidate.pid),
                    "window_id": candidate.windowId,
                    "owner": candidate.owner,
                    "title": candidate.title,
                    "layer": candidate.layer,
                    "title_match": candidate.titleMatch,
                    "pgid_match": candidate.pgidMatch,
                    "ok": res.ok,
                    "onscreen": res.onscreen,
                    "frontmost": res.frontmost,
                    "attempts": res.attempts,
                    "space_switch_method": res.spaceMethod,
                    "space_switch_steps": res.spaceSteps,
                ])
                if ensureDeadline != nil {
                    emit([
                        "event": "ensured",
                        "ok": res.ok,
                        "window_id": candidate.windowId,
                        "pid": Int(candidate.pid),
                        "onscreen": res.onscreen,
                        "frontmost": res.frontmost,
                    ])
                    ensureDeadline = nil
                }
            }
        } else if let deadline = ensureDeadline, Date() >= deadline {
            emit([
                "event": "ensured",
                "ok": false,
                "reason": "no_matching_window",
            ])
            ensureDeadline = nil
        }
    }

    pumpRunLoop(0.05)
}

var restoredPreviousApp = false
if shouldRestore && didSwitchFocus && prevPid > 0 {
    if let app = NSRunningApplication(processIdentifier: prevPid), !app.isTerminated {
        _ = app.activate(options: [.activateAllWindows])
        pumpRunLoop(0.15)
        restoredPreviousApp = (NSWorkspace.shared.frontmostApplication?.processIdentifier == prevPid)
    }
}

emit([
    "event": "done",
    "restored_previous_app": restoredPreviousApp,
    "did_switch_focus": didSwitchFocus,
    "activation_count": activationCount,
])
"""


@dataclass(frozen=True)
class ForegroundConfig:
    enabled: bool
    mode: str
    restore_focus: bool
    source: str


def resolve_foreground_config(
    *,
    cli_mode: str | None,
    cli_no_restore: bool,
    env: Mapping[str, str],
    requires_wine: bool,
    dry_run: bool = False,
    platform: str = sys.platform,
) -> ForegroundConfig:
    """Resolve foregrounding policy from CLI, environment, and run context."""
    raw_mode: str | None
    source: str
    if cli_mode is not None:
        raw_mode = cli_mode
        source = "cli"
    elif FOREGROUND_ENV in env and env[FOREGROUND_ENV].strip() != "":
        raw_mode = env[FOREGROUND_ENV]
        source = FOREGROUND_ENV
    else:
        raw_mode = "auto"
        source = "default"

    token = raw_mode.strip().lower()
    if token == "auto":
        mode = "auto"
        enabled = (platform == "darwin") and requires_wine and (not dry_run)
    elif token in _TRUE_TOKENS:
        mode = "on"
        enabled = (platform == "darwin") and (not dry_run)
    elif token in _FALSE_TOKENS:
        mode = "off"
        enabled = False
    else:
        raise ValueError(
            f"invalid foreground mode {raw_mode!r}; expected auto, on, or off"
        )

    restore_focus = True
    if cli_no_restore:
        restore_focus = False
    else:
        raw_restore = env.get(RESTORE_FOCUS_ENV, "").strip().lower()
        if raw_restore in _FALSE_TOKENS:
            restore_focus = False

    return ForegroundConfig(
        enabled=enabled,
        mode=mode,
        restore_focus=restore_focus,
        source=source,
    )


def _extract_hotkey_entry(hotkeys: Mapping[str, Any], key: str) -> dict[str, int] | None:
    entry = hotkeys.get(key)
    if not isinstance(entry, Mapping):
        return None
    if entry.get("enabled") is not True:
        return None
    value = entry.get("value")
    if not isinstance(value, Mapping):
        return None
    params = value.get("parameters")
    if not isinstance(params, (list, tuple)) or len(params) < 3:
        return None
    keycode, modifiers = params[1], params[2]
    if type(keycode) is not int or type(modifiers) is not int:
        return None
    return {"keycode": keycode, "modifiers": modifiers}


def parse_symbolic_hotkeys(plist_data: Any) -> dict[str, dict[str, int] | None]:
    """Extract enabled macOS Space hotkeys (118=Desktop 1, 79=Move left)."""
    if not isinstance(plist_data, Mapping):
        return {"desktop_1": None, "move_left": None}
    hotkeys = plist_data.get("AppleSymbolicHotKeys")
    if not isinstance(hotkeys, Mapping):
        return {"desktop_1": None, "move_left": None}
    return {
        "desktop_1": _extract_hotkey_entry(hotkeys, "118"),
        "move_left": _extract_hotkey_entry(hotkeys, "79"),
    }


def read_macos_space_hotkeys(plist_path: Path | None = None) -> dict[str, dict[str, int] | None]:
    """Safely load Space-switching hotkeys from com.apple.symbolichotkeys.plist."""
    path = DEFAULT_HOTKEYS_PLIST if plist_path is None else plist_path
    try:
        with path.open("rb") as fp:
            data = plistlib.load(fp)
    except (OSError, plistlib.InvalidFileException, ValueError):
        return {"desktop_1": None, "move_left": None}
    return parse_symbolic_hotkeys(data)


class MacOSForegroundController:
    """Lifecycle wrapper around the single Swift foreground watcher subprocess."""

    def __init__(
        self,
        *,
        expected_title: str = "",
        restore_focus: bool = True,
        mode: str = "auto",
        source: str = "default",
        hotkeys: dict[str, dict[str, int] | None] | None = None,
        poll_fast_sec: float = 0.25,
        poll_steady_sec: float = 1.0,
        start_timeout_sec: float = 15.0,
        stop_timeout_sec: float = 5.0,
        helper_command: Sequence[str] | None = None,
    ) -> None:
        self._expected_title = expected_title
        self._restore_focus = restore_focus
        self._mode = mode
        self._source = source
        self._hotkeys = hotkeys
        self._poll_fast_sec = poll_fast_sec
        self._poll_steady_sec = poll_steady_sec
        self._start_timeout_sec = start_timeout_sec
        self._stop_timeout_sec = stop_timeout_sec
        self._helper_command = list(helper_command) if helper_command is not None else None

        self._process: subprocess.Popen[str] | None = None
        self._events: queue.Queue[dict[str, Any] | None] = queue.Queue()
        self._stderr_lines: list[str] = []
        self._stdout_thread: threading.Thread | None = None
        self._stderr_thread: threading.Thread | None = None
        self._stopped = False
        self._lock = threading.Lock()

        self._ready_event: dict[str, Any] | None = None
        self._activations: list[dict[str, Any]] = []
        self._ensured_events: list[dict[str, Any]] = []
        self._done_event: dict[str, Any] | None = None
        self._errors: list[str] = []

    def _build_command(self, config_json: str) -> list[str]:
        if self._helper_command is not None:
            return [*self._helper_command, config_json]
        return ["swift", "-e", _SWIFT_WATCHER_SCRIPT, config_json]

    def _read_stdout(self, proc: subprocess.Popen[str]) -> None:
        assert proc.stdout is not None
        try:
            for line in proc.stdout:
                stripped = line.strip()
                if not stripped:
                    continue
                try:
                    event = json.loads(stripped)
                except json.JSONDecodeError:
                    with self._lock:
                        self._errors.append(f"non-JSON helper output: {stripped[:200]}")
                    continue
                if isinstance(event, dict):
                    self._record_event(event)
                    self._events.put(event)
        finally:
            self._events.put(None)

    def _read_stderr(self, proc: subprocess.Popen[str]) -> None:
        assert proc.stderr is not None
        for line in proc.stderr:
            stripped = line.strip()
            if stripped:
                with self._lock:
                    if len(self._stderr_lines) < 40:
                        self._stderr_lines.append(stripped)

    def _record_event(self, event: dict[str, Any]) -> None:
        kind = event.get("event")
        with self._lock:
            if kind == "ready":
                self._ready_event = event
            elif kind == "activated":
                self._activations.append(event)
            elif kind == "ensured":
                self._ensured_events.append(event)
            elif kind == "done":
                self._done_event = event
            elif kind == "error":
                self._errors.append(str(event.get("message", "helper error")))

    def _wait_for_event(self, target_kind: str, timeout_sec: float) -> dict[str, Any] | None:
        deadline = time.monotonic() + max(0.0, timeout_sec)
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0.0:
                return None
            try:
                item = self._events.get(timeout=remaining)
            except queue.Empty:
                return None
            if item is None:
                return None
            if item.get("event") == target_kind:
                return item

    def _send_line(self, line: str) -> bool:
        proc = self._process
        if proc is None or proc.poll() is not None or proc.stdin is None:
            return False
        try:
            proc.stdin.write(line + "\n")
            proc.stdin.flush()
            return True
        except OSError as exc:
            with self._lock:
                self._errors.append(f"helper write failed: {exc}")
            return False

    def start(self) -> bool:
        """Start the Swift watcher and wait for its ready handshake."""
        hotkeys = self._hotkeys if self._hotkeys is not None else read_macos_space_hotkeys()
        config_json = json.dumps(
            {
                "expected_title": self._expected_title,
                "restore_focus": self._restore_focus,
                "hotkeys": hotkeys,
                "poll_fast_sec": self._poll_fast_sec,
                "poll_steady_sec": self._poll_steady_sec,
            },
            separators=(",", ":"),
        )
        cmd = self._build_command(config_json)
        try:
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                bufsize=1,
            )
        except OSError as exc:
            with self._lock:
                self._errors.append(f"failed to spawn foreground helper: {exc}")
            return False

        self._process = proc
        self._stdout_thread = threading.Thread(
            target=self._read_stdout, args=(proc,), daemon=True
        )
        self._stderr_thread = threading.Thread(
            target=self._read_stderr, args=(proc,), daemon=True
        )
        self._stdout_thread.start()
        self._stderr_thread.start()

        ready = self._wait_for_event("ready", self._start_timeout_sec)
        if ready is None:
            with self._lock:
                if proc.poll() is not None:
                    self._errors.append(
                        f"foreground helper exited before ready (code={proc.returncode})"
                    )
                else:
                    self._errors.append("foreground helper timed out waiting for ready")
            self._terminate_process()
            return False
        return True

    def attach_process_group(self, pgid: int) -> None:
        if pgid > 0:
            self._send_line(f"attach {pgid}")

    def ensure_foreground(self, timeout_sec: float = 3.0) -> dict[str, Any] | None:
        if not self._send_line(f"ensure {max(0.1, timeout_sec):.3f}"):
            return None
        event = self._wait_for_event("ensured", timeout_sec + 1.5)
        if event is None:
            with self._lock:
                self._errors.append("timed out waiting for ensure foreground response")
        return event

    def _terminate_process(self) -> None:
        proc = self._process
        if proc is None:
            return
        if proc.stdin is not None:
            try:
                proc.stdin.close()
            except OSError:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=1.5)
            except (OSError, subprocess.TimeoutExpired):
                try:
                    proc.kill()
                    proc.wait(timeout=1.5)
                except (OSError, subprocess.TimeoutExpired):
                    pass
        if self._stdout_thread is not None:
            self._stdout_thread.join(timeout=1.0)
        if self._stderr_thread is not None:
            self._stderr_thread.join(timeout=1.0)
        for stream in (proc.stdout, proc.stderr):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass

    def stop(self, *, restore_focus: bool | None = None) -> None:
        if self._stopped:
            return
        self._stopped = True
        proc = self._process
        if proc is None:
            return
        effective_restore = self._restore_focus if restore_focus is None else restore_focus
        cmd = "stop" if effective_restore else "stop_no_restore"
        if proc.poll() is None:
            if self._send_line(cmd):
                self._wait_for_event("done", self._stop_timeout_sec)
            try:
                proc.wait(timeout=1.5)
            except subprocess.TimeoutExpired:
                pass
        self._terminate_process()

    def summary(self) -> dict[str, Any]:
        with self._lock:
            ready = dict(self._ready_event) if self._ready_event is not None else None
            activations = [dict(item) for item in self._activations]
            ensured = [dict(item) for item in self._ensured_events]
            done = dict(self._done_event) if self._done_event is not None else None
            errors = list(self._errors)
            stderr_tail = list(self._stderr_lines[-10:])
        return {
            "enabled": True,
            "mode": self._mode,
            "source": self._source,
            "restore_focus": self._restore_focus,
            "expected_title": self._expected_title,
            "ready": ready,
            "activations": activations,
            "ensured": ensured,
            "done": done,
            "errors": errors,
            "stderr_tail": stderr_tail,
        }
