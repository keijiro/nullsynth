// audiotest: runs an audio test of the MIDI Audio Tester and checks the result.
//
//   audiotest loopback [seconds]              bit-exact check of output -> input
//   audiotest latency [count]                 round trip of impulses
//   audiotest tones [left_hz right_hz]        frequency of each input channel
//   audiotest drift <ppm> [seconds]           device clock offset
//   audiotest inject <drop|dup> [every] [seconds]  glitches found in a loopback
//   audiotest rate                            EVT lines on sample rate changes
//
// Options before the test name: --bits 16|24 sets the physical bit depth of
// both streams first. The test is started over the CDC port (the only
// usbmodem device) and the tool exits with 1 if the check fails.
import CoreAudio
import Foundation

let deviceName = "MIDI Audio Tester"

func fail(_ text: String) -> Never {
    FileHandle.standardError.write((text + "\n").data(using: .utf8)!)
    exit(1)
}

//----------------------------------------------------------------------------
// Command port (CDC)
//----------------------------------------------------------------------------

final class CommandPort {
    let fd: Int32
    var buffer = [UInt8]()
    var events = [String]()

    init() {
        let items = (try? FileManager.default.contentsOfDirectory(atPath: "/dev")) ?? []
        let ports = items.filter { $0.hasPrefix("cu.usbmodem") }.sorted()
        guard ports.count == 1 else { fail("error: expected one CDC port, found \(ports)") }
        fd = open("/dev/" + ports[0], O_RDWR | O_NOCTTY | O_NONBLOCK)
        guard fd >= 0 else { fail("error: cannot open /dev/\(ports[0])") }
        var t = termios()
        tcgetattr(fd, &t)
        cfmakeraw(&t)
        t.c_cflag |= tcflag_t(CLOCAL | CREAD | HUPCL)
        cfsetspeed(&t, speed_t(B115200))
        tcsetattr(fd, TCSANOW, &t)
    }

    func readLine(timeout: Double) -> String? {
        let deadline = Date().addingTimeInterval(timeout)
        while true {
            if let i = buffer.firstIndex(of: 10) {
                let line = String(decoding: buffer[..<i], as: UTF8.self)
                buffer.removeSubrange(...i)
                return line
            }
            let remaining = deadline.timeIntervalSinceNow
            if remaining <= 0 { return nil }
            var p = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            if poll(&p, 1, Int32(remaining * 1000) + 1) > 0 {
                var chunk = [UInt8](repeating: 0, count: 4096)
                let n = read(fd, &chunk, chunk.count)
                if n > 0 { buffer += chunk[..<n] }
            }
        }
    }

    @discardableResult
    func command(_ text: String) -> String {
        let line = Array((text + "\n").utf8)
        _ = line.withUnsafeBytes { write(fd, $0.baseAddress, $0.count) }
        while let l = readLine(timeout: 2) {
            if l.hasPrefix("EVT ") { events.append(l); continue }
            if l.hasPrefix("OK") || l.hasPrefix("ERR") {
                if l.hasPrefix("ERR") { fail("error: '\(text)' -> \(l)") }
                return l
            }
        }
        fail("error: no reply to '\(text)'")
    }

    func waitEvent(_ prefix: String, timeout: Double) -> String? {
        if let i = events.firstIndex(where: { $0.hasPrefix(prefix) }) { return events.remove(at: i) }
        let deadline = Date().addingTimeInterval(timeout)
        while deadline.timeIntervalSinceNow > 0 {
            guard let l = readLine(timeout: deadline.timeIntervalSinceNow) else { break }
            if l.hasPrefix(prefix) { return l }
            if l.hasPrefix("EVT ") { events.append(l) }
        }
        return nil
    }
}

//----------------------------------------------------------------------------
// Core Audio helpers
//----------------------------------------------------------------------------

func address(_ selector: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
}

func getProperty<T: BitwiseCopyable>(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal, _ initial: T) -> T {
    var addr = address(selector, scope)
    var value = initial
    var size = UInt32(MemoryLayout<T>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &value)
    return value
}

func getArray<T: BitwiseCopyable>(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope, _ initial: T) -> [T] {
    var addr = address(selector, scope)
    var size: UInt32 = 0
    AudioObjectGetPropertyDataSize(obj, &addr, 0, nil, &size)
    var values = [T](repeating: initial, count: Int(size) / MemoryLayout<T>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &values)
    return values
}

@discardableResult
func setProperty<T: BitwiseCopyable>(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector, _ value: T) -> OSStatus {
    var addr = address(selector)
    var v = value
    return AudioObjectSetPropertyData(obj, &addr, 0, nil, UInt32(MemoryLayout<T>.size), &v)
}

func objectName(_ obj: AudioObjectID) -> String {
    var addr = address(kAudioObjectPropertyName)
    var s: Unmanaged<CFString>?
    var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &s)
    return (s?.takeRetainedValue() as String?) ?? ""
}

func findDevice() -> AudioObjectID {
    let devices: [AudioObjectID] = getArray(AudioObjectID(kAudioObjectSystemObject), kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0)
    guard let d = devices.first(where: { objectName($0) == deviceName }) else { fail("error: no audio device named \(deviceName)") }
    return d
}
let device = findDevice()

func stream(_ scope: AudioObjectPropertyScope) -> AudioStreamID {
    let streams: [AudioStreamID] = getArray(device, kAudioDevicePropertyStreams, scope, 0)
    guard let s = streams.first else { fail("error: no stream") }
    return s
}

func physicalFormat(_ scope: AudioObjectPropertyScope) -> AudioStreamBasicDescription {
    getProperty(stream(scope), kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal, AudioStreamBasicDescription())
}

func setPhysicalBits(_ scope: AudioObjectPropertyScope, _ bits: UInt32) {
    let s = stream(scope)
    let rate = physicalFormat(scope).mSampleRate
    let available: [AudioStreamRangedDescription] = getArray(s, kAudioStreamPropertyAvailablePhysicalFormats, kAudioObjectPropertyScopeGlobal, AudioStreamRangedDescription())
    guard let f = available.map({ $0.mFormat }).first(where: { $0.mBitsPerChannel == bits && $0.mSampleRate == rate }) else {
        fail("error: no \(bits)-bit format")
    }
    setProperty(s, kAudioStreamPropertyPhysicalFormat, f)
}

func nominalRate() -> Double {
    getProperty(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, 0.0)
}

var timebase = mach_timebase_info_data_t()
mach_timebase_info(&timebase)
func hostSeconds(_ t: UInt64) -> Double { Double(t) * Double(timebase.numer) / Double(timebase.denom) / 1e9 }

//----------------------------------------------------------------------------
// I/O engine: plays prepared samples and records the input in one IOProc
//----------------------------------------------------------------------------

final class Engine {
    let frames: Int
    let output: UnsafeMutablePointer<Float32> // interleaved stereo
    let input: UnsafeMutablePointer<Float32>
    var outFrames = 0, inFrames = 0
    var outStart = -1.0, inStart = -1.0       // sample times of the first frames
    var times: [(sample: Double, host: UInt64)] = []

    init(seconds: Double, rate: Double) {
        frames = Int(seconds * rate)
        output = .allocate(capacity: frames * 2)
        output.initialize(repeating: 0, count: frames * 2)
        input = .allocate(capacity: frames * 2)
        input.initialize(repeating: 0, count: frames * 2)
        times.reserveCapacity(200_000)
    }

    func run(seconds: Double) {
        var procID: AudioDeviceIOProcID?
        AudioDeviceCreateIOProcIDWithBlock(&procID, device, nil) { [self] _, inData, inTime, outData, outTime in
            for buf in UnsafeMutableAudioBufferListPointer(outData) {
                guard let data = buf.mData else { continue }
                let ch = Int(buf.mNumberChannels), n = Int(buf.mDataByteSize) / 4 / ch
                let p = data.assumingMemoryBound(to: Float32.self)
                if outStart < 0 { outStart = outTime.pointee.mSampleTime }
                for i in 0..<n {
                    let k = outFrames + i
                    for c in 0..<ch { p[i * ch + c] = (k < frames && c < 2) ? output[k * 2 + c] : 0 }
                }
                outFrames += n
            }
            for buf in UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inData)) {
                guard let data = buf.mData else { continue }
                let ch = Int(buf.mNumberChannels), n = Int(buf.mDataByteSize) / 4 / ch
                let p = data.assumingMemoryBound(to: Float32.self)
                if inStart < 0 { inStart = inTime.pointee.mSampleTime }
                for i in 0..<n where inFrames + i < frames {
                    for c in 0..<min(ch, 2) { input[(inFrames + i) * 2 + c] = p[i * ch + c] }
                }
                inFrames += n
                if times.count < times.capacity { times.append((inTime.pointee.mSampleTime, inTime.pointee.mHostTime)) }
            }
        }
        AudioDeviceStart(device, procID)
        Thread.sleep(forTimeInterval: seconds)
        AudioDeviceStop(device, procID)
        AudioDeviceDestroyIOProcID(device, procID!)
        inFrames = min(inFrames, frames)
    }

    // Sample time of input frame j minus that of output frame k
    func roundTrip(input j: Int, output k: Int) -> Double {
        (inStart + Double(j)) - (outStart + Double(k))
    }
}

//----------------------------------------------------------------------------
// Pseudo-random test signal and its comparison
//----------------------------------------------------------------------------

struct Rng {
    var state: UInt64 = 0x9E37_79B9_7F4A_7C15
    mutating func next() -> UInt64 {
        state ^= state << 13
        state ^= state >> 7
        state ^= state << 17
        return state
    }
    // Uniform integer of the given bit depth
    mutating func sample(bits: Int) -> Int { Int(Int64(bitPattern: next()) >> (64 - bits)) }
}

// Fills the output with random samples of outBits. Returns them as integers.
func fillRandom(_ e: Engine, outBits: Int) -> [Int32] {
    var rng = Rng()
    var values = [Int32](repeating: 0, count: e.frames * 2)
    let scale = Float32(1 << (outBits - 1))
    for i in 0..<(e.frames * 2) {
        let v = rng.sample(bits: outBits)
        values[i] = Int32(v)
        e.output[i] = Float32(v) / scale
    }
    return values
}

// Input frame j as integers of inBits, and the output frame k as the device
// returns it at inBits (truncated when the input has fewer bits)
final class Comparer {
    let e: Engine
    let sent: [Int32]
    let outBits: Int, inBits: Int
    private var index = [Int64: Int]() // first output frame with each value

    init(e: Engine, sent: [Int32], outBits: Int, inBits: Int) {
        self.e = e
        self.sent = sent
        self.outBits = outBits
        self.inBits = inBits
        for k in 0..<e.frames where index[key(expected(k))] == nil { index[key(expected(k))] = k }
    }

    private func key(_ x: (Int32, Int32)) -> Int64 { Int64(x.0) << 32 | Int64(UInt32(bitPattern: x.1)) }

    func got(_ j: Int) -> (Int32, Int32) {
        let scale = Float32(1 << (inBits - 1))
        return (Int32(e.input[j * 2] * scale), Int32(e.input[j * 2 + 1] * scale))
    }
    func expected(_ k: Int) -> (Int32, Int32) {
        let shift = outBits - inBits
        let l = sent[k * 2], r = sent[k * 2 + 1]
        return shift >= 0 ? (l >> shift, r >> shift) : (l << -shift, r << -shift)
    }
    func matches(_ j: Int, _ k: Int, count: Int = 1) -> Bool {
        guard j + count <= e.inFrames, k + count <= e.frames, k >= 0 else { return false }
        return (0..<count).allSatisfy { got(j + $0) == expected(k + $0) }
    }
    // Output frame that input frame j and the three after it carry
    func find(_ j: Int) -> Int? {
        guard let k = index[key(got(j))], matches(j, k, count: 4) else { return nil }
        return k
    }
    // First input frame that is not silent, and the output frame it carries
    func align() -> (j: Int, k: Int)? {
        guard let j = (0..<e.inFrames).first(where: { got($0) != (0, 0) }), let k = find(j) else { return nil }
        return (j, k)
    }
}

func halLatency() -> String {
    func frames(_ scope: AudioObjectPropertyScope) -> UInt32 {
        let deviceLatency: UInt32 = getProperty(device, kAudioDevicePropertyLatency, scope, 0)
        let safety: UInt32 = getProperty(device, kAudioDevicePropertySafetyOffset, scope, 0)
        let streamLatency: UInt32 = getProperty(stream(scope), kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, 0)
        return deviceLatency + safety + streamLatency
    }
    let buffer: UInt32 = getProperty(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0)
    return "HAL latency+safety: out \(frames(kAudioObjectPropertyScopeOutput)), in \(frames(kAudioObjectPropertyScopeInput)) frames, buffer \(buffer)"
}

//----------------------------------------------------------------------------
// Tests
//----------------------------------------------------------------------------

var args = Array(CommandLine.arguments.dropFirst())
if args.first == "--bits", args.count > 1, let bits = UInt32(args[1]) {
    setPhysicalBits(kAudioObjectPropertyScopeOutput, bits)
    setPhysicalBits(kAudioObjectPropertyScopeInput, bits)
    Thread.sleep(forTimeInterval: 0.5)
    args.removeFirst(2)
}
guard let test = args.first else {
    fail("usage: audiotest [--bits 16|24] loopback [s] | latency [n] | tones [l r] | drift <ppm> [s] | inject <drop|dup> [every] [s] | rate")
}
func arg(_ i: Int) -> String? { args.count > i ? args[i] : nil }

let port = CommandPort()
let rate = nominalRate()
let outBits = Int(physicalFormat(kAudioObjectPropertyScopeOutput).mBitsPerChannel)
let inBits = Int(physicalFormat(kAudioObjectPropertyScopeInput).mBitsPerChannel)
print(String(format: "device rate %.0f Hz, output %d-bit, input %d-bit", rate, outBits, inBits))
var passed = false

switch test {
case "loopback", "inject":
    let isInject = test == "inject"
    let kind = isInject ? (arg(1) ?? "") : ""
    if isInject && kind != "drop" && kind != "dup" { fail("usage: audiotest inject <drop|dup> [every] [seconds]") }
    let every = Int(arg(isInject ? 2 : 99) ?? "") ?? 500
    let seconds = Double(arg(isInject ? 3 : 1) ?? "") ?? 5
    port.command("audio loopback")
    if isInject { port.command("audio inject \(kind) \(every)") }
    port.command("stats reset")
    let e = Engine(seconds: seconds + 1, rate: rate)
    let sent = fillRandom(e, outBits: outBits)
    e.run(seconds: seconds)
    let stats = port.command("stats")
    port.command("stop")
    let cmp = Comparer(e: e, sent: sent, outBits: outBits, inBits: inBits)
    guard let (j0, k0) = cmp.align() else { fail("FAIL: the output did not come back") }
    print(String(format: "first frame back: output %d at input %d, round trip %.0f frames (%.2f ms); %@",
                 k0, j0, e.roundTrip(input: j0, output: k0), e.roundTrip(input: j0, output: k0) / rate * 1000, halLatency()))

    // Walk the input; every discontinuity is classified by where it resumes
    var k = k0, j = j0, compared = 0
    var events: [(input: Int, kind: String, frames: Int)] = []
    while j < e.inFrames && k < e.frames {
        if cmp.matches(j, k) { j += 1; k += 1; compared += 1; continue }
        if cmp.got(j) == (0, 0), let end = (j..<e.inFrames).first(where: { cmp.got($0) != (0, 0) }), cmp.matches(end, k, count: 4) {
            events.append((j, "silence", end - j)) // zeros inserted, nothing lost
            j = end
            continue
        }
        if let k2 = cmp.find(j) {
            events.append((j, k2 > k ? "skip" : "repeat", abs(k2 - k)))
            k = k2
            continue
        }
        // Frames that are not in the output at all: skip to where it resumes
        guard let j2 = ((j + 1)..<max(j + 1, e.inFrames - 4)).first(where: { cmp.find($0) != nil }) else { break }
        let k2 = cmp.find(j2)!
        events.append((j, "garbage", j2 - j))
        j = j2
        k = k2
    }
    let sizes = Dictionary(grouping: events, by: { "\($0.kind) \($0.frames)" }).mapValues(\.count)
    print("compared \(compared) frames; discontinuities: \(events.count) \(sizes.sorted(by: { $0.key < $1.key }))")
    let counters = stats.split(separator: " ").filter { $0.hasPrefix("loop_") || $0.hasPrefix("in_dropped") || $0.hasPrefix("in_duplicated") || $0.hasPrefix("in_underruns") }
    print(counters.joined(separator: " "))
    if isInject {
        // Every injection is one packet skipped or repeated, every packets
        // apart. What follows the first other discontinuity is the host's own
        // doing (macOS loses track of the input after about ten drops).
        let expectedKind = kind == "drop" ? "skip" : "repeat"
        let maxPacket = Int(rate / 1000) + 1
        let firstArtifact = events.firstIndex { $0.kind != expectedKind || $0.frames > maxPacket }
        let clean = Array(events[..<(firstArtifact ?? events.count)])
        let period = Double(every) * rate / 1000
        let spacing = zip(clean.dropFirst(), clean).map { Double($0.input - $1.input) }
        let regular = spacing.allSatisfy { abs($0 - period) <= Double(2 * maxPacket) }
        let counter = counters.first { $0.hasPrefix(kind == "drop" ? "in_dropped=" : "in_duplicated=") }
        let injected = Int(counter?.split(separator: "=").last ?? "") ?? 0
        let expectedCount = Double(seconds * 1000) / Double(every)
        print("injected \(injected) (expected about \(Int(expectedCount))); \(clean.count) seen as one-packet \(expectedKind)s"
              + (spacing.isEmpty ? "" : String(format: ", %.0f to %.0f frames apart (period %.0f)", spacing.min()!, spacing.max()!, period)))
        if let f = firstArtifact {
            print("host artifacts: \(events.count - f) discontinuities from input frame \(events[f].input) on, after \(clean.count) injections")
        }
        passed = abs(Double(injected) - expectedCount) <= 2 && clean.count >= 2 && regular
    } else {
        passed = events.isEmpty && compared > Int(rate * (seconds - 1))
    }

case "latency":
    let count = Int(arg(1) ?? "") ?? 20
    port.command("audio latency")
    port.command("stats reset")
    let spacing = Int(rate / 4) + 7 // varies the position within a packet
    let seconds = 1.0 + Double(count) * Double(spacing) / rate
    let e = Engine(seconds: seconds + 1, rate: rate)
    let starts = (0..<count).map { Int(rate / 2) + $0 * spacing }
    for k in starts { e.output[k * 2] = 0.9; e.output[k * 2 + 1] = 0.9 }
    e.run(seconds: seconds)
    let stats = port.command("stats")
    port.command("stop")
    var found = [Int]()
    var j = 0
    while j < e.inFrames {
        if e.input[j * 2] > 0.5 { found.append(j); j += Int(rate / 10) } else { j += 1 }
    }
    let trips = zip(found, starts).map { e.roundTrip(input: $0, output: $1) / rate * 1000 }
    print("impulses sent \(count), answered \(found.count); \(stats.split(separator: " ").first { $0.hasPrefix("latency_") } ?? "")")
    if !trips.isEmpty {
        print(String(format: "round trip: min %.3f ms, mean %.3f ms, max %.3f ms; %@", trips.min()!, trips.reduce(0, +) / Double(trips.count), trips.max()!, halLatency()))
    }
    passed = found.count == count && (trips.max()! - trips.min()!) < 1.5

case "tones":
    let left = Double(arg(1) ?? "") ?? 1000, right = Double(arg(2) ?? "") ?? 1500
    port.command(args.count > 2 ? "audio tones \(Int(left)) \(Int(right))" : "audio tones")
    let e = Engine(seconds: 2, rate: rate)
    e.run(seconds: 1.5)
    port.command("stop")
    // Rising zero crossings over one second, from 0.3 s on
    func frequency(_ c: Int) -> Double {
        let a = Int(rate * 0.3), b = a + Int(rate)
        var crossings = [Double]()
        for i in a..<b where e.input[i * 2 + c] < 0 && e.input[(i + 1) * 2 + c] >= 0 {
            let y0 = Double(e.input[i * 2 + c]), y1 = Double(e.input[(i + 1) * 2 + c])
            crossings.append(Double(i) - y0 / (y1 - y0))
        }
        guard crossings.count > 1 else { return 0 }
        return Double(crossings.count - 1) / (crossings.last! - crossings.first!) * rate
    }
    let fl = frequency(0), fr = frequency(1)
    print(String(format: "left %.2f Hz (expected %.0f), right %.2f Hz (expected %.0f)", fl, left, fr, right))
    passed = abs(fl - left) < 0.5 && abs(fr - right) < 0.5

case "drift":
    guard let ppm = Int(arg(1) ?? "") else { fail("usage: audiotest drift <ppm> [seconds]") }
    let seconds = Double(arg(2) ?? "") ?? 10
    // Input sample time against host time, after 2 s to let the HAL settle
    func measure(_ ppm: Int) -> Double {
        port.command("audio drift \(ppm)")
        let e = Engine(seconds: seconds + 3, rate: rate)
        e.run(seconds: seconds + 2)
        let t = e.times.filter { hostSeconds($0.host) - hostSeconds(e.times[0].host) > 2 }
        let measured = (t.last!.sample - t.first!.sample) / (hostSeconds(t.last!.host) - hostSeconds(t.first!.host))
        let actual: Double = getProperty(device, kAudioDevicePropertyActualSampleRate, kAudioObjectPropertyScopeGlobal, 0.0)
        let offset = (measured / rate - 1) * 1e6
        print(String(format: "drift %+d ppm: %.3f Hz measured (%+.2f ppm), HAL actual rate %.3f Hz", ppm, measured, offset, actual))
        return offset
    }
    let base = measure(0)
    let offset = measure(ppm)
    port.command("stop")
    print(String(format: "difference %+.2f ppm (requested %+d)", offset - base, ppm))
    passed = abs(offset - base - Double(ppm)) < 2

case "rate":
    let other = rate == 48000 ? 44100.0 : 48000.0
    var ok = true
    for r in [other, rate] {
        setProperty(device, kAudioDevicePropertyNominalSampleRate, r)
        if let evt = port.waitEvent("EVT audio format rate=\(Int(r))", timeout: 3) { print(evt) } else {
            print("no EVT for \(Int(r)) Hz"); ok = false
        }
        let status = port.command("status")
        ok = ok && status.contains("rate=\(Int(r))")
    }
    passed = ok

default:
    fail("unknown test: \(test)")
}

print(passed ? "PASS" : "FAIL")
exit(passed ? 0 : 1)
