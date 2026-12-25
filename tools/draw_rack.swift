// Draws the rack's images (background and sprites) from RackLayout.h alone, for a checkout that has
// not the Blender rack's parts: every control stands where the editor looks for it, in a plain look
// of its own. macOS only (Core Graphics), nothing to install:
//
//     swiftc -O tools/draw_rack.swift -o /tmp/draw_rack && /tmp/draw_rack . content/rack
//
// `tools/emit_rack.py --install` puts the real parts in the same folder, under the same names.

import AppKit
import CoreText
import ImageIO
import UniformTypeIdentifiers

let root = CommandLine.arguments[1], outDir = CommandLine.arguments[2]
let layout = try! String(contentsOfFile: root + "/source/plugin/RackLayout.h", encoding: .utf8)
let W = 3195, H = 2594

// --- the layout, read back ---------------------------------------------------------------------
/// The rows of `inline constexpr <T> name[]`, each as its words (quotes kept off) in order.
func rows(_ name: String) -> [[String]] {
    guard let a = layout.range(of: " \(name)[] = {\n"), let b = layout.range(of: "\n};", range: a.upperBound..<layout.endIndex) else { fatalError(name) }
    let word = try! NSRegularExpression(pattern: "\"([^\"]*)\"|([-A-Za-z0-9_.:]+)")
    return layout[a.upperBound..<b.lowerBound].split(separator: "\n").map { line in
        let s = String(line), ns = s as NSString
        return word.matches(in: s, range: NSRange(location: 0, length: ns.length)).map {
            $0.range(at: 1).location != NSNotFound ? ns.substring(with: $0.range(at: 1)) : ns.substring(with: $0.range(at: 2))
        }
    }
}
func num(_ s: String) -> CGFloat { CGFloat(Double(s.replacingOccurrences(of: "f", with: ""))!) }

// --- drawing -----------------------------------------------------------------------------------
let space = CGColorSpace(name: CGColorSpace.sRGB)!
func rgb(_ hex: Int, _ a: CGFloat = 1) -> CGColor {
    CGColor(colorSpace: space, components: [CGFloat(hex >> 16 & 255) / 255, CGFloat(hex >> 8 & 255) / 255, CGFloat(hex & 255) / 255, a])!
}
func canvas(_ w: Int, _ h: Int) -> CGContext {
    let c = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0, space: space,
                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    c.translateBy(x: 0, y: CGFloat(h)); c.scaleBy(x: 1, y: -1)   // y down, as the layout
    c.interpolationQuality = .high
    return c
}
/// Written into every image: content/rack is not in git, so images that do not carry it (the real
/// parts) are never written over.
let kMark = "nord-vst draw_rack"
func refuseToReplaceOthers() {
    for name in (try? FileManager.default.contentsOfDirectory(atPath: outDir)) ?? [] where name.hasSuffix(".png") || name.hasSuffix(".jpg") {
        let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: outDir + "/" + name) as CFURL, nil)
        let all = source.flatMap { CGImageSourceCopyPropertiesAtIndex($0, 0, nil) } as? [CFString: Any]
        let tiff = all?[kCGImagePropertyTIFFDictionary] as? [CFString: Any]
        if tiff?[kCGImagePropertyTIFFSoftware] as? String != kMark {
            print("  \(outDir)/\(name) was not drawn by this tool: move the folder's images away first")
            exit(1)
        }
    }
}
refuseToReplaceOthers()
func save(_ c: CGContext, _ name: String) {
    let url = URL(fileURLWithPath: outDir + "/" + name), jpg = name.hasSuffix("jpg")
    let d = CGImageDestinationCreateWithURL(url as CFURL, (jpg ? UTType.jpeg : UTType.png).identifier as CFString, 1, nil)!
    CGImageDestinationAddImage(d, c.makeImage()!, [kCGImageDestinationLossyCompressionQuality: 0.94,
                                                   kCGImagePropertyTIFFDictionary: [kCGImagePropertyTIFFSoftware: kMark]] as CFDictionary)
    if !CGImageDestinationFinalize(d) { fatalError("cannot write " + name) }
}
func box(_ x0: CGFloat, _ y0: CGFloat, _ x1: CGFloat, _ y1: CGFloat) -> CGRect { CGRect(x: x0, y: y0, width: x1 - x0, height: y1 - y0) }
func round(_ r: CGRect, _ k: CGFloat) -> CGPath { CGPath(roundedRect: r, cornerWidth: k, cornerHeight: k, transform: nil) }
func disc(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat) -> CGPath { CGPath(ellipseIn: CGRect(x: x - r, y: y - r, width: 2 * r, height: 2 * r), transform: nil) }

extension CGContext {
    func kept(_ body: () -> Void) { saveGState(); body(); restoreGState() }
    func fill(_ p: CGPath, _ c: CGColor) { addPath(p); setFillColor(c); fillPath() }
    func line(_ p: CGPath, _ c: CGColor, _ w: CGFloat) { addPath(p); setStrokeColor(c); setLineWidth(w); strokePath() }
    /// A stroke along the ray at angle `a` from (x, y), between two radii.
    func ray(_ x: CGFloat, _ y: CGFloat, _ a: CGFloat, _ r0: CGFloat, _ r1: CGFloat, _ c: CGColor, _ w: CGFloat) {
        let p = CGMutablePath()
        p.move(to: CGPoint(x: x + cos(a) * r0, y: y + sin(a) * r0)); p.addLine(to: CGPoint(x: x + cos(a) * r1, y: y + sin(a) * r1))
        line(p, c, w)
    }
    /// Core Graphics' shadow offset ignores the flipped axes: down is negative.
    func shadowed(_ p: CGPath, _ c: CGColor, dy: CGFloat, blur: CGFloat, _ s: CGColor) {
        kept { setShadow(offset: CGSize(width: 0, height: -dy), blur: blur, color: s); fill(p, c) }
    }
    func ramp(_ p: CGPath, _ colors: [CGColor], at: [CGFloat]? = nil) {   // top to bottom
        kept {
            addPath(p); clip()
            let b = p.boundingBox
            drawLinearGradient(CGGradient(colorsSpace: space, colors: colors as CFArray, locations: at)!,
                               start: CGPoint(x: b.midX, y: b.minY), end: CGPoint(x: b.midX, y: b.maxY), options: [])
        }
    }
    func glow(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat, _ colors: [CGColor], _ at: [CGFloat], fx: CGFloat = 0, fy: CGFloat = 0) {
        drawRadialGradient(CGGradient(colorsSpace: space, colors: colors as CFArray, locations: at)!,
                           startCenter: CGPoint(x: x + fx, y: y + fy), startRadius: 0, endCenter: CGPoint(x: x, y: y), endRadius: r, options: [])
    }
}

let bg = canvas(W, H)
let kInk = rgb(0xECE9E2), kDim = rgb(0xB4B6B8)
enum Side { case left, centre, right }

/// `cap` is the capitals' height; `y` their middle; `width`, when given, what the words are fitted to.
func text(_ s: String, _ x: CGFloat, _ y: CGFloat, _ side: Side = .left, cap: CGFloat = 16.5, width: CGFloat? = nil,
          heavy: Bool = false, track: CGFloat = 0.3, ink: CGColor = kInk) {
    let name = heavy ? "HelveticaNeue-Bold" : "HelveticaNeue-Medium"
    let probe = CTFontCreateWithName(name as CFString, 100, nil)
    let font = CTFontCreateWithName(name as CFString, 100 * cap / CTFontGetCapHeight(probe), nil)
    let l = CTLineCreateWithAttributedString(NSAttributedString(string: s, attributes: [
        .init(kCTFontAttributeName as String): font, .init(kCTForegroundColorAttributeName as String): ink,
        .init(kCTKernAttributeName as String): track]))
    let natural = CGFloat(CTLineGetTypographicBounds(l, nil, nil, nil)) - track
    let sx = width.map { min(1.05, $0 / natural) } ?? 0.88, w = natural * sx
    let left = side == .left ? x : side == .centre ? x - w / 2 : x - w
    bg.kept {
        bg.translateBy(x: left, y: y + cap / 2); bg.scaleBy(x: sx, y: -1)
        bg.textMatrix = .identity; bg.textPosition = .zero
        CTLineDraw(l, bg)
    }
}

// --- the sheet --------------------------------------------------------------------------------
bg.fill(CGPath(rect: box(0, 0, CGFloat(W), CGFloat(H)), transform: nil), rgb(0x9E1016))
bg.ramp(CGPath(rect: box(0, 0, CGFloat(W), CGFloat(H)), transform: nil), [rgb(0xC01A20), rgb(0xA31218), rgb(0x820B11)])
for r in [box(18, 14, 822, 1294), box(840, 14, 3177, 1294), box(18, 1312, 1338, 2580), box(1356, 1312, 3177, 2580)] {
    let p = round(r, 20)
    bg.shadowed(p, rgb(0x24272B), dy: 3, blur: 10, rgb(0x000000, 0.65))
    bg.ramp(p, [rgb(0x34383E), rgb(0x2A2D32), rgb(0x23262A)])
    bg.line(round(r.insetBy(dx: 1.5, dy: 1.5), 18.5), rgb(0xFFFFFF, 0.10), 2)
}

func title(_ s: String, _ x: CGFloat, _ y: CGFloat) { text(s, x, y, cap: 17, heavy: true, track: 1.2) }
/// A plate a shade lighter, its name in its top left corner.
func plate(_ r: CGRect, _ name: String = "") {
    let p = round(r, 12)
    bg.shadowed(p, rgb(0x3E434A), dy: 1.5, blur: 4, rgb(0x000000, 0.5))
    bg.ramp(p, [rgb(0x474C54), rgb(0x3C4148)])
    bg.line(round(r.insetBy(dx: 1, dy: 1), 11), rgb(0xFFFFFF, 0.09), 1.5)
    if !name.isEmpty { title(name, r.minX + 14, r.minY + 19) }
}
func section(_ s: String, _ x: CGFloat, _ y: CGFloat) { text(s, x, y, cap: 32, heavy: true, track: 2.5) }

// piano
section("PIANO", 44, 62)
text("ON", 510.6, 60, .centre); text("FX FOCUS", 373.2, 62, .centre)
plate(box(436, 150, 626, 434), "ACOUSTICS"); plate(box(634, 150, 806, 434), "UNISON")
plate(box(436, 446, 626, 676), "KB TOUCH"); plate(box(634, 446, 806, 676), "DYN COMP")
plate(box(436, 688, 806, 1002), "TYPE")
plate(box(436, 1014, 806, 1278), "PIANO SELECT")
plate(box(40, 836, 424, 1056), "TIMBRE"); plate(box(40, 1068, 424, 1278), "OCTAVE SHIFT")
text("KB ZONE", 134, 1248.4, .right, cap: 15)
// synth
section("SYNTH", 866, 62)
text("ON", 1513.6, 58, .centre); text("FX FOCUS", 1376.2, 61, .centre)
plate(box(2144, 150, 2332, 414), "MODE"); plate(box(2144, 460, 2332, 780), "WAVEFORM")
plate(box(2350, 150, 3158, 450), "ARP / GATE")
plate(box(2350, 466, 2776, 780), "VOICE"); plate(box(2790, 466, 3158, 780), "VIBRATO")
plate(box(1428, 580, 2137, 790))
for (x, n) in [(1564.4, "DIAL 1"), (1821.4, "DIAL 2"), (2076.4, "DIAL 3")] as [(CGFloat, String)] { text(n, min(x, 2064), 603, .centre, cap: 15) }
plate(box(856, 852, 1228, 1052)); plate(box(856, 1064, 1228, 1278), "OCTAVE SHIFT")
text("KB ZONE", 946, 1241.8, .right, cap: 13)
plate(box(1242, 815, 1744, 1278)); title("LFO", 1478, 843)
plate(box(1758, 796, 2262, 1278), "OSCILLATOR"); plate(box(2276, 796, 2930, 1278), "FILTER"); plate(box(2944, 796, 3158, 1278), "AMP")
text("UNISON", 3051, 1057, .centre, cap: 16, heavy: true, track: 1)
// menu
section("PROGRAM", 44, 1366)
plate(box(44, 1440, 604, 1696), "MORPH ASSIGN"); plate(box(616, 1440, 872, 1696), "SPLIT")
plate(box(884, 1440, 1108, 1696), "MST CLOCK"); plate(box(1120, 1440, 1324, 1696), "TRANSPOSE")
plate(box(44, 1770, 428, 2020), "PROGRAM"); plate(box(440, 1770, 976, 2020), "PRESET LIBRARY"); plate(box(988, 1770, 1324, 2220), "BROWSE")
plate(box(988, 2268, 1324, 2545), "MASTER")
text("PAGE", 1151, 2045, .centre)
for (s, x, y) in [("−", 148.4, 1211), ("+", 297, 1211), ("−", 962, 1202), ("+", 1111, 1202)] as [(String, CGFloat, CGFloat)] { text(s, x, y, .centre, cap: 17, heavy: true) }
// layer effects
section("LAYER EFFECTS", 1384, 1366)
text("ON", 1973.5, 1343, .centre)
plate(box(1376, 1440, 1588, 1728), "FOLLOW"); plate(box(1376, 1742, 1588, 2126), "PIANO"); plate(box(1376, 2140, 1588, 2560), "SYNTH")
plate(box(1600, 1440, 2424, 1738), "MOD 1"); plate(box(1600, 1750, 2424, 2036), "MOD 2"); plate(box(1600, 2046, 2424, 2560)); title("AMP SIM / EQ", 1636, 2063)
plate(box(2440, 1440, 3158, 2064), "DELAY"); plate(box(2440, 2071, 2676, 2560), "COMPRESSOR"); plate(box(2690, 2071, 3158, 2560))
title("REVERB", 2874, 2090)

// --- the parts that do not move ------------------------------------------------------------------
func knobCap(_ c: CGContext, _ x: CGFloat, _ y: CGFloat, _ r: CGFloat) {
    c.shadowed(disc(x, y, r), rgb(0x101113), dy: 9, blur: 15, rgb(0x000000, 0.75))
    c.ramp(disc(x, y, r), [rgb(0x4A4D52), rgb(0x1B1C1F), rgb(0x0B0B0D)])
    for i in 0..<48 {   // the skirt's flutes
        c.ray(x, y, CGFloat(i) / 48 * 2 * .pi, r * 0.86, r * 0.985, rgb(0x000000, 0.55), 2.2)
    }
    c.ramp(disc(x, y, r * 0.83), [rgb(0x6A6E75), rgb(0x2A2C30)])
    c.ramp(disc(x, y, r * 0.79), [rgb(0x3B3E43), rgb(0x25272A), rgb(0x1C1D20)])
}
func ticks(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat) {
    for i in 0...10 {
        let a = (CGFloat(i) / 10 * 270 - 225) * .pi / 180, long: CGFloat = i % 5 == 0 ? 9 : 5
        bg.ray(x, y, a, r + 6, r + 6 + long, kDim, 2)
    }
}
let knobNames = ["synth.arp.rate": "RATE/TIME", "synth.arp.range": "RANGE", "synth.glide": "GLIDE", "synth.lfo.amount": "AMOUNT", "synth.lfo.rate": "RATE/TIME",
    "synth.osc.ctrl": "OSC CTRL", "synth.osc.env.amt": "ENV AMT", "synth.filter.freq": "FREQ", "synth.filter.res": "RES/FREQ HP", "synth.filter.env": "ENV AMT",
    "master.level": "LEVEL", "mod1.rate": "RATE", "mod1.amount": "AMOUNT", "mod2.rate": "RATE", "mod2.amount": "AMOUNT", "amp.drive": "DRIVE", "amp.freq": "FREQ",
    "amp.bass": "BASS", "amp.mid": "MID/RES", "amp.treble": "TREBLE", "delay.tempo": "TEMPO", "delay.feedback": "FEEDBACK", "delay.mix": "DRY/WET",
    "comp.amount": "AMOUNT", "reverb.mix": "DRY/WET"]
for k in rows("kKnobs") {
    let x = num(k[1]), y = num(k[2])
    ticks(x, y, num(k[3])); text(knobNames[k[5]]!, x, y - 78, .centre, cap: 15.5)
}
for e in rows("kEncoders") {
    let x = num(e[1]), y = num(e[2]), r = num(e[3])
    knobCap(bg, x, y, r)
    for i in 0..<3 {   // turns without end: three dimples, no pointer
        let a = CGFloat(i) * 2 * .pi / 3 - .pi / 2
        bg.fill(disc(x + cos(a) * r * 0.5, y + sin(a) * r * 0.5, 6), rgb(0x0E0F10)); bg.line(disc(x + cos(a) * r * 0.5, y + sin(a) * r * 0.5 + 1, 6), rgb(0xFFFFFF, 0.13), 1.2)
    }
}
for f in rows("kFaders") {
    let x = num(f[1]), top = num(f[3]), bottom = num(f[4])
    let slot = round(box(x - 7, top - 40, x + 7, bottom + 40), 7)
    bg.fill(slot, rgb(0x08090A)); bg.line(slot, rgb(0xFFFFFF, 0.13), 1.5)
    for i in 0...10 {
        let y = top + (bottom - top) * CGFloat(i) / 10, long: CGFloat = i % 5 == 0 ? 16 : 9
        bg.fill(CGPath(rect: box(x - 34 - long, y - 1, x - 34, y + 1), transform: nil), kDim)
    }
}
func segment(_ c: CGContext, _ x: CGFloat, _ y: CGFloat, _ color: CGColor) { c.fill(round(box(x - 15, y - 6, x + 15, y + 6), 4), color) }
for l in rows("kLadders") {
    let n = Int(l[2])!, xs = l[3..<(3 + n)].map(num), ys = l[(3 + n)..<(3 + 2 * n)].map(num)
    bg.fill(round(box(xs[0] - 23, ys[n - 1] - 17, xs[0] + 23, ys[0] + 17), 8), rgb(0x101214))
    for i in 0..<n { segment(bg, xs[i], ys[i], rgb(0x26312A)) }
}
for b in rows("kButtons") {
    let r = box(num(b[2]), num(b[3]), num(b[4]), num(b[5])), red = b[1] == "key_red", paddle = b[1].hasPrefix("paddle")
    let well = round(r.insetBy(dx: -4, dy: -4), 13)
    bg.fill(well, rgb(0x0B0C0D)); bg.line(well, rgb(0xFFFFFF, 0.10), 1.5)
    let cap = round(r.insetBy(dx: 1, dy: 1), 10)
    bg.ramp(cap, red ? [rgb(0xE0444A), rgb(0xB31F26), rgb(0x8E1219)] : paddle ? [rgb(0xDAD8D2), rgb(0xB9B7B1), rgb(0x94928D)] : [rgb(0x565A61), rgb(0x34373C), rgb(0x25272B)])
    bg.ramp(round(r.insetBy(dx: 7, dy: 7), 7), red ? [rgb(0xBF252C), rgb(0xCF333A)] : paddle ? [rgb(0xB5B3AD), rgb(0xCFCDC7)] : [rgb(0x2D3034), rgb(0x3C4046)])
}
for s in rows("kScreens") {
    let r = box(num(s[1]), num(s[2]), num(s[3]), num(s[4]))
    let bezel = round(r.insetBy(dx: -12, dy: -12), 12)
    bg.shadowed(bezel, rgb(0x060607), dy: 2, blur: 6, rgb(0x000000, 0.7))
    bg.line(bezel, rgb(0xFFFFFF, 0.16), 2); bg.fill(round(r, 5), rgb(0x020304))
}

// --- arrows and lamps: dark here, lit as sprites ---------------------------------------------------
func arrow(_ x: CGFloat, _ y: CGFloat, _ side: CGFloat, _ k: CGFloat = 1) -> CGPath {
    let p = CGMutablePath()
    p.move(to: CGPoint(x: x + side * 9 * k, y: y)); p.addLine(to: CGPoint(x: x - side * 7 * k, y: y - 10 * k)); p.addLine(to: CGPoint(x: x - side * 7 * k, y: y + 10 * k)); p.closeSubpath()
    return p
}
let arrowNames = ["RM": "RING MOD", "AWAH": "A-WAH", "APAN": "A-PAN", "CHOR": "CHORUS", "FLANG": "FLANG", "PHAS": "PHASER"]
for a in rows("kArrows") {
    let side = num(a[2]), x = num(a[3]), y = num(a[4])
    if a[5] == "nullptr" { continue }
    bg.fill(arrow(x, y, side), rgb(0x1A0D0E)); bg.line(arrow(x, y, side), rgb(0xFFFFFF, 0.16), 1.2)
    text(arrowNames[a[5]] ?? a[5], x + side * 17, y, side < 0 ? .right : .left, cap: 15)
}
for a in rows("kKeyArrows") { bg.fill(arrow(num(a[0]), num(a[1]), num(a[0]) < 1151 ? -1 : 1), kInk) }

let lampNames = ["piano/A": "A", "piano/B": "B", "piano/SOFT REL": "STRING RES", "piano/KB TOUCH": "PED NOISE", "piano/KB TOUCH 2": "MED", "piano/SUSTPED": "SUSTPED",
    "piano/SOFT REL 2": "SOFT REL", "piano/2": "2", "piano/1": "1", "piano/HEAVY": "HEAVY", "piano/2 2": "2", "piano/1 2": "1", "piano/PSTICK": "PSTICK",
    "piano/TIMBRE": "BRIGHT", "piano/MID": "MID", "piano/SOFT": "SOFT", "piano/LIST": "LIST", "piano/INFO": "INFO",
    "synth/A": "A", "synth/B": "B", "synth/C": "C", "synth/ANALOG": "ANALOG", "synth/AMP": "ENVELOPE", "synth/FILTER": "ON", "synth/ARP": "ARP", "synth/SUSTPED": "SUSTPED",
    "synth/PSTICK/RNG▼": "PSTICK/RNG", "synth/SAMPLES": "SAMPLES", "synth/MST CLK": "MST CLK", "synth/POLY": "POLY", "synth/VOICE": "PATTERN", "synth/MENU": "MENU",
    "synth/VIBRATO": "SECTION", "synth/SELECT": "SELECT", "synth/MONO": "MONO", "synth/LEGATO": "LEGATO", "synth/A.T.": "WHL", "synth/DLY": "DLY", "synth/ON 2": "ON",
    "synth/MENU 2": "MENU", "synth/LO": "LO", "synth/HI": "HI", "synth/KB HOLD": "KB HOLD", "synth/ARP RUN": "ARP RUN", "synth/EXCLUDE": "EXCLUDE", "synth/KB SYNC": "KB SYNC",
    "synth/PAN▼": "WAVEFORM", "synth/SECTION": "SECTION", "synth/MST CLK 2": "MST CLK", "synth/FILTER 2": "OSC PITCH", "synth/FILTER 3": "OSC CTRL", "synth/LIST": "PITCH",
    "synth/ENV TO PITCH": "ENV TO PITCH", "synth/ENVELOPE": "ENVELOPE", "synth/VELOCITY": "VELOCITY", "synth/TYPE": "TYPE", "synth/SECTION 2": "SECTION", "synth/FILTER 4": "ENVELOPE",
    "synth/VELOCITY 2": "VELOCITY", "synth/1": "VELOCITY", "synth/2 2": "2", "synth/1 2": "1", "synth/PAN▼ 2": "PAN", "synth/LIST 2": "LIST", "synth/LIST 3": "LIST",
    "menu/WHEEL": "WHEEL", "menu/A.T.": "A.T.", "menu/CTRLPED": "CTRLPED", "menu/CLEAR MORPH": "CLEAR MORPH", "menu/SET KEY": "SET KEY", "menu/TAP/SET▼": "TAP/SET",
    "menu/ON/SET▼ 4": "ON/SET", "menu/PANIC": "PANIC", "menu/STORE": "STORE", "menu/STORE AS...": "STORE AS...", "menu/PIANO": "PIANO", "menu/SYNTH": "SYNTH",
    "menu/SECTION PRESET": "SECTION PRESET", "menu/LIST": "LIST", "menu/BANK": "BANK", "menu/BYPASS": "BYPASS",
    "layer/A": "A", "layer/B": "B", "layer/C": "C", "layer/TAP/SET▼": "TAP/SET", "layer/FOCUS": "FOCUS", "layer/ON": "ON", "layer/ON 2": "ON", "layer/ON 3": "ON", "layer/LP": "LP",
    "layer/MST CLK": "MST CLK", "layer/A-PAN": "VARIATION", "layer/PHAS": "VARIATION", "layer/TWIN": "VARIATION", "layer/EFFECTS": "CHOR", "layer/VIBE": "VIBE", "layer/ENS": "ENS",
    "layer/MST CLK 2": "MST CLK", "layer/HP": "HP", "layer/VARIATION": "VARIATION", "layer/ON 8": "PING PONG", "layer/ANALOG": "ANALOG", "layer/GLOBAL": "GLOBAL",
    "layer/ACTIVE": "ACTIVE", "layer/FAST": "FAST", "layer/GLOBAL 2": "GLOBAL", "layer/BRIGHT": "BRIGHT", "layer/DARK": "DARK", "layer/SPRING": "VAR | CHORALE", "layer/GLOBAL 3": "GLOBAL",
    "layer/A 2": "A", "layer/B 2": "B", "layer/ALL FX OFF": "ALL FX OFF", "layer/SECTION": "SECTION", "layer/SECTION 2": "SECTION", "layer/PED": "PED",
    "layer/GLOBAL 4": "GLOBAL", "layer/GLOBAL 5": "GLOBAL", "layer/GLOBAL 6": "GLOBAL"]
let lit: [String: (Int, Int)] = ["red": (0xFF2A22, 0xFFC9B8), "amber": (0xFF9A14, 0xFFEDB8), "green": (0x35E85A, 0xD6FFD9)]
for l in rows("kLamps") {
    let x = num(l[2]), y = num(l[3])
    let hue = l[1].contains("red") ? 0x3A1213 : l[1].contains("amber") ? 0x3A2810 : 0x12301A
    bg.fill(disc(x, y, 11.5), rgb(0x0C0D0E)); bg.line(disc(x, y, 11.5), rgb(0xFFFFFF, 0.14), 1.2)
    bg.fill(disc(x, y, 9), rgb(hue)); bg.fill(disc(x - 2.5, y - 3, 2.6), rgb(0xFFFFFF, 0.22))
    let v = l.suffix(4).map(num)
    if l[0] == "synth/INIT" {
        text("SOUND", v[0], v[1] + 8, cap: 16, width: v[2] - v[0]); text("INIT", v[0], v[3] - 8, cap: 16)
    } else if v[2] > 0 {
        text(lampNames[l[0]]!, v[0], (v[1] + v[3]) / 2, cap: min(17, v[3] - v[1]), width: v[2] - v[0])
    } else if let s = lampNames[l[0]] {
        text(s, x + 20, y, cap: 15.5)
    }
    if l[0] == "synth/2" { text("2", x + 17, y, cap: 15) }
    if l[0] == "synth/1" { text("1", x + 17, y, cap: 15) }
}
for (x, y) in [(2948, 1950), (2951.5, 2428), (2472.5, 2427)] as [(CGFloat, CGFloat)] { text("ON", x, y, .centre, cap: 14) }

// a little grain, so that the plates are not flat
let grain = bg.data!.bindMemory(to: UInt8.self, capacity: bg.bytesPerRow * H)
var seed: UInt32 = 1
for y in 0..<H { for x in 0..<W {
    seed = seed &* 1664525 &+ 1013904223
    let n = Int(seed >> 24) % 7 - 3, p = grain + y * bg.bytesPerRow + 4 * x
    for c in 0..<3 { p[c] = UInt8(max(0, min(255, Int(p[c]) + n))) }
} }
save(bg, "background.jpg")

// --- the sprites ---------------------------------------------------------------------------------
for (name, (edge, core)) in lit {
    for (suffix, r) in [("", 30), ("_pale", 30), ("_glow_pale", 44)] as [(String, CGFloat)] where suffix != "_glow_pale" || name == "red" {
        let c = canvas(Int(2 * r), Int(2 * r))
        c.glow(r, r, r, [rgb(edge, 0.62), rgb(edge, 0.2), rgb(edge, 0)], [0, 0.5, 1])
        c.kept { c.addPath(disc(r, r, 9.5)); c.clip(); c.glow(r, r, 9.5, [rgb(core), rgb(edge), rgb(edge)], [0, 0.75, 1], fx: -1.5, fy: -2) }
        save(c, "lamp_\(name)\(suffix).png")
    }
}
let seg = canvas(50, 32)
seg.kept { seg.setShadow(offset: .zero, blur: 9, color: rgb(0x35E85A, 0.9)); segment(seg, 25, 16, rgb(0x5BF07A)) }
save(seg, "segment.png")
for (name, side) in [("arrow_left", -1), ("arrow_right", 1)] as [(String, CGFloat)] {
    let c = canvas(44, 44)
    c.kept { c.setShadow(offset: .zero, blur: 10, color: rgb(0xFF2A22, 1)); c.fill(arrow(22, 22, side), rgb(0xFF4A3C)) }
    c.fill(arrow(22, 22, side, 0.72), rgb(0xFFDCD2))   // near white in its middle: piano_select_test reads it there
    save(c, name + ".png")
}
let fader = canvas(130, 130)   // its middle on the anchor, (65, 65)
let grip = round(box(29, 37, 101, 93), 8)
fader.shadowed(grip, rgb(0x1A1B1D), dy: 8, blur: 13, rgb(0x000000, 0.8))
fader.ramp(grip, [rgb(0x6A6E75), rgb(0x2E3034), rgb(0x1A1B1E), rgb(0x34373C), rgb(0x141517)], at: [0, 0.3, 0.5, 0.72, 1])
for y in [47, 54, 76, 83] as [CGFloat] { fader.fill(CGPath(rect: box(35, y, 95, y + 2), transform: nil), rgb(0x000000, 0.45)) }
fader.fill(CGPath(rect: box(29, 63, 101, 67), transform: nil), rgb(0xF2EFE8))
save(fader, "fader.png")
let sheet = canvas(160 * 16, 160 * 8)
for i in 0..<127 {
    let x = CGFloat(i % 16) * 160 + 80, y = CGFloat(i / 16) * 160 + 80, a = (CGFloat(i) / 126 * 270 - 225) * .pi / 180
    sheet.kept {
        sheet.clip(to: CGRect(x: x - 80, y: y - 80, width: 160, height: 160))
        knobCap(sheet, x, y, 52)
        sheet.setLineCap(.round); sheet.ray(x, y, a, 20, 47, rgb(0xF6F3EC), 6)
    }
}
save(sheet, "knob.png")
print("  rack drawn -> \(outDir)")
