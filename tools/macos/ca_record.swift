// Test recorder for C2: records an input device (the "headphones" stand-in,
// BlackHole 2ch, whose input is what the engine played to its output) for
// a number of seconds, stereo interleaved float32, and prints "first at
// tick N" (the device sample time of the first recorded frame).
//   swiftc -O ca_record.swift -o ca_record -framework CoreAudio
//   ./ca_record <out.f32> <seconds> <device name part>
import CoreAudio
import Foundation

let args = CommandLine.arguments
guard args.count > 3, let seconds = Double(args[2]) else { print("usage: ca_record <out.f32> <seconds> <device name part>"); exit(2) }

func name(_ id: AudioObjectID) -> String {
    var a = AudioObjectPropertyAddress(mSelector: kAudioObjectPropertyName, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var s: CFString = "" as CFString
    var size = UInt32(MemoryLayout<CFString>.size)
    return AudioObjectGetPropertyData(id, &a, 0, nil, &size, &s) == noErr ? (s as String) : ""
}
var addr = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDevices, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
var size: UInt32 = 0
AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size)
var ids = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.size)
AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &ids)
guard let dev = ids.first(where: { name($0).lowercased().contains(args[3].lowercased()) }) else { print("no device named like \(args[3])"); exit(1) }
var bufAddr = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyBufferFrameSize, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
var bufFrames: UInt32 = 480
AudioObjectSetPropertyData(dev, &bufAddr, 0, nil, UInt32(MemoryLayout<UInt32>.size), &bufFrames)

final class RecState { var out: [Float] = []; var firstTick: Double = -1; var channels = 0; var expect: Double = -1; var skipped = 0 }
let state = RecState()
let want = Int(seconds * 48000)
var procID: AudioDeviceIOProcID?
let status = AudioDeviceCreateIOProcIDWithBlock(&procID, dev, nil) { _, inData, inTime, _, _ in
    let bufs = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inData))
    guard let b = bufs.first, b.mNumberChannels >= 2 else { return }
    let ch = Int(b.mNumberChannels)
    let n = Int(b.mDataByteSize) / (4 * ch)
    let p = b.mData!.assumingMemoryBound(to: Float.self)
    let tick = inTime.pointee.mSampleTime
    if state.expect >= 0 && tick != state.expect { state.skipped += 1 }
    state.expect = tick + Double(n)
    if state.firstTick < 0 { state.firstTick = tick; state.channels = ch }
    if state.out.count / 2 >= want { return }
    state.out.reserveCapacity(want * 2)
    for f in 0..<n { state.out.append(p[f * ch]); state.out.append(p[f * ch + 1]) }
}
guard status == noErr, AudioDeviceStart(dev, procID) == noErr else { print("cannot record \(name(dev))"); exit(1) }
while state.out.count / 2 < want { Thread.sleep(forTimeInterval: 0.05) }
AudioDeviceStop(dev, procID)
AudioDeviceDestroyIOProcID(dev, procID!)
state.out.withUnsafeBufferPointer { p in
    try! Data(buffer: p).write(to: URL(fileURLWithPath: args[1]))
}
print("first at tick \(Int(state.firstTick)), \(state.out.count / 2) frames recorded from \(name(dev)) (\(state.channels) ch), \(state.skipped) skipped cycles")
