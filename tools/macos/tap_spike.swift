// macOS spike M0, part 2 (docs/MACOS_PORT.md): capture one process' audio by
// pid with a CoreAudio process tap (macOS 14.2+), the Windows-like path for
// the macOS backend. Plays a file with afplay, taps afplay's pid through an
// aggregate device, records two seconds and reports what came in.
//   swiftc -O tap_spike.swift -o tap_spike -framework CoreAudio -framework AudioToolbox
//   ./tap_spike <wav file>
import AudioToolbox
import CoreAudio
import Foundation

func check(_ status: OSStatus, _ what: String) {
    if status != noErr {
        print("FAIL \(what): OSStatus \(status)")
        exit(1)
    }
}

func pid2object(_ pid: pid_t) -> AudioObjectID {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyTranslatePIDToProcessObject,
                                          mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var p = pid
    var obj = AudioObjectID(kAudioObjectUnknown)
    var size = UInt32(MemoryLayout<AudioObjectID>.size)
    check(AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, UInt32(MemoryLayout<pid_t>.size), &p, &size, &obj),
          "pid -> process object")
    return obj
}

func processIsRunningOutput(_ obj: AudioObjectID) -> Bool {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioProcessPropertyIsRunningOutput,
                                          mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var v: UInt32 = 0
    var size = UInt32(MemoryLayout<UInt32>.size)
    return AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &v) == noErr && v != 0
}

func defaultOutputUID() -> String {
    var addr = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDefaultOutputDevice,
                                          mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var dev = AudioObjectID(kAudioObjectUnknown)
    var size = UInt32(MemoryLayout<AudioObjectID>.size)
    check(AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &dev), "default output device")
    var uidAddr = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyDeviceUID,
                                             mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var uid: CFString = "" as CFString
    var usize = UInt32(MemoryLayout<CFString>.size)
    check(AudioObjectGetPropertyData(dev, &uidAddr, 0, nil, &usize, &uid), "device UID")
    return uid as String
}

let args = CommandLine.arguments
guard args.count > 1 else { print("usage: tap_spike <wav>"); exit(2) }
if #available(macOS 14.2, *) {
    let outUID = defaultOutputUID()
    print("default output: \(outUID)")
    let player = Process()
    player.executableURL = URL(fileURLWithPath: "/usr/bin/afplay")
    player.arguments = [args[1]]
    try! player.run()
    Thread.sleep(forTimeInterval: 0.7)
    let pid = player.processIdentifier
    let obj = pid2object(pid)
    print("afplay pid \(pid) -> process object \(obj), running: \(player.isRunning), playing to a device: \(processIsRunningOutput(obj))")

    let desc = CATapDescription(stereoMixdownOfProcesses: [obj])
    desc.uuid = UUID()
    desc.muteBehavior = .unmuted
    var tap = AudioObjectID(kAudioObjectUnknown)
    check(AudioHardwareCreateProcessTap(desc, &tap), "create process tap")
    print("tap object \(tap)")

    // An aggregate device that only holds the tap, to run an IO proc on it.
    let aggDesc: [String: Any] = [
        kAudioAggregateDeviceNameKey: "openthx-tap-spike",
        kAudioAggregateDeviceUIDKey: "openthx-tap-spike-\(UUID().uuidString)",
        kAudioAggregateDeviceIsPrivateKey: true,
        kAudioAggregateDeviceTapAutoStartKey: true,
        // The default output device gives the aggregate its clock (Apple's AudioCap sample does the same).
        kAudioAggregateDeviceMainSubDeviceKey: outUID,
        kAudioAggregateDeviceSubDeviceListKey: [[kAudioSubDeviceUIDKey: outUID]],
        kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: desc.uuid.uuidString, kAudioSubTapDriftCompensationKey: false]],
    ]
    var agg = AudioObjectID(kAudioObjectUnknown)
    check(AudioHardwareCreateAggregateDevice(aggDesc as CFDictionary, &agg), "create aggregate device")

    final class Stats { var frames = 0; var nonZero = 0; var peak: Float = 0; var channels = 0 }
    let stats = Stats()
    var procID: AudioDeviceIOProcID?
    check(AudioDeviceCreateIOProcIDWithBlock(&procID, agg, nil) { _, inData, _, _, _ in
        let bufs = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inData))
        for b in bufs {
            let n = Int(b.mDataByteSize) / 4
            stats.channels = Int(b.mNumberChannels)
            let p = b.mData!.assumingMemoryBound(to: Float.self)
            for i in 0..<n {
                let v = p[i]
                if v != 0 { stats.nonZero += 1 }
                if abs(v) > stats.peak { stats.peak = abs(v) }
            }
            stats.frames += n / max(1, Int(b.mNumberChannels))
        }
    }, "io proc")
    check(AudioDeviceStart(agg, procID), "start aggregate device")
    Thread.sleep(forTimeInterval: 2.0)
    print("after 2 s: afplay running \(player.isRunning), playing to a device: \(processIsRunningOutput(obj))")
    AudioDeviceStop(agg, procID)
    AudioDeviceDestroyIOProcID(agg, procID!)
    AudioHardwareDestroyAggregateDevice(agg)
    AudioHardwareDestroyProcessTap(tap)
    player.terminate()
    print("captured \(stats.frames) frames, \(stats.channels) ch, \(stats.nonZero) non-zero samples, peak \(stats.peak)")
    if stats.frames > 0 && stats.nonZero > 0 { print("PASS process tap captures afplay by pid") } else { print("FAIL nothing captured"); exit(1) }
} else {
    print("FAIL macOS 14.2+ needed for process taps")
    exit(1)
}
