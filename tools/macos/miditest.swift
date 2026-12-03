// miditest: runs a MIDI test of the MIDI Audio Tester and checks what arrives.
//
//   miditest echo [sysex_bytes ...]   echo of every message type and of SysEx
//                                     with the given payload sizes
//   miditest sweep [interval_us]      CC / pitch bend / aftertouch sweeps
//   miditest smf                      embedded song with MIDI clock
//   miditest flood [count]            maximum throughput
//   miditest abort                    song stopped halfway: cleanup and resume
//   miditest ports [count]            port names, and echo through each port
//
// It starts the test over the CDC port (the only usbmodem device), listens
// on the device's MIDI source, and exits with 1 if the check fails.
import CoreMIDI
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

    // Sends a command and returns its reply line; EVT lines are kept
    func command(_ text: String) -> String {
        let line = Array((text + "\n").utf8)
        _ = line.withUnsafeBytes { write(fd, $0.baseAddress, $0.count) }
        while let l = readLine(timeout: 2) {
            if l.hasPrefix("EVT ") { events.append(l); continue }
            if l.hasPrefix("OK") || l.hasPrefix("ERR") { return l }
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
// MIDI input: byte stream -> messages with host timestamps (ns)
//----------------------------------------------------------------------------

struct Message {
    let bytes: [UInt8]
    let time: UInt64
}

func messageLength(_ status: UInt8) -> Int {
    switch status {
    case 0x80...0xBF, 0xE0...0xEF, 0xF2: return 3
    case 0xC0...0xDF, 0xF1, 0xF3: return 2
    default: return 1
    }
}

final class Receiver {
    private let lock = NSLock()
    private var messages = [Message]()
    private var sysex: [UInt8]?
    private var status: UInt8 = 0
    private var data = [UInt8]()
    private var timebase = mach_timebase_info_data_t()
    private var bytesReceived = 0

    init() { mach_timebase_info(&timebase) }

    func feed(_ bytes: UnsafeRawBufferPointer, hostTime: UInt64) {
        let t = hostTime * UInt64(timebase.numer) / UInt64(timebase.denom)
        lock.lock()
        defer { lock.unlock() }
        bytesReceived += bytes.count
        for b in bytes {
            if b >= 0xF8 { messages.append(Message(bytes: [b], time: t)); continue }
            if b == 0xF0 { sysex = [b]; continue }
            if b == 0xF7 {
                if sysex != nil { sysex!.append(b); messages.append(Message(bytes: sysex!, time: t)) }
                sysex = nil
                continue
            }
            if sysex != nil {
                if b < 0x80 { sysex!.append(b); continue }
                sysex = nil // interrupted by a status byte
            }
            if b >= 0x80 {
                status = b
                data = []
                if messageLength(b) == 1 { messages.append(Message(bytes: [b], time: t)); status = 0 }
                continue
            }
            guard status != 0 else { continue }
            data.append(b)
            if data.count == messageLength(status) - 1 {
                messages.append(Message(bytes: [status] + data, time: t))
                data = []
                if status >= 0xF0 { status = 0 }
            }
        }
    }

    var count: Int { lock.lock(); defer { lock.unlock() }; return messages.count }
    var bytes: Int { lock.lock(); defer { lock.unlock() }; return bytesReceived }
    func snapshot() -> [Message] { lock.lock(); defer { lock.unlock() }; return messages }
}

func displayName(_ obj: MIDIObjectRef) -> String {
    var s: Unmanaged<CFString>?
    MIDIObjectGetStringProperty(obj, kMIDIPropertyDisplayName, &s)
    return (s?.takeRetainedValue() as String?) ?? ""
}

func objectName(_ obj: MIDIObjectRef) -> String {
    var s: Unmanaged<CFString>?
    MIDIObjectGetStringProperty(obj, kMIDIPropertyName, &s)
    return (s?.takeRetainedValue() as String?) ?? ""
}

// The device's endpoints in port order (one entity per port)
func deviceEndpoints(source: Bool) -> [MIDIEndpointRef] {
    let n = source ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations()
    return (0..<n).map { source ? MIDIGetSource($0) : MIDIGetDestination($0) }.filter { e in
        var entity = MIDIEntityRef(), device = MIDIDeviceRef()
        MIDIEndpointGetEntity(e, &entity)
        MIDIEntityGetDevice(entity, &device)
        return objectName(device) == deviceName
    }
}

func findEndpoint(source: Bool) -> MIDIEndpointRef {
    guard let e = deviceEndpoints(source: source).first else {
        fail("error: no MIDI \(source ? "source" : "destination") of \(deviceName)")
    }
    return e
}

let receiver = Receiver()
var client = MIDIClientRef(), inPort = MIDIPortRef(), outPort = MIDIPortRef()
MIDIClientCreateWithBlock("miditest" as CFString, &client, nil)
let dataOffset = MemoryLayout<MIDIPacket>.offset(of: \MIDIPacket.data) ?? 10
MIDIInputPortCreateWithBlock(client, "in" as CFString, &inPort) { list, _ in
    for packet in list.unsafeSequence() {
        let raw = UnsafeRawPointer(packet) + dataOffset
        receiver.feed(UnsafeRawBufferPointer(start: raw, count: Int(packet.pointee.length)),
                      hostTime: packet.pointee.timeStamp)
    }
}
MIDIOutputPortCreate(client, "out" as CFString, &outPort)
MIDIPortConnectSource(inPort, findEndpoint(source: true), nil)
let destination = findEndpoint(source: false)

// Sends one message; SysEx goes out in 16 KB pieces
func send(_ bytes: [UInt8], to destination: MIDIEndpointRef = destination) {
    let size = 65536
    let buf = UnsafeMutableRawPointer.allocate(byteCount: size, alignment: 8)
    defer { buf.deallocate() }
    let list = buf.bindMemory(to: MIDIPacketList.self, capacity: 1)
    var offset = 0
    repeat {
        let n = min(16384, bytes.count - offset)
        var packet = MIDIPacketListInit(list)
        bytes[offset..<(offset + n)].withUnsafeBufferPointer {
            packet = MIDIPacketListAdd(list, size, packet, 0, n, $0.baseAddress!)
        }
        MIDISend(outPort, destination, list)
        offset += n
    } while offset < bytes.count
}

func wait(seconds: Double, until done: () -> Bool) -> Bool {
    let deadline = Date().addingTimeInterval(seconds)
    while Date() < deadline {
        if done() { return true }
        RunLoop.current.run(until: Date().addingTimeInterval(0.01))
    }
    return done()
}

func hex(_ bytes: [UInt8], limit: Int = 12) -> String {
    let s = bytes.prefix(limit).map { String(format: "%02X", $0) }.joined(separator: " ")
    return bytes.count > limit ? s + " ... (\(bytes.count) bytes)" : s
}

func marker(_ text: String) -> [UInt8] {
    [0xF0, 0x7D] + Array(text.utf8) + [0xF7]
}

// Waits for the device's "MAT <test> end" marker and returns the messages
// between the start and end markers
func capture(_ test: String, timeout: Double) -> [Message] {
    let start = marker("MAT \(test) start"), end = marker("MAT \(test) end")
    var result: [Message]?
    _ = wait(seconds: timeout) {
        let all = receiver.snapshot()
        guard let e = all.lastIndex(where: { $0.bytes == end }) else { return false }
        guard let s = all[..<e].lastIndex(where: { $0.bytes == start }) else { return false }
        result = Array(all[(s + 1)..<e])
        return true
    }
    guard let result else { fail("FAIL: no '\(test)' markers within \(timeout) s (received \(receiver.count) messages)") }
    return result
}

// Compares received messages with the expected ones; prints the first mismatch
func compare(_ got: [Message], _ expected: [[UInt8]]) -> Bool {
    for i in 0..<min(got.count, expected.count) where got[i].bytes != expected[i] {
        print("mismatch at \(i): got \(hex(got[i].bytes)), expected \(hex(expected[i]))")
        return false
    }
    if got.count != expected.count {
        print("count: got \(got.count), expected \(expected.count)")
        return false
    }
    return true
}

func ms(_ ns: UInt64) -> Double { Double(ns) / 1e6 }

//----------------------------------------------------------------------------
// Tests
//----------------------------------------------------------------------------

let args = Array(CommandLine.arguments.dropFirst())
guard let test = args.first else {
    fail("usage: miditest echo [sysex_bytes ...] | sweep [interval_us] | smf | flood [count] | abort | ports [count]")
}
let port = CommandPort()
var passed = false

switch test {
case "echo":
    let sizes = args.count > 1 ? args.dropFirst().map { Int($0) ?? 0 } : [0, 1, 2, 3, 4, 5, 6, 100, 1000, 10000, 65536]
    var messages = [[UInt8]]()
    for ch in UInt8(0)..<16 {
        messages += [[0x90 | ch, 60, 100], [0xA0 | ch, 60, 50], [0xB0 | ch, 7, 100 + ch],
                     [0xC0 | ch, 5 + ch], [0xD0 | ch, 64], [0xE0 | ch, ch, 0x40], [0x80 | ch, 60, 0]]
    }
    messages += [[0xF1, 0x23], [0xF2, 0x10, 0x20], [0xF3, 5], [0xF6]]
    messages += [[0xF8], [0xFA], [0xFB], [0xFC], [0xFE], [0xFF]]
    for size in sizes {
        messages.append([0xF0] + (0..<size).map { UInt8(($0 * 7 + size) & 0x7F) } + [0xF7])
    }

    print(port.command("midi echo"))
    let nonce = String(UInt32.random(in: 0...UInt32.max), radix: 16)
    let hostMarker = marker("host echo \(nonce)")
    let before = receiver.count
    send(hostMarker)
    guard wait(seconds: 3, until: { receiver.snapshot().contains { $0.bytes == hostMarker } }) else {
        fail("FAIL: marker not echoed")
    }
    let t0 = Date()
    for m in messages { send(m) }
    let total = messages.count
    // Done when every message is back, or when no byte arrived for 3 s
    var lastBytes = -1, lastChange = Date()
    _ = wait(seconds: 600) {
        let all = receiver.snapshot()
        guard let s = all.firstIndex(where: { $0.bytes == hostMarker }) else { return false }
        if receiver.bytes != lastBytes { lastBytes = receiver.bytes; lastChange = Date() }
        return all.count - s - 1 >= total || Date().timeIntervalSince(lastChange) > 3
    }
    let elapsed = Date().timeIntervalSince(t0)
    let all = receiver.snapshot()
    let s = all.firstIndex { $0.bytes == hostMarker }!
    print("messages before the marker: \(s - before) (macOS MIDI-CI and the like)")
    let got = Array(all[(s + 1)...])
    let bytes = messages.reduce(0) { $0 + $1.count }
    print(String(format: "sent %d messages (%d bytes), received %d in %.2f s", total, bytes, got.count, elapsed))
    passed = compare(got, messages)
    print(port.command("stop"))

case "sweep":
    let interval = args.count > 1 ? Int(args[1]) ?? 1000 : 1000
    var expected = [[UInt8]]()
    for ch in UInt8(0)..<16 {
        for k in 0..<120 { expected.append([0xB0 | ch, UInt8(k), UInt8(k)]) }
        for k in 0..<129 { expected.append([0xB0 | ch, 1, k < 128 ? UInt8(k) : 0]) }
        for k in 0..<130 {
            let v = k < 128 ? k * 128 : (k == 128 ? 16383 : 8192)
            expected.append([0xE0 | ch, UInt8(v & 0x7F), UInt8(v >> 7)])
        }
        for k in 0..<129 { expected.append([0xD0 | ch, k < 128 ? UInt8(k) : 0]) }
        for k in 0..<128 { expected.append([0xA0 | ch, UInt8(k), UInt8(k)]) }
        for k in 0..<129 { expected.append([0xA0 | ch, 60, k < 128 ? UInt8(k) : 0]) }
    }
    print(port.command("midi sweep \(interval)"))
    let timeout = Double(expected.count * interval) / 1e6 + 10
    let got = capture("sweep", timeout: timeout)
    if let evt = port.waitEvent("EVT midi sweep", timeout: 2) { print(evt) }
    if got.count > 1 {
        let span = ms(got.last!.time - got.first!.time)
        print(String(format: "%d messages over %.1f ms (expected %.1f ms)", got.count, span,
                     Double((expected.count - 1) * interval) / 1000))
    }
    passed = compare(got, expected)

case "flood":
    let count = args.count > 1 ? Int(args[1]) ?? 100000 : 100000
    print(port.command("midi flood \(count)"))
    let got = capture("flood", timeout: 120)
    if let evt = port.waitEvent("EVT midi flood", timeout: 2) { print(evt) }
    let expected = (0..<count).map { i -> [UInt8] in
        [0xE0 | UInt8((i >> 14) & 15), UInt8(i & 0x7F), UInt8((i >> 7) & 0x7F)]
    }
    if got.count > 1 {
        let span = Double(got.last!.time - got.first!.time) / 1e9
        print(String(format: "%d messages in %.3f s: %.0f messages/s, %.0f bytes/s of USB-MIDI",
                     got.count, span, Double(got.count - 1) / span, Double(got.count - 1) * 4 / span))
    }
    passed = compare(got, expected)

case "smf":
    print(port.command("midi smf"))
    let got = capture("smf", timeout: 30)
    if let evt = port.waitEvent("EVT midi smf", timeout: 2) { print(evt) }
    let clocks = got.filter { $0.bytes == [0xF8] }
    let channel = got.filter { $0.bytes[0] >= 0x80 && $0.bytes[0] < 0xF0 }
    let noteOns = channel.filter { $0.bytes[0] & 0xF0 == 0x90 && $0.bytes[2] > 0 }
    let sysex = got.filter { $0.bytes[0] == 0xF0 }
    print("messages \(got.count): clocks \(clocks.count), channel \(channel.count) (note-ons \(noteOns.count)), sysex \(sysex.count)")
    var ok = got.first?.bytes == [0xFA] && got.last?.bytes == [0xFC]
    ok = ok && clocks.count == 768 && channel.count == 404 && noteOns.count == 192
    ok = ok && sysex.count == 1 && sysex[0].bytes == [0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7]
    if clocks.count == 768 {
        // 120 BPM for clocks 0-383 (20.833 ms apart), 150 BPM after (16.667 ms)
        for (name, range, nominal) in [("120 BPM", 1..<384, 1e3 * 60 / 120 / 24), ("150 BPM", 385..<768, 1e3 * 60 / 150 / 24)] {
            let d = range.map { ms(clocks[$0].time - clocks[$0 - 1].time) }
            let mean = d.reduce(0, +) / Double(d.count)
            let worst = d.map { abs($0 - nominal) }.max()!
            print(String(format: "clock interval at %@: mean %.3f ms (nominal %.3f), worst deviation %.3f ms", name, mean, nominal, worst))
            ok = ok && abs(mean - nominal) < 0.05
        }
        // Every note-on is on the eighth-note grid, so it shares a clock's time
        var worst = 0.0
        for n in noteOns {
            let nearest = clocks.map { abs(Double(Int64(n.time) - Int64($0.time))) / 1e6 }.min()!
            worst = max(worst, nearest)
        }
        print(String(format: "note-on to nearest clock: worst %.3f ms", worst))
        let span = ms(got.last!.time - got.first!.time)
        print(String(format: "Start to Stop: %.1f ms (nominal 14400.0)", span))
        ok = ok && abs(span - 14400) < 20
    }
    passed = ok

case "ports":
    // Names of the ports, and echo through each: what goes out on port i
    // must come back on port i only
    let sources = deviceEndpoints(source: true), destinations = deviceEndpoints(source: false)
    for i in 0..<max(sources.count, destinations.count) {
        let out = i < destinations.count ? displayName(destinations[i]) : "-"
        let input = i < sources.count ? displayName(sources[i]) : "-"
        print("port \(i + 1): out \"\(out)\", in \"\(input)\"")
    }
    print(port.command("midi echo"))
    let lock = NSLock()
    var got = [[UInt8]](repeating: [], count: sources.count)
    var portsIn = MIDIPortRef()
    MIDIInputPortCreateWithBlock(client, "ports" as CFString, &portsIn) { list, refCon in
        let index = Int(bitPattern: refCon) - 1
        for packet in list.unsafeSequence() {
            let raw = (UnsafeRawPointer(packet) + dataOffset).assumingMemoryBound(to: UInt8.self)
            let n = Int(packet.pointee.length)
            var i = 0
            while i + 2 < n {
                if raw[i] == 0x9F { lock.lock(); got[index].append(raw[i + 1]); lock.unlock(); i += 3 } else { i += 1 }
            }
        }
    }
    for (i, s) in sources.enumerated() { MIDIPortConnectSource(portsIn, s, UnsafeMutableRawPointer(bitPattern: i + 1)) }
    _ = wait(seconds: 0.3) { false }
    for (i, d) in destinations.enumerated() {
        send([0x9F, UInt8(100 + i), 1], to: d)
        send([0x8F, UInt8(100 + i), 0], to: d)
    }
    let expectedNotes = destinations.indices.map { [UInt8(100 + $0)] }
    _ = wait(seconds: 3) { lock.lock(); defer { lock.unlock() }; return got == expectedNotes }
    lock.lock()
    let result = got
    lock.unlock()
    print("echo by port: \(result.enumerated().map { "\($0.offset + 1): \($0.element.map { Int($0) - 99 })" }.joined(separator: ", "))")
    print(port.command("stop"))
    let wanted = args.count > 1 ? Int(args[1]) : nil
    passed = result == expectedNotes && sources.count == destinations.count && (wanted == nil || sources.count == wanted)

case "abort":
    // Stops the song after 3 s: every sounding note must be released and
    // Stop sent before the end marker, and the default behaviour must resume
    print(port.command("midi smf"))
    _ = wait(seconds: 3) { false }
    print(port.command("stop"))
    let got = capture("smf", timeout: 5)
    var sounding = Set<[UInt8]>()
    for m in got where m.bytes[0] & 0xE0 == 0x80 {
        let key = [m.bytes[0] & 0x0F, m.bytes[1]]
        if m.bytes[0] & 0xF0 == 0x90 && m.bytes[2] > 0 { sounding.insert(key) } else { sounding.remove(key) }
    }
    let status = port.command("status")
    print("messages \(got.count), last \(hex(got.last?.bytes ?? [])), notes left sounding \(sounding.count)")
    print(status.prefix(40))
    passed = got.first?.bytes == [0xFA] && got.last?.bytes == [0xFC] && sounding.isEmpty
        && got.count < 1175 && status.contains("midi=default")

default:
    fail("unknown test: \(test)")
}

print(passed ? "PASS" : "FAIL")
exit(passed ? 0 : 1)
