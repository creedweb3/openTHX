// Test player for C2 (docs/MACOS_PORT.md section 5), in place of PipeWire's
// test_pw: plays a raw interleaved float32 file to the default output device
// (the virtual device the engine reads), starting on a multiple of 480 of
// the device's sample time so THX gets the same blocks as test_offline.exe.
//   swiftc -O ca_play.swift -o ca_play -framework CoreAudio -framework AudioToolbox
//   ./ca_play <in.f32> <channels>
// Prints "first at tick N" (the device sample time of the first file frame)
// and exits after the file plus 0.3 s of silence.
import AudioToolbox
import CoreAudio
import Foundation

let args = CommandLine.arguments
guard args.count > 2, let channels = Int(args[2]), channels > 0 else { print("usage: ca_play <in.f32> <channels>"); exit(2) }
let data = try! Data(contentsOf: URL(fileURLWithPath: args[1]))
let samples: [Float] = data.withUnsafeBytes { Array($0.bindMemory(to: Float.self)) }
let totalFrames = samples.count / channels

var addr = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDefaultOutputDevice, mScope: kAudioObjectPropertyScopeGlobal,
                                      mElement: kAudioObjectPropertyElementMain)
var dev = AudioObjectID(kAudioObjectUnknown)
var size = UInt32(MemoryLayout<AudioObjectID>.size)
guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &dev) == noErr else { print("no default output"); exit(1) }
// 480-frame buffers, so the device's sample time steps by whole blocks.
var bufAddr = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyBufferFrameSize, mScope: kAudioObjectPropertyScopeGlobal,
                                         mElement: kAudioObjectPropertyElementMain)
var bufFrames: UInt32 = 480
AudioObjectSetPropertyData(dev, &bufAddr, 0, nil, UInt32(MemoryLayout<UInt32>.size), &bufFrames)

var desc = AudioComponentDescription(componentType: kAudioUnitType_Output, componentSubType: kAudioUnitSubType_HALOutput,
                                     componentManufacturer: kAudioUnitManufacturer_Apple, componentFlags: 0, componentFlagsMask: 0)
let comp = AudioComponentFindNext(nil, &desc)!
var unit: AudioUnit?
AudioComponentInstanceNew(comp, &unit)
var devId = dev
AudioUnitSetProperty(unit!, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &devId, UInt32(MemoryLayout<AudioDeviceID>.size))
var fmt = AudioStreamBasicDescription(mSampleRate: 48000, mFormatID: kAudioFormatLinearPCM,
                                      mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked, mBytesPerPacket: UInt32(4 * channels),
                                      mFramesPerPacket: 1, mBytesPerFrame: UInt32(4 * channels), mChannelsPerFrame: UInt32(channels),
                                      mBitsPerChannel: 32, mReserved: 0)
guard AudioUnitSetProperty(unit!, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, UInt32(MemoryLayout<AudioStreamBasicDescription>.size)) == noErr else {
    print("the device rejects \(channels) channels float at 48 kHz"); exit(1)
}

final class PlayState {
    var samples: [Float] = []
    var channels = 2
    var totalFrames = 0
    var pos = 0           // frames of the file sent
    var started = false
    var firstTick: Double = -1
    var done = false
    var tail = 0
}
let state = PlayState()
state.samples = samples
state.channels = channels
state.totalFrames = totalFrames
// Only its refCon, no top-level variable: a C callback cannot capture.
func renderProc(_ ref: UnsafeMutableRawPointer, _ flags: UnsafeMutablePointer<AudioUnitRenderActionFlags>, _ ts: UnsafePointer<AudioTimeStamp>,
                _ bus: UInt32, _ frames: UInt32, _ io: UnsafeMutablePointer<AudioBufferList>?) -> OSStatus {
    let st = Unmanaged<PlayState>.fromOpaque(ref).takeUnretainedValue()
    let ch = st.channels
    let buf = io!.pointee.mBuffers
    let dst = buf.mData!.assumingMemoryBound(to: Float.self)
    let n = Int(frames)
    memset(dst, 0, n * ch * 4)
    let tick = ts.pointee.mSampleTime
    if !st.started {
        if tick.truncatingRemainder(dividingBy: 480) != 0 { return noErr }  // wait for the grid
        st.started = true
        st.firstTick = tick
    }
    if st.pos < st.totalFrames {
        let m = min(n, st.totalFrames - st.pos)
        st.samples.withUnsafeBufferPointer { p in
            memcpy(dst, p.baseAddress! + st.pos * ch, m * ch * 4)
        }
        st.pos += m
    } else {
        st.tail += n
        if st.tail >= 48000 / 3 { st.done = true }
    }
    return noErr
}
var cb = AURenderCallbackStruct(inputProc: renderProc, inputProcRefCon: Unmanaged.passUnretained(state).toOpaque())
AudioUnitSetProperty(unit!, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Global, 0, &cb, UInt32(MemoryLayout<AURenderCallbackStruct>.size))
guard AudioUnitInitialize(unit!) == noErr, AudioOutputUnitStart(unit!) == noErr else { print("output unit did not start"); exit(1) }
while !state.done { Thread.sleep(forTimeInterval: 0.05) }
AudioOutputUnitStop(unit!)
print("first at tick \(Int(state.firstTick)), \(totalFrames) frames played")
