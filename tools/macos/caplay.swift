// caplay <device name> <seconds> <freq>: plays a sine to the device's output via an IOProc
import CoreAudio
import Foundation
func name(_ obj: AudioObjectID) -> String {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioObjectPropertyName, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var s: Unmanaged<CFString>?; var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &s); return (s?.takeRetainedValue() as String?) ?? "?"
}
let args = CommandLine.arguments
var addr = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDevices, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
var size: UInt32 = 0
AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size)
var devs = [AudioObjectID](repeating: 0, count: Int(size) / 4)
AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &devs)
guard let dev = devs.first(where: { name($0) == args[1] }) else { print("device not found"); exit(1) }
let seconds = Double(args[2])!, freq = Double(args[3])!
var rateAddr = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyNominalSampleRate, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
var rate = 0.0; size = 8
AudioObjectGetPropertyData(dev, &rateAddr, 0, nil, &size, &rate)
var phase = 0.0
var procID: AudioDeviceIOProcID?
AudioDeviceCreateIOProcIDWithBlock(&procID, dev, nil) { _, _, _, outData, _ in
    let abl = UnsafeMutableAudioBufferListPointer(outData)
    for buf in abl {
        let ch = Int(buf.mNumberChannels)
        let frames = Int(buf.mDataByteSize) / 4 / ch
        let p = buf.mData!.assumingMemoryBound(to: Float32.self)
        var ph = phase
        for i in 0..<frames {
            let v = Float32(0.25 * sin(ph))
            for c in 0..<ch { p[i * ch + c] = v }
            ph += 2 * Double.pi * freq / rate
        }
        phase = ph.truncatingRemainder(dividingBy: 2 * Double.pi)
    }
}
AudioDeviceStart(dev, procID)
Thread.sleep(forTimeInterval: seconds)
AudioDeviceStop(dev, procID)
print("played \(seconds)s at \(rate) Hz")
