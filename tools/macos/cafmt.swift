// cafmt <device name> [rate] [bits]: list or set sample rate / physical bit depth
import CoreAudio
import Foundation
func prop<T>(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal, _ def: T) -> T {
    var addr = AudioObjectPropertyAddress(mSelector: sel, mScope: scope, mElement: kAudioObjectPropertyElementMain)
    var v = def; var size = UInt32(MemoryLayout<T>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &v); return v
}
func array<T>(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope, _ def: T) -> [T] {
    var addr = AudioObjectPropertyAddress(mSelector: sel, mScope: scope, mElement: kAudioObjectPropertyElementMain)
    var size: UInt32 = 0
    AudioObjectGetPropertyDataSize(obj, &addr, 0, nil, &size)
    var a = [T](repeating: def, count: Int(size) / MemoryLayout<T>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &a); return a
}
func name(_ obj: AudioObjectID) -> String {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioObjectPropertyName, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var s: Unmanaged<CFString>?; var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &s); return (s?.takeRetainedValue() as String?) ?? "?"
}
let args = CommandLine.arguments
let devs: [AudioObjectID] = array(AudioObjectID(kAudioObjectSystemObject), kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0)
guard let dev = devs.first(where: { name($0) == args[1] }) else { print("device not found"); exit(1) }
if args.count > 2, let rate = Double(args[2]) {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyNominalSampleRate, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var r = rate; let err = AudioObjectSetPropertyData(dev, &addr, 0, nil, UInt32(MemoryLayout<Double>.size), &r)
    print("set rate \(rate): \(err)"); Thread.sleep(forTimeInterval: 0.5)
}
for scope in [kAudioObjectPropertyScopeInput, kAudioObjectPropertyScopeOutput] {
    let streams: [AudioStreamID] = array(dev, kAudioDevicePropertyStreams, scope, 0)
    for s in streams {
        if args.count > 3, let bits = UInt32(args[3]) {
            let avail: [AudioStreamRangedDescription] = array(s, kAudioStreamPropertyAvailablePhysicalFormats, kAudioObjectPropertyScopeGlobal, AudioStreamRangedDescription())
            let cur: AudioStreamBasicDescription = prop(s, kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal, AudioStreamBasicDescription())
            if var f = avail.map({ $0.mFormat }).first(where: { $0.mBitsPerChannel == bits && $0.mSampleRate == cur.mSampleRate }) {
                var addr = AudioObjectPropertyAddress(mSelector: kAudioStreamPropertyPhysicalFormat, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
                let err = AudioObjectSetPropertyData(s, &addr, 0, nil, UInt32(MemoryLayout<AudioStreamBasicDescription>.size), &f)
                print("set \(scope == kAudioObjectPropertyScopeInput ? "in" : "out") \(bits)-bit: \(err)")
            }
        }
        let f: AudioStreamBasicDescription = prop(s, kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal, AudioStreamBasicDescription())
        print("\(scope == kAudioObjectPropertyScopeInput ? "in " : "out") rate=\(f.mSampleRate) bits=\(f.mBitsPerChannel) bytesPerFrame=\(f.mBytesPerFrame) ch=\(f.mChannelsPerFrame)")
    }
}
