// midimon [seconds]: connects to the "MIDI Audio Tester" source and prints what arrives
import CoreMIDI
import Foundation
let seconds = Double(CommandLine.arguments.dropFirst().first ?? "3") ?? 3
func name(_ o: MIDIObjectRef) -> String {
    var s: Unmanaged<CFString>?
    MIDIObjectGetStringProperty(o, kMIDIPropertyDisplayName, &s)
    return (s?.takeRetainedValue() as String?) ?? "?"
}
var client = MIDIClientRef(), port = MIDIPortRef()
MIDIClientCreateWithBlock("mon" as CFString, &client, nil)
var count = 0
var lines: [String] = []
let lock = NSLock()
MIDIInputPortCreateWithProtocol(client, "in" as CFString, ._1_0, &port) { list, _ in
    var p = list.pointee.packet
    for _ in 0..<list.pointee.numPackets {
        let w = p.words.0
        lock.lock(); count += 1; if lines.count < 12 { lines.append(String(format: "%08x", w)) }; lock.unlock()
        p = MIDIEventPacketNext(&p).pointee
    }
}
for i in 0..<MIDIGetNumberOfSources() where name(MIDIGetSource(i)).contains("MIDI Audio Tester") {
    MIDIPortConnectSource(port, MIDIGetSource(i), nil)
}
RunLoop.current.run(until: Date().addingTimeInterval(seconds))
lock.lock(); print("received \(count) UMP words"); print(lines.joined(separator: " ")); lock.unlock()
