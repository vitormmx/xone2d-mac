// TwoDecks: the menu bar panel.
import SwiftUI
import AppKit
import AVFoundation

// ---------- colors and type ----------
extension Color {
    init(_ hex: UInt32, _ a: Double = 1) {
        self.init(.sRGB, red: Double((hex >> 16) & 255) / 255, green: Double((hex >> 8) & 255) / 255,
                  blue: Double(hex & 255) / 255, opacity: a)
    }
}
enum Pal {
    static let bg = Color(0x1b1d20), tray = Color(0x272a2f), line = Color(0x3e4247), track = Color(0x161719)
    static let btn = Color(0x34373c), text = Color(0xdee0e4), dim = Color(0x8c9298), group = Color(0xc3c6ca)
    static let orange = Color(0xff6a2a), hot = Color(0xff3a1a)
    static let deck = [Color(0x4fb3c8), Color(0xe8a04a)]
}
enum Type_ {
    static func name(_ s: CGFloat) -> Font { .custom("DINCondensed-Bold", size: s) }
    static func label(_ s: CGFloat) -> Font { .custom("AvenirNextCondensed-Bold", size: s) }
}
let kMinus = "\u{2212}"
var gSnapshot = false   // in the PNG preview, menus draw only their label

// ---------- the mixer (UI state + engine) ----------
final class Mixer: ObservableObject {
    @Published var on = false
    @Published var error = ""
    @Published var deckIn: [Int]
    @Published var out: Int
    @Published var cueOut: Int
    @Published var eq: [Float] = [64, 64, 64, 64, 64, 64]   // per deck: High, Mid, Low
    @Published var cue = [false, false]
    @Published var xfader: Float = 0.5
    @Published var masterDb: Float = 0
    @Published var reduction: Float = 0          // limiter, in dB; the deepest value holds for 900 ms
    private var redAge = 0.0
    @Published var buffer: Int
    @Published var rate = 48000.0
    @Published var latencyMs = 0.0
    @Published var overloads: UInt32 = 0
    @Published var fader: [Float] = [0, 0]
    // meters: [deck1 L, deck1 R, deck2 L, deck2 R, master L, master R, cue L, cue R], in dB
    @Published var level = [Float](repeating: -90, count: 8)
    @Published var peak = [Float](repeating: -90, count: 8)
    private var peakAge = [Double](repeating: 0, count: 8)
    private var timer: Timer?
    private let d = UserDefaults.standard
    private let devName = strdup("Xone")

    static let pairs = [1, 3, 5, 7]
    static let buffers = [32, 64, 128, 256]

    init(demo: Bool = false) {
        deckIn = [d.object(forKey: "in1") as? Int ?? 1, d.object(forKey: "in2") as? Int ?? 3]
        out = d.object(forKey: "out") as? Int ?? 1
        cueOut = d.object(forKey: "cue") as? Int ?? 3
        buffer = d.object(forKey: "buffer") as? Int ?? 64
        if cueOut == out { cueOut = out == 3 ? 1 : 3 }
        if demo {
            on = true; status = "Running"; latencyMs = 16; fader = [0.5, 0.72]
            level = [-14, -16, -21, -19, -12, -13, -20, -18]; peak = [-9, -11, -16, -15, -8, -9, -15, -14]
            eq = [64, 78, 64, 94, 64, 0]; cue = [false, true]; xfader = 0.36; masterDb = 3; reduction = -3.2
            return
        }
        td_midi_init()
        if d.object(forKey: "on") as? Bool ?? true { start() }
        // on quit: turn the Xone lights off and close the audio
        NotificationCenter.default.addObserver(forName: NSApplication.willTerminateNotification, object: nil,
                                               queue: .main) { [audioQ] _ in
            let done = DispatchSemaphore(value: 0)
            audioQ.async { td_shutdown(); done.signal() }
            _ = done.wait(timeout: .now() + 1.5)     // a stuck CoreAudio must not block quitting
        }
        // terminated by the system: leave the same way, never with the audio open
        signal(SIGTERM, SIG_IGN)
        term = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
        term?.setEventHandler { NSApp.terminate(nil) }
        term?.resume()
        timer = Timer.scheduledTimer(withTimeInterval: 1.0 / 30, repeats: true) { [weak self] _ in self?.tick() }
    }

    // Audio starts and stops on its own queue: if CoreAudio hangs, the panel stays responsive.
    private let audioQ = DispatchQueue(label: "twodecks.audio")
    private var ticket = 0          // only the latest request counts
    @Published var status = ""

    private var term: DispatchSourceSignal?
    // `on` = what the user asked for; `live` = audio is really running. With the cable out, on stays true and the app keeps trying.
    private var live = false, busy = false
    private var ticks = 0, seen = 0, lastBlocks: UInt32 = 0, still = 0

    func start() {
        on = true; error = ""; status = "Starting"
        ticket += 1
        let t = ticket
        // without permission macOS delivers silent inputs or does not open at all: ask first
        AVCaptureDevice.requestAccess(for: .audio) { ok in
            DispatchQueue.main.async {
                guard t == self.ticket else { return }
                if ok { self.open(t) } else { self.on = false; self.status = ""; self.error = "Allow Microphone in System Settings" }
            }
        }
    }
    private func open(_ t: Int) {
        var c = TDConfig(device: devName, in1: Int32(deckIn[0]), in2: Int32(deckIn[1]), out: Int32(out),
                         cue: Int32(cueOut), buffer: Int32(buffer))
        live = false; busy = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) {
            if t == self.ticket && self.busy { self.status = ""; self.error = "Mac audio not responding" }
        }
        audioQ.async {
            let ok = td_start(&c) == 0, err = String(cString: td_error())
            var s = TDState(); td_state(&s)
            DispatchQueue.main.async {
                guard t == self.ticket else { return }
                self.busy = false; self.live = ok; self.still = 0; self.seen = 0
                self.error = err; self.status = ok ? "Running" : ""
                if ok { self.rate = s.rate }
                self.latencyMs = ok ? 1000 * Double(s.latIn + s.latOut) / s.rate : 0
            }
        }
    }
    func stop() {
        ticket += 1; on = false; live = false; busy = false; error = ""; status = ""
        audioQ.async { td_shutdown() }
    }

    /// once a second: did the audio stop (cable)? is the Xone back?
    private func watch(_ s: TDState) {
        guard on && !busy else { return }
        if live {
            still = s.blocks == lastBlocks ? still + 1 : 0
            lastBlocks = s.blocks
            guard s.lost != 0 || still >= 2 else { return }
            live = false; seen = 0; latencyMs = 0
            status = ""; error = "Xone:2D disconnected"
            let t = ticket
            busy = true
            audioQ.async { td_stop(); DispatchQueue.main.async { if t == self.ticket { self.busy = false } } }
        } else if error != "Allow Microphone in System Settings" && status != "Starting" {
            let t = ticket, name = devName
            busy = true
            audioQ.async {
                let here = td_present(name) != 0
                DispatchQueue.main.async {
                    guard t == self.ticket else { return }
                    self.busy = false
                    self.seen = here ? self.seen + 1 : 0
                    if self.seen >= 2 { self.seen = 0; self.start() }     // twice in a row: it has settled
                }
            }
        }
    }
    func toggle() { on ? stop() : start(); d.set(on, forKey: "on") }
    func setIn(_ k: Int, _ v: Int) { deckIn[k] = v; d.set(v, forKey: k == 0 ? "in1" : "in2"); if on { start() } }
    // master and headphones never share an output: picking the other one's swaps them
    func setOut(_ v: Int) { if v == cueOut { cueOut = out }; out = v; saveOuts() }
    func setCueOut(_ v: Int) { if v == out { out = cueOut }; cueOut = v; saveOuts() }
    private func saveOuts() { d.set(out, forKey: "out"); d.set(cueOut, forKey: "cue"); if on { start() } }
    func setBuffer(_ v: Int) { buffer = v; d.set(v, forKey: "buffer"); if on { start() } }

    private func tick() {
        var s = TDState(); td_state(&s)
        let ins: [Float] = withUnsafeBytes(of: s.inPeak) { Array($0.bindMemory(to: Float.self)) }
        let outs: [Float] = withUnsafeBytes(of: s.outPeak) { Array($0.bindMemory(to: Float.self)) }
        let cues: [Float] = withUnsafeBytes(of: s.cuePeak) { Array($0.bindMemory(to: Float.self)) }
        eq = withUnsafeBytes(of: s.eq) { Array($0.bindMemory(to: Float.self)) }
        cue = [s.cue.0 != 0, s.cue.1 != 0]
        xfader = s.xfader
        masterDb = s.masterDb
        let red = live && s.limiter < 0.9886 ? 20 * log10(s.limiter) : 0      // less than 0.1 dB does not count
        redAge += 1.0 / 30
        if red < reduction || redAge > 0.9 { reduction = red; redAge = 0 }
        ticks += 1
        if ticks % 30 == 0 { watch(s) }
        func at(_ ch: Int) -> Float { ch - 1 < ins.count ? ins[ch - 1] : 0 }
        let raw: [Float] = live ? [at(deckIn[0]), at(deckIn[0] + 1), at(deckIn[1]), at(deckIn[1] + 1), outs[0], outs[1], cues[0], cues[1]]
                              : [Float](repeating: 0, count: 8)
        let dt: Float = 1.0 / 30
        for i in 0..<8 {
            let db = raw[i] > 1e-5 ? 20 * log10(raw[i]) : -90
            level[i] = max(db, level[i] - 30 * dt)                  // the bar falls at 30 dB/s
            if db >= peak[i] { peak[i] = db; peakAge[i] = 0 }       // the peak line holds 300 ms, then falls at 20 dB/s
            else { peakAge[i] += Double(dt); if peakAge[i] > 0.3 { peak[i] = max(db, peak[i] - 20 * dt) } }
        }
        fader = [s.fader.0, s.fader.1]
        overloads = s.overloads
    }
}

// ---------- parts ----------
struct Tray<Content: View>: View {
    let title: String
    @ViewBuilder var content: Content
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title).font(Type_.label(10)).tracking(1.2).foregroundColor(Pal.dim)
            content
        }
        .padding(8)
        .background(RoundedRectangle(cornerRadius: 6).fill(Pal.tray))
    }
}

/// drop-down menu: framed box, text on the left, small arrow
struct Dropdown: View {
    let text: String
    let items: [(String, Int)]
    let pick: (Int) -> Void
    var width: CGFloat = 64
    var label: some View {
        HStack(spacing: 4) {
            Text(text).font(Type_.label(12)).foregroundColor(Pal.text)
            Spacer(minLength: 0)
            Image(systemName: "chevron.down").font(.system(size: 7, weight: .heavy)).foregroundColor(Pal.dim)
        }
        .padding(.horizontal, 6).frame(width: width, height: 20)
        .background(RoundedRectangle(cornerRadius: 3).fill(Pal.btn))
        .overlay(RoundedRectangle(cornerRadius: 3).stroke(Pal.line, lineWidth: 1))
    }
    var body: some View {
        if gSnapshot { label } else {
            Menu { ForEach(items, id: \.1) { it in Button(it.0) { pick(it.1) } } } label: { label }
                .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
        }
    }
}

/// vertical meter: -60 to 0 dB, peak line, red above -1
struct Meter: View {
    let db: Float, peak: Float, color: Color
    static let floorDb: Float = -60
    func frac(_ v: Float) -> CGFloat { CGFloat(max(0, min(1, (v - Meter.floorDb) / -Meter.floorDb))) }
    var body: some View {
        GeometryReader { g in
            let h = g.size.height
            ZStack(alignment: .bottom) {
                Rectangle().fill(Pal.track)
                Rectangle().fill(db > -1 ? Pal.hot : color).frame(height: h * frac(db))
                if peak > Meter.floorDb {
                    Rectangle().fill(peak > -1 ? Pal.hot : Pal.text).frame(height: 1)
                        .offset(y: -h * frac(peak) + 0.5)
                }
            }
        }
        .frame(width: 6)
        .clipShape(RoundedRectangle(cornerRadius: 1))
    }
}

/// position of the Xone fader, cap in the deck color
struct FaderView: View {
    let x: Float, color: Color
    var body: some View {
        GeometryReader { g in
            let h = g.size.height, cap: CGFloat = 8
            ZStack(alignment: .bottom) {
                Rectangle().fill(Pal.track).frame(width: 3).frame(maxWidth: .infinity)
                Rectangle().fill(color.opacity(0.35)).frame(width: 3, height: (h - cap) * CGFloat(x))
                    .frame(maxWidth: .infinity)
                Rectangle().fill(Pal.group).frame(width: 14, height: 1)        // the 100% mark
                    .offset(y: -(h - 1) / 2)
                RoundedRectangle(cornerRadius: 2).fill(x > 0 ? color : Pal.dim)
                    .frame(width: 18, height: cap)
                    .offset(y: -(h - cap) * CGFloat(x))
            }
        }
        .frame(width: 22)
    }
}

/// one EQ band: name and value on the left, arc on the right (grows from the center = 0 dB)
struct EqRow: View {
    let name: String, v: Float, color: Color
    var body: some View {
        KnobRow(name: name, text: v <= 0 ? "Off" : dbText(20 * log10(Double(eqGain(v)))),
                x: CGFloat(v <= 64 ? v / 128 : 0.5 + (v - 64) / 126), color: color)
    }
}
struct KnobRow: View {
    let name: String, text: String, x: CGFloat, color: Color     // x = 0..1, center 0.5 = neutral
    var body: some View {
        HStack(spacing: 0) {
            VStack(alignment: .leading, spacing: 0) {
                Text(name).font(Type_.label(12)).foregroundColor(Pal.dim)
                Text(text).font(Type_.label(12)).foregroundColor(x == 0.5 ? Pal.text : color)
            }
            Spacer(minLength: 0)
            ZStack {
                Circle().trim(from: 0, to: 0.75).stroke(Pal.track, style: .init(lineWidth: 4, lineCap: .round))
                Circle().trim(from: 0.75 * min(x, 0.5), to: 0.75 * max(x, 0.5))
                    .stroke(color, style: .init(lineWidth: 4, lineCap: .round))
                Capsule().fill(x == 0.5 ? Pal.text : color).frame(width: 8, height: 2.5).offset(x: 7)
                    .rotationEffect(.degrees(270 * Double(x)))
            }
            .rotationEffect(.degrees(135)).frame(width: 26, height: 26).padding(2)
        }
        .frame(width: 76, height: 32)
    }
}

/// deck CUE: the same lit button at the foot of the Xone strip
struct CueButton: View {
    let on: Bool, color: Color, action: () -> Void
    var body: some View {
        Button(action: action) {
            Text("CUE").font(Type_.label(13)).foregroundColor(on ? Pal.bg : Pal.dim)
                .frame(width: 76, height: 24)
                .background(RoundedRectangle(cornerRadius: 3).fill(on ? color : Pal.btn))
                .overlay(RoundedRectangle(cornerRadius: 3).stroke(on ? color : Pal.line, lineWidth: 1))
        }
        .buttonStyle(.plain)
    }
}

struct Crossfader: View {
    let x: Float
    var body: some View {
        HStack(spacing: 8) {
            Text("1").font(Type_.label(12)).foregroundColor(x < 0.99 ? Pal.deck[0] : Pal.dim)
            GeometryReader { g in
                let cap: CGFloat = 8
                ZStack(alignment: .leading) {
                    Rectangle().fill(Pal.track).frame(height: 3)
                    Rectangle().fill(Pal.line).frame(width: 1, height: 10).offset(x: g.size.width / 2 - 0.5)
                    RoundedRectangle(cornerRadius: 2).fill(Pal.orange).frame(width: cap, height: 16)
                        .offset(x: (g.size.width - cap) * CGFloat(x))
                }
                .frame(maxHeight: .infinity)
            }
            Text("2").font(Type_.label(12)).foregroundColor(x > 0.01 ? Pal.deck[1] : Pal.dim)
        }
        .frame(width: 164, height: 18)
    }
}

/// one output (master or headphones): name, channel pair, meter and scale
struct OutColumn: View {
    let name: String, pair: Int, level: [Float], peak: [Float], color: Color, height: CGFloat
    var gain: Float? = nil, reduction: Float = 0
    let pick: (Int) -> Void
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 5) {
                RoundedRectangle(cornerRadius: 1).fill(color).frame(width: 3, height: 13)
                Text(name).font(Type_.name(16)).foregroundColor(Pal.text).padding(.top, 3).fixedSize()
                Spacer(minLength: 0)
                Text("dB").font(Type_.label(11)).foregroundColor(Pal.dim)
            }
            .frame(width: 76)
            Dropdown(text: "Out \(pair)\u{2013}\(pair + 1)",
                     items: Mixer.pairs.map { ("Out \($0)\u{2013}\($0 + 1)", $0) }, pick: pick, width: 76)
            if let g = gain {
                KnobRow(name: "Gain", text: dbText(Double(g)), x: CGFloat(g <= 0 ? 0.5 + g / 48 : 0.5 + g / 24), color: color)
                HStack {
                    Text("Limiter").font(Type_.label(12)).foregroundColor(Pal.dim)
                    Spacer(minLength: 0)
                    Text(reduction < 0 ? dbText(Double(reduction)) : "").font(Type_.label(12)).foregroundColor(Pal.hot)
                }
                .frame(width: 76, height: 16)
            }
            HStack(alignment: .bottom, spacing: 3) {
                Meter(db: level[0], peak: peak[0], color: color)
                Meter(db: level[1], peak: peak[1], color: color)
                Spacer(minLength: 4)
                Scale()
            }
            .frame(width: 76, height: height)
        }
    }
}

/// dB scale next to the meters (numbers only, the unit is at the top)
struct Scale: View {
    var body: some View {
        GeometryReader { g in
            ForEach([0, -12, -24, -36, -48], id: \.self) { v in
                Text(v == 0 ? "0" : "\(kMinus)\(-v)").font(Type_.label(10)).foregroundColor(Pal.dim)
                    .frame(width: 18, alignment: .trailing)
                    .position(x: 9, y: g.size.height * CGFloat(Float(-v) / 60))
            }
        }
        .frame(width: 18)
    }
}

func dbText(_ db: Double) -> String {
    let r = (db * 10).rounded() / 10
    if r == 0 { return "0.0" }
    return r < 0 ? "\(kMinus)\(String(format: "%.1f", -r))" : String(format: "+%.1f", r)
}
func gainText(_ x: Float) -> String { x <= 0.0005 ? "Off" : dbText(20 * log10(Double(faderGain(x)))) }

struct DeckColumn: View {
    @ObservedObject var m: Mixer
    let k: Int
    var body: some View {
        let c = Pal.deck[k]
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 5) {
                RoundedRectangle(cornerRadius: 1).fill(c).frame(width: 3, height: 13)
                Text("DECK \(k + 1)").font(Type_.name(16)).foregroundColor(Pal.text).padding(.top, 3).fixedSize()
            }
            Dropdown(text: "In \(m.deckIn[k])\u{2013}\(m.deckIn[k] + 1)",
                     items: Mixer.pairs.map { ("In \($0)\u{2013}\($0 + 1)", $0) }, pick: { m.setIn(k, $0) }, width: 76)
            VStack(spacing: 4) {
                EqRow(name: "High", v: m.eq[3 * k], color: c)
                EqRow(name: "Mid", v: m.eq[3 * k + 1], color: c)
                EqRow(name: "Low", v: m.eq[3 * k + 2], color: c)
            }
            HStack(alignment: .bottom, spacing: 3) {
                Meter(db: m.level[2 * k], peak: m.peak[2 * k], color: c)
                Meter(db: m.level[2 * k + 1], peak: m.peak[2 * k + 1], color: c)
                Text("100%").font(Type_.label(10)).foregroundColor(Pal.dim).fixedSize()
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .trailing)
                FaderView(x: m.fader[k], color: c)
            }
            .frame(width: 76, height: 132)
            HStack {
                Text("Fader \(k + 1)").font(Type_.label(11)).foregroundColor(Pal.dim)
                Spacer(minLength: 0)
                Text(gainText(m.fader[k])).font(Type_.label(12)).foregroundColor(m.fader[k] > 0 ? c : Pal.dim)
            }
            .frame(width: 76)
            CueButton(on: m.cue[k], color: c) { td_cue(Int32(k)) }
        }
    }
}

struct PowerButton: View {
    let on: Bool, action: () -> Void
    var body: some View {
        Button(action: action) {
            HStack(spacing: 5) {
                Circle().fill(on ? Pal.orange : Pal.dim.opacity(0.5)).frame(width: 7, height: 7)
                Text(on ? "ON" : "OFF").font(Type_.label(12)).foregroundColor(on ? Pal.orange : Pal.dim)
            }
            .padding(.horizontal, 8).frame(height: 20)
            .background(RoundedRectangle(cornerRadius: 3).fill(on ? Color(0x4c3832) : Pal.btn))
            .overlay(RoundedRectangle(cornerRadius: 3).stroke(on ? Pal.orange.opacity(0.6) : Pal.line, lineWidth: 1))
        }
        .buttonStyle(.plain)
    }
}

// ---------- the panel ----------
struct Panel: View {
    @ObservedObject var m: Mixer
    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text("TWO DECKS").font(Type_.name(22)).foregroundColor(Pal.text)
                Text("offtone").font(Type_.label(11)).foregroundColor(Pal.dim)
                Spacer()
                PowerButton(on: m.on) { m.toggle() }
            }
            HStack(alignment: .top, spacing: 8) {
                Tray(title: "DECKS") {
                    VStack(spacing: 10) {
                        HStack(alignment: .top, spacing: 12) {
                            DeckColumn(m: m, k: 0)
                            DeckColumn(m: m, k: 1)
                        }
                        Crossfader(x: m.xfader)
                    }
                }
                Tray(title: "OUTPUT") {
                    VStack(alignment: .leading, spacing: 14) {
                        OutColumn(name: "MASTER", pair: m.out, level: [m.level[4], m.level[5]],
                                  peak: [m.peak[4], m.peak[5]], color: Pal.orange, height: 102,
                                  gain: m.masterDb, reduction: m.reduction) { m.setOut($0) }
                        OutColumn(name: "PHONES", pair: m.cueOut, level: [m.level[6], m.level[7]],
                                  peak: [m.peak[6], m.peak[7]], color: Pal.group, height: 95) { m.setCueOut($0) }
                    }
                }
            }
            Tray(title: "ENGINE") {
                HStack(spacing: 8) {
                    Text("Buffer").font(Type_.label(11)).foregroundColor(Pal.dim)
                    Dropdown(text: "\(m.buffer)", items: Mixer.buffers.map { ("\($0)", $0) },
                             pick: { m.setBuffer($0) }, width: 48)
                    Text(m.latencyMs > 0 ? String(format: "%.1f ms", m.latencyMs) : "\u{2013}")
                        .font(Type_.label(12)).foregroundColor(Pal.text)
                    Text(String(format: "%.0f kHz", m.rate / 1000)).font(Type_.label(12)).foregroundColor(Pal.dim)
                    Spacer(minLength: 12)
                    Text("Overloads").font(Type_.label(11)).foregroundColor(Pal.dim)
                    Text("\(m.overloads)").font(Type_.label(12))
                        .foregroundColor(m.overloads > 0 ? Pal.hot : Pal.text)
                }
                .frame(maxWidth: .infinity)
            }
            HStack {
                Text(m.error.isEmpty ? (m.status.isEmpty ? "Stopped" : m.status) : m.error)
                    .font(Type_.label(11)).foregroundColor(m.error.isEmpty ? Pal.dim : Pal.hot)
                Spacer()
                Button("QUIT") { NSApp.terminate(nil) }.buttonStyle(.plain)
                    .font(Type_.label(11)).foregroundColor(Pal.dim)
            }
        }
        .padding(8)
        .lineLimit(1)
        .fixedSize()
        .background(Pal.bg)
    }
}

// ---------- the app ----------
@main
struct TwoDecksApp: App {
    @StateObject private var m = Mixer()
    var body: some Scene {
        MenuBarExtra {
            Panel(m: m).preferredColorScheme(.dark)
        } label: {
            Image(systemName: m.on ? "dial.high.fill" : "dial.low")
        }
        .menuBarExtraStyle(.window)
    }

    init() {
        // PNG preview without opening anything: TwoDecks --snapshot file.png
        let a = CommandLine.arguments
        if let i = a.firstIndex(of: "--snapshot"), i + 1 < a.count {
            gSnapshot = true
            MainActor.assumeIsolated {
                let r = ImageRenderer(content: Panel(m: Mixer(demo: true)).environment(\.colorScheme, .dark))
                r.scale = 2
                if let img = r.nsImage, let tiff = img.tiffRepresentation,
                   let rep = NSBitmapImageRep(data: tiff), let png = rep.representation(using: .png, properties: [:]) {
                    try? png.write(to: URL(fileURLWithPath: a[i + 1]))
                }
            }
            exit(0)
        }
    }
}
