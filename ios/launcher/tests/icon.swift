// swift tests/icon.swift: draws the app icon (the same kind of contour lines as the launcher's background).
import AppKit
let n = 1024, c = CGContext(data: nil, width: n, height: n, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
c.setFillColor(CGColor(red: 0.043, green: 0.078, blue: 0.075, alpha: 1)); c.fill(CGRect(x: 0, y: 0, width: n, height: n))
for i in 0..<7 {
    let r = 440.0 - Double(i) * 62, p = CGMutablePath()
    for k in 0...360 {
        let a = Double(k) * .pi / 180
        let q = r * (1 + 0.10 * sin(a * 3 + Double(i) * 0.25) + 0.05 * cos(a * 5 - Double(i) * 0.4))
        let pt = CGPoint(x: 512 + Double(i) * 12 + q * cos(a), y: 500 + Double(i) * 14 + q * sin(a))
        k == 0 ? p.move(to: pt) : p.addLine(to: pt)
    }
    p.closeSubpath(); c.addPath(p); c.setLineWidth(i % 3 == 0 ? 26 : 16)
    c.setStrokeColor(i < 3 ? CGColor(red: 0.30, green: 0.42, blue: 0.38, alpha: 1) : CGColor(red: 1, green: 0.62, blue: 0.29, alpha: 1)); c.strokePath()
}
let rep = NSBitmapImageRep(cgImage: c.makeImage()!)
try rep.representation(using: .png, properties: [:])!.write(to: URL(filePath: CommandLine.arguments[1]))
