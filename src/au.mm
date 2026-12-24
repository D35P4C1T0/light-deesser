#include "dsp.h"
#include "editor.h"
#import <AudioToolbox/AudioToolbox.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <Cocoa/Cocoa.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{

constexpr OSType kAUType = 'aufx';
constexpr OSType kAUSubType = 'LdEs';
constexpr OSType kAUManufacturer = 'LgDs';
constexpr SInt32 kAUVersion = 0x00010000;

struct ParamDef
{
    const char* name;
    float lo, hi, def;
    AudioUnitParameterUnit unit;
    bool readOnly;
    const char* choices[4]{};
};

constexpr ParamDef kParams[11] = {
    {"On", 0.f, 1.f, 1.f, kAudioUnitParameterUnit_Indexed, false, {"Off", "On"}},
    {"Threshold", -60.f, 0.f, -20.f, kAudioUnitParameterUnit_Decibels, false},
    {"Intensity", 1.f, 10.f, 4.f, kAudioUnitParameterUnit_Generic, false},
    {"Sharpness", 0.f, 20.f, 10.f, kAudioUnitParameterUnit_Generic, false},
    {"Frequency Range", 0.f, 3.f, 2.f, kAudioUnitParameterUnit_Indexed, false, {"Low-Hi", "Mid-Hi", "High", "Hi-End"}},
    {"Quality", 0.f, 3.f, 1.f, kAudioUnitParameterUnit_Indexed, false, {"1×", "2×", "4×", "8×"}},
    {"Mix", 0.f, 100.f, 100.f, kAudioUnitParameterUnit_Percent, false},
    {"Make Up", -10.f, 20.f, 0.f, kAudioUnitParameterUnit_Decibels, false},
    {"Output Mode", 0.f, 2.f, 0.f, kAudioUnitParameterUnit_Indexed, false, {"Normal", "Diff", "Filter"}},
    {"Bypass", 0.f, 1.f, 0.f, kAudioUnitParameterUnit_Indexed, false, {"Off", "On"}},
    {"S Gain Reduction", 0.f, 100.f, 0.f, kAudioUnitParameterUnit_Decibels, true},
};

struct PropListener
{
    AudioUnitPropertyID id;
    AudioUnitPropertyListenerProc proc;
    void* userData;
};

struct RenderNotify
{
    AURenderCallback proc;
    void* userData;
};

struct AUInstance
{
    AudioComponentPlugInInterface iface{};
    AudioComponentInstance componentInstance = nullptr;

    light::DSP dsp;
    std::array<std::atomic<float>, 11> params;
    std::atomic<bool> dirty{true};

    bool initialized = false;
    double sampleRate = 48000.0;
    UInt32 inChannels = 2, outChannels = 2;
    UInt32 maxFrames = 4096;
    UInt32 inPlace = 1;
    OSStatus lastRenderError = noErr;
    SInt32 presetNumber = -1;
    std::string presetName = "Untitled";

    AudioUnitConnection connection{};
    bool hasConnection = false;
    AURenderCallbackStruct renderCallback{};
    HostCallbackInfo hostCallbacks{};

    std::vector<float> pullBuf[2];
    std::vector<float> outBuf[2];

    std::mutex listenerMutex;
    std::vector<PropListener> propListeners;
    std::vector<RenderNotify> renderNotifies;
    std::atomic<bool> hasRenderNotifies{false};

    AUInstance()
    {
        for (size_t i = 0; i < 11; ++i)
            params[i].store(kParams[i].def, std::memory_order_relaxed);
    }

    AudioStreamBasicDescription makeASBD(UInt32 ch) const
    {
        AudioStreamBasicDescription d{};
        d.mSampleRate = sampleRate;
        d.mFormatID = kAudioFormatLinearPCM;
        d.mFormatFlags = UInt32(kAudioFormatFlagsNativeFloatPacked) | UInt32(kAudioFormatFlagIsNonInterleaved);
        d.mBytesPerPacket = sizeof(float);
        d.mFramesPerPacket = 1;
        d.mBytesPerFrame = sizeof(float);
        d.mChannelsPerFrame = ch;
        d.mBitsPerChannel = 32;
        return d;
    }

    light::Settings makeSettings() const
    {
        auto val = [&](int i) {
            float v = params[i].load(std::memory_order_relaxed);
            return std::isfinite(v) ? std::clamp(v, kParams[i].lo, kParams[i].hi) : kParams[i].def;
        };
        auto tenths = [&](int i) {
            float lo = kParams[i].lo;
            return lo + .1f * std::round((val(i) - lo) * 10.f);
        };
        float ratio = 1.f + .01f * std::round((val(2) - 1.f) * 100.f);
        return {val(0) >= .5f,
                tenths(1),
                ratio == 4.f ? 4.00000048f : ratio,
                20.f - .1f * std::round((20.f - val(3)) * 10.f),
                int(std::round(val(4))),
                int(std::round(val(5))),
                tenths(6) * .01f,
                tenths(7),
                int(std::round(val(8))),
                val(9) >= .5f};
    }

    void notifyProperty(AudioUnitPropertyID prop, AudioUnitScope scope, AudioUnitElement elem)
    {
        std::vector<PropListener> copy;
        {
            std::lock_guard<std::mutex> lock(listenerMutex);
            copy = propListeners;
        }
        for (const auto& l : copy)
            if (l.id == prop && l.proc)
                l.proc(l.userData, componentInstance, prop, scope, elem);
    }

    void allocBuffers()
    {
        for (int c = 0; c < 2; ++c)
        {
            pullBuf[c].assign(maxFrames, 0.f);
            outBuf[c].assign(maxFrames, 0.f);
        }
    }
};

inline AUInstance* fromSelf(void* self)
{
    return reinterpret_cast<AUInstance*>(self);
}

// Forward declarations for AUv2 Cocoa UI factory.
class AUEditor;
} // namespace

@interface LightDeesserAUHostView : NSView
{
@public
    light::Editor* editor;
}
@end

@implementation LightDeesserAUHostView
- (BOOL)isFlipped { return YES; }
- (void)dealloc
{
    if (editor)
    {
        editor->close();
        delete editor;
        editor = nullptr;
    }
    [super dealloc];
}
@end

namespace
{
class AUEditor final : public light::Editor
{
    AudioUnit unit;

    void gesture(int i, bool begin) override
    {
        AudioUnitEvent ev{};
        ev.mEventType = begin ? kAudioUnitEvent_BeginParameterChangeGesture : kAudioUnitEvent_EndParameterChangeGesture;
        ev.mArgument.mParameter = {unit, AudioUnitParameterID(i), kAudioUnitScope_Global, 0};
        AUEventListenerNotify(nullptr, nullptr, &ev);
    }
    void write(int i, float value) override
    {
        AudioUnitSetParameter(unit, AudioUnitParameterID(i), kAudioUnitScope_Global, 0, value, 0);
        AudioUnitEvent ev{};
        ev.mEventType = kAudioUnitEvent_ParameterValueChange;
        ev.mArgument.mParameter = {unit, AudioUnitParameterID(i), kAudioUnitScope_Global, 0};
        AUEventListenerNotify(nullptr, nullptr, &ev);
    }
    void poll() override
    {
        for (int i = 0; i < 11; ++i)
        {
            AudioUnitParameterValue v = 0;
            if (AudioUnitGetParameter(unit, AudioUnitParameterID(i), kAudioUnitScope_Global, 0, &v) == noErr)
                set(i, v);
        }
    }

  public:
    explicit AUEditor(AudioUnit au) : unit(au) {}
    void syncInitial()
    {
        poll();
        idle();
    }
};
} // namespace

@interface LightDeesserAUCocoaViewFactory : NSObject <AUCocoaUIBase>
@end

@implementation LightDeesserAUCocoaViewFactory
- (unsigned)interfaceVersion { return 0; }
- (NSString*)description { return @"Light Deesser"; }
- (NSView*)uiViewForAudioUnit:(AudioUnit)inAudioUnit withSize:(NSSize)inPreferredSize
{
    (void)inPreferredSize;
    LightDeesserAUHostView* container =
        [[[LightDeesserAUHostView alloc] initWithFrame:NSMakeRect(0, 0, light::Editor::width, light::Editor::height)]
            autorelease];
    auto* ed = new AUEditor(inAudioUnit);
    if (!ed->open(reinterpret_cast<uintptr_t>(container)))
    {
        delete ed;
        return nil;
    }
    ed->syncInitial();
    container->editor = ed;
    return container;
}
@end

namespace
{

OSStatus auInitialize(void* self)
{
    auto* au = fromSelf(self);
    if (au->inChannels != au->outChannels || (au->inChannels != 1 && au->inChannels != 2))
        return kAudioUnitErr_FormatNotSupported;
    if (!(au->sampleRate >= 20.0 && au->sampleRate <= 10000000.0))
        return kAudioUnitErr_FormatNotSupported;
    au->allocBuffers();
    au->dsp = {};
    au->dsp.configure(au->makeSettings(), au->sampleRate);
    au->dirty.store(false, std::memory_order_relaxed);
    au->params[10].store(0.f, std::memory_order_relaxed);
    au->initialized = true;
    return noErr;
}

OSStatus auUninitialize(void* self)
{
    auto* au = fromSelf(self);
    au->initialized = false;
    return noErr;
}

OSStatus auReset(void* self, AudioUnitScope, AudioUnitElement)
{
    auto* au = fromSelf(self);
    au->dsp = {};
    au->dirty.store(true, std::memory_order_release);
    au->params[10].store(0.f, std::memory_order_relaxed);
    return noErr;
}

OSStatus auGetParameter(void* self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement elem,
                        AudioUnitParameterValue* outValue)
{
    if (!outValue)
        return kAudio_ParamError;
    if (scope != kAudioUnitScope_Global || elem != 0)
        return kAudioUnitErr_InvalidScope;
    if (id >= 11)
        return kAudioUnitErr_InvalidParameter;
    *outValue = fromSelf(self)->params[id].load(std::memory_order_relaxed);
    return noErr;
}

OSStatus auSetParameter(void* self, AudioUnitParameterID id, AudioUnitScope scope, AudioUnitElement elem,
                        AudioUnitParameterValue value, UInt32)
{
    if (scope != kAudioUnitScope_Global || elem != 0)
        return kAudioUnitErr_InvalidScope;
    if (id >= 10)
        return kAudioUnitErr_InvalidParameter;
    auto* au = fromSelf(self);
    float clamped = std::isfinite(value) ? std::clamp(float(value), kParams[id].lo, kParams[id].hi) : kParams[id].def;
    au->params[id].store(clamped, std::memory_order_relaxed);
    au->dirty.store(true, std::memory_order_release);
    if (id == 9)
        au->notifyProperty(kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0);
    return noErr;
}

OSStatus auScheduleParameters(void* self, const AudioUnitParameterEvent* events, UInt32 numEvents)
{
    if (!events && numEvents > 0)
        return kAudio_ParamError;
    for (UInt32 i = 0; i < numEvents; ++i)
    {
        const auto& e = events[i];
        float v = (e.eventType == kParameterEvent_Immediate) ? e.eventValues.immediate.value
                                                             : e.eventValues.ramp.endValue;
        OSStatus err = auSetParameter(self, e.parameter, e.scope, e.element, v, 0);
        if (err != noErr)
            return err;
    }
    return noErr;
}

OSStatus auGetPropertyInfo(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement elem,
                           UInt32* outSize, Boolean* outWritable)
{
    (void)self;
    auto set = [&](UInt32 sz, Boolean wr) -> OSStatus {
        if (outSize)
            *outSize = sz;
        if (outWritable)
            *outWritable = wr;
        return noErr;
    };
    switch (id)
    {
    case kAudioUnitProperty_ClassInfo:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(CFPropertyListRef), true)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_PresentPreset:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(AUPreset), true)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_MakeConnection:
        return (scope == kAudioUnitScope_Input && elem == 0) ? set(sizeof(AudioUnitConnection), true)
                                                             : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_SetRenderCallback:
        return (scope == kAudioUnitScope_Input && elem == 0) ? set(sizeof(AURenderCallbackStruct), true)
                                                             : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_SampleRate:
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global)
            return set(sizeof(Float64), true);
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_StreamFormat:
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output)
            return set(sizeof(AudioStreamBasicDescription), true);
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ElementCount:
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global)
            return set(sizeof(UInt32), false);
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_MaximumFramesPerSlice:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(UInt32), true) : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_SupportedNumChannels:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(AUChannelInfo) * 2, false)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_Latency:
    case kAudioUnitProperty_TailTime:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(Float64), false)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_BypassEffect:
    case kAudioUnitProperty_InPlaceProcessing:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(UInt32), true) : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_HostCallbacks:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(HostCallbackInfo), true)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_LastRenderError:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(OSStatus), false)
                                                              : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ParameterList:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(AudioUnitParameterID) * 11, false)
                                                              : (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output)
                                                                    ? set(0, false)
                                                                    : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ParameterInfo:
        if (scope != kAudioUnitScope_Global)
            return kAudioUnitErr_InvalidScope;
        return elem < 11 ? set(sizeof(AudioUnitParameterInfo), false) : kAudioUnitErr_InvalidParameter;
    case kAudioUnitProperty_ParameterValueStrings:
        if (scope != kAudioUnitScope_Global)
            return kAudioUnitErr_InvalidScope;
        if (elem < 11 && kParams[elem].choices[0])
            return set(sizeof(CFArrayRef), false);
        return kAudioUnitErr_InvalidProperty;
    case kAudioUnitProperty_CocoaUI:
        return (scope == kAudioUnitScope_Global && elem == 0) ? set(sizeof(AudioUnitCocoaViewInfo), false)
                                                              : kAudioUnitErr_InvalidScope;
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus auGetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement elem, void* outData,
                       UInt32* ioSize)
{
    if (!outData || !ioSize)
        return kAudio_ParamError;
    auto* au = fromSelf(self);
    auto writeVal = [&](const auto& v) -> OSStatus {
        if (*ioSize < sizeof(v))
            return kAudioUnitErr_InvalidPropertyValue;
        std::memcpy(outData, &v, sizeof(v));
        *ioSize = sizeof(v);
        return noErr;
    };

    switch (id)
    {
    case kAudioUnitProperty_ClassInfo:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        CFMutableDictionaryRef dict =
            CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                      &kCFTypeDictionaryValueCallBacks);
        auto putS32 = [&](CFStringRef key, SInt32 val) {
            CFNumberRef n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &val);
            CFDictionarySetValue(dict, key, n);
            CFRelease(n);
        };
        putS32(CFSTR(kAUPresetTypeKey), SInt32(kAUType));
        putS32(CFSTR(kAUPresetSubtypeKey), SInt32(kAUSubType));
        putS32(CFSTR(kAUPresetManufacturerKey), SInt32(kAUManufacturer));
        putS32(CFSTR(kAUPresetVersionKey), kAUVersion);
        CFStringRef nm = CFStringCreateWithCString(kCFAllocatorDefault, au->presetName.c_str(), kCFStringEncodingUTF8);
        CFDictionarySetValue(dict, CFSTR(kAUPresetNameKey), nm);
        CFRelease(nm);
        float vals[10];
        for (int i = 0; i < 10; ++i)
            vals[i] = au->params[i].load(std::memory_order_relaxed);
        CFDataRef data = CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(vals), sizeof(vals));
        CFDictionarySetValue(dict, CFSTR(kAUPresetDataKey), data);
        CFRelease(data);
        CFPropertyListRef plist = dict;
        return writeVal(plist);
    }
    case kAudioUnitProperty_PresentPreset:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        AUPreset p{};
        p.presetNumber = au->presetNumber;
        p.presetName = CFStringCreateWithCString(kCFAllocatorDefault, au->presetName.c_str(), kCFStringEncodingUTF8);
        return writeVal(p);
    }
    case kAudioUnitProperty_SampleRate:
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global)
            return writeVal(Float64(au->sampleRate));
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_StreamFormat:
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope == kAudioUnitScope_Input)
            return writeVal(au->makeASBD(au->inChannels));
        if (scope == kAudioUnitScope_Output)
            return writeVal(au->makeASBD(au->outChannels));
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_ElementCount:
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global)
            return writeVal(UInt32(1));
        return kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_MaximumFramesPerSlice:
        return (scope == kAudioUnitScope_Global && elem == 0) ? writeVal(au->maxFrames) : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_SupportedNumChannels:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        AUChannelInfo info[2] = {{1, 1}, {2, 2}};
        if (*ioSize < sizeof(info))
            return kAudioUnitErr_InvalidPropertyValue;
        std::memcpy(outData, info, sizeof(info));
        *ioSize = sizeof(info);
        return noErr;
    }
    case kAudioUnitProperty_Latency:
        return (scope == kAudioUnitScope_Global && elem == 0)
                   ? writeVal(Float64(light::DSP::totalLatency(au->sampleRate)) / au->sampleRate)
                   : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_TailTime:
        return (scope == kAudioUnitScope_Global && elem == 0) ? writeVal(Float64(0.1)) : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_BypassEffect:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        UInt32 bp = au->params[9].load(std::memory_order_relaxed) >= .5f ? 1u : 0u;
        return writeVal(bp);
    }
    case kAudioUnitProperty_InPlaceProcessing:
        return (scope == kAudioUnitScope_Global && elem == 0) ? writeVal(au->inPlace) : kAudioUnitErr_InvalidScope;
    case kAudioUnitProperty_LastRenderError:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        OSStatus e = au->lastRenderError;
        au->lastRenderError = noErr;
        return writeVal(e);
    }
    case kAudioUnitProperty_ParameterList:
    {
        if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Output)
        {
            *ioSize = 0;
            return noErr;
        }
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        AudioUnitParameterID ids[11] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        if (*ioSize < sizeof(ids))
            return kAudioUnitErr_InvalidPropertyValue;
        std::memcpy(outData, ids, sizeof(ids));
        *ioSize = sizeof(ids);
        return noErr;
    }
    case kAudioUnitProperty_ParameterInfo:
    {
        if (scope != kAudioUnitScope_Global)
            return kAudioUnitErr_InvalidScope;
        if (elem >= 11)
            return kAudioUnitErr_InvalidParameter;
        const auto& p = kParams[elem];
        AudioUnitParameterInfo info{};
        std::strncpy(info.name, p.name, sizeof(info.name) - 1);
        info.cfNameString = CFStringCreateWithCString(kCFAllocatorDefault, p.name, kCFStringEncodingUTF8);
        info.unit = p.unit;
        info.minValue = p.lo;
        info.maxValue = p.hi;
        info.defaultValue = p.def;
        info.flags = kAudioUnitParameterFlag_IsReadable | kAudioUnitParameterFlag_HasCFNameString |
                     kAudioUnitParameterFlag_CFNameRelease;
        if (!p.readOnly)
            info.flags |= kAudioUnitParameterFlag_IsWritable;
        else
            info.flags |= kAudioUnitParameterFlag_MeterReadOnly;
        return writeVal(info);
    }
    case kAudioUnitProperty_ParameterValueStrings:
    {
        if (scope != kAudioUnitScope_Global)
            return kAudioUnitErr_InvalidScope;
        if (elem >= 11 || !kParams[elem].choices[0])
            return kAudioUnitErr_InvalidProperty;
        CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
        for (const char* s : kParams[elem].choices)
        {
            if (!s)
                break;
            CFStringRef cs = CFStringCreateWithCString(kCFAllocatorDefault, s, kCFStringEncodingUTF8);
            CFArrayAppendValue(arr, cs);
            CFRelease(cs);
        }
        CFArrayRef out = arr;
        return writeVal(out);
    }
    case kAudioUnitProperty_CocoaUI:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        NSBundle* bundle = [NSBundle bundleForClass:[LightDeesserAUCocoaViewFactory class]];
        NSURL* url = [bundle bundleURL];
        if (!url)
            return kAudioUnitErr_InvalidProperty;
        AudioUnitCocoaViewInfo info{};
        info.mCocoaAUViewBundleLocation = (CFURLRef)[url retain];
        info.mCocoaAUViewClass[0] = (CFStringRef)[@"LightDeesserAUCocoaViewFactory" retain];
        return writeVal(info);
    }
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus auSetProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement elem,
                       const void* inData, UInt32 inSize)
{
    auto* au = fromSelf(self);
    switch (id)
    {
    case kAudioUnitProperty_ClassInfo:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(CFPropertyListRef))
            return kAudio_ParamError;
        CFPropertyListRef plist = *static_cast<const CFPropertyListRef*>(inData);
        if (!plist || CFGetTypeID(plist) != CFDictionaryGetTypeID())
            return kAudioUnitErr_InvalidPropertyValue;
        CFDictionaryRef dict = static_cast<CFDictionaryRef>(plist);
        CFStringRef nm = static_cast<CFStringRef>(CFDictionaryGetValue(dict, CFSTR(kAUPresetNameKey)));
        if (nm && CFGetTypeID(nm) == CFStringGetTypeID())
        {
            char buf[256]{};
            if (CFStringGetCString(nm, buf, sizeof(buf), kCFStringEncodingUTF8))
                au->presetName = buf;
        }
        CFDataRef data = static_cast<CFDataRef>(CFDictionaryGetValue(dict, CFSTR(kAUPresetDataKey)));
        if (data && CFGetTypeID(data) == CFDataGetTypeID() && CFDataGetLength(data) == sizeof(float) * 10)
        {
            float vals[10];
            std::memcpy(vals, CFDataGetBytePtr(data), sizeof(vals));
            for (int i = 0; i < 10; ++i)
            {
                float v = std::isfinite(vals[i]) ? std::clamp(vals[i], kParams[i].lo, kParams[i].hi) : kParams[i].def;
                au->params[i].store(v, std::memory_order_relaxed);
            }
            au->dirty.store(true, std::memory_order_release);
            au->notifyProperty(kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0);
        }
        return noErr;
    }
    case kAudioUnitProperty_PresentPreset:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(AUPreset))
            return kAudio_ParamError;
        const auto& p = *static_cast<const AUPreset*>(inData);
        au->presetNumber = p.presetNumber;
        if (p.presetName)
        {
            char buf[256]{};
            if (CFStringGetCString(p.presetName, buf, sizeof(buf), kCFStringEncodingUTF8))
                au->presetName = buf;
        }
        au->notifyProperty(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);
        return noErr;
    }
    case kAudioUnitProperty_MakeConnection:
    {
        if (scope != kAudioUnitScope_Input || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(AudioUnitConnection))
            return kAudio_ParamError;
        au->connection = *static_cast<const AudioUnitConnection*>(inData);
        au->hasConnection = au->connection.sourceAudioUnit != nullptr;
        if (au->hasConnection)
            au->renderCallback = {};
        return noErr;
    }
    case kAudioUnitProperty_SetRenderCallback:
    {
        if (scope != kAudioUnitScope_Input || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(AURenderCallbackStruct))
            return kAudio_ParamError;
        au->renderCallback = *static_cast<const AURenderCallbackStruct*>(inData);
        if (au->renderCallback.inputProc)
            au->hasConnection = false;
        return noErr;
    }
    case kAudioUnitProperty_SampleRate:
    {
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope != kAudioUnitScope_Input && scope != kAudioUnitScope_Output && scope != kAudioUnitScope_Global)
            return kAudioUnitErr_InvalidScope;
        if (au->initialized)
            return kAudioUnitErr_Initialized;
        if (!inData || inSize < sizeof(Float64))
            return kAudio_ParamError;
        double sr = *static_cast<const Float64*>(inData);
        if (!(sr >= 20.0 && sr <= 10000000.0))
            return kAudioUnitErr_InvalidPropertyValue;
        au->sampleRate = sr;
        au->notifyProperty(kAudioUnitProperty_SampleRate, scope, 0);
        au->notifyProperty(kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0);
        return noErr;
    }
    case kAudioUnitProperty_StreamFormat:
    {
        if (elem != 0)
            return kAudioUnitErr_InvalidElement;
        if (scope != kAudioUnitScope_Input && scope != kAudioUnitScope_Output)
            return kAudioUnitErr_InvalidScope;
        if (au->initialized)
            return kAudioUnitErr_Initialized;
        if (!inData || inSize < sizeof(AudioStreamBasicDescription))
            return kAudio_ParamError;
        const auto& d = *static_cast<const AudioStreamBasicDescription*>(inData);
        bool isFloat = (d.mFormatID == kAudioFormatLinearPCM) && (d.mFormatFlags & kAudioFormatFlagIsFloat) &&
                       (d.mFormatFlags & kAudioFormatFlagIsNonInterleaved) && (d.mBitsPerChannel == 32);
        if (!isFloat || (d.mChannelsPerFrame != 1 && d.mChannelsPerFrame != 2) ||
            !(d.mSampleRate >= 20.0 && d.mSampleRate <= 10000000.0))
            return kAudioUnitErr_FormatNotSupported;
        au->sampleRate = d.mSampleRate;
        if (scope == kAudioUnitScope_Input)
            au->inChannels = d.mChannelsPerFrame;
        else
            au->outChannels = d.mChannelsPerFrame;
        au->notifyProperty(kAudioUnitProperty_StreamFormat, scope, 0);
        au->notifyProperty(kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0);
        return noErr;
    }
    case kAudioUnitProperty_MaximumFramesPerSlice:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (au->initialized)
            return kAudioUnitErr_Initialized;
        if (!inData || inSize < sizeof(UInt32))
            return kAudio_ParamError;
        UInt32 m = *static_cast<const UInt32*>(inData);
        if (m == 0)
            return kAudioUnitErr_InvalidPropertyValue;
        au->maxFrames = m;
        au->notifyProperty(kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0);
        return noErr;
    }
    case kAudioUnitProperty_BypassEffect:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(UInt32))
            return kAudio_ParamError;
        UInt32 bp = *static_cast<const UInt32*>(inData);
        au->params[9].store(bp ? 1.f : 0.f, std::memory_order_relaxed);
        au->dirty.store(true, std::memory_order_release);
        au->notifyProperty(kAudioUnitProperty_BypassEffect, kAudioUnitScope_Global, 0);
        return noErr;
    }
    case kAudioUnitProperty_InPlaceProcessing:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(UInt32))
            return kAudio_ParamError;
        au->inPlace = *static_cast<const UInt32*>(inData) ? 1u : 0u;
        return noErr;
    }
    case kAudioUnitProperty_HostCallbacks:
    {
        if (scope != kAudioUnitScope_Global || elem != 0)
            return kAudioUnitErr_InvalidScope;
        if (!inData || inSize < sizeof(HostCallbackInfo))
            return kAudio_ParamError;
        au->hostCallbacks = *static_cast<const HostCallbackInfo*>(inData);
        return noErr;
    }
    default:
        return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus auAddPropertyListener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc proc, void* userData)
{
    if (!proc)
        return kAudio_ParamError;
    auto* au = fromSelf(self);
    std::lock_guard<std::mutex> lock(au->listenerMutex);
    au->propListeners.push_back({id, proc, userData});
    return noErr;
}

OSStatus auRemovePropertyListener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc proc)
{
    auto* au = fromSelf(self);
    std::lock_guard<std::mutex> lock(au->listenerMutex);
    auto& v = au->propListeners;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const PropListener& l) { return l.id == id && l.proc == proc; }),
            v.end());
    return noErr;
}

OSStatus auRemovePropertyListenerWithUserData(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc proc,
                                              void* userData)
{
    auto* au = fromSelf(self);
    std::lock_guard<std::mutex> lock(au->listenerMutex);
    auto& v = au->propListeners;
    v.erase(std::remove_if(v.begin(), v.end(),
                           [&](const PropListener& l) {
                               return l.id == id && l.proc == proc && l.userData == userData;
                           }),
            v.end());
    return noErr;
}

OSStatus auAddRenderNotify(void* self, AURenderCallback proc, void* userData)
{
    if (!proc)
        return kAudio_ParamError;
    auto* au = fromSelf(self);
    std::lock_guard<std::mutex> lock(au->listenerMutex);
    au->renderNotifies.push_back({proc, userData});
    au->hasRenderNotifies.store(true, std::memory_order_release);
    return noErr;
}

OSStatus auRemoveRenderNotify(void* self, AURenderCallback proc, void* userData)
{
    auto* au = fromSelf(self);
    std::lock_guard<std::mutex> lock(au->listenerMutex);
    auto& v = au->renderNotifies;
    v.erase(std::remove_if(v.begin(), v.end(),
                           [&](const RenderNotify& n) { return n.proc == proc && n.userData == userData; }),
            v.end());
    au->hasRenderNotifies.store(!v.empty(), std::memory_order_release);
    return noErr;
}

OSStatus auRender(void* self, AudioUnitRenderActionFlags* ioActionFlags, const AudioTimeStamp* inTimeStamp,
                  UInt32 inOutputBusNumber, UInt32 inNumberFrames, AudioBufferList* ioData)
{
    auto* au = fromSelf(self);
    if (!au->initialized)
        return au->lastRenderError = kAudioUnitErr_Uninitialized;
    if (inOutputBusNumber != 0)
        return au->lastRenderError = kAudioUnitErr_InvalidElement;
    if (!ioData || !inTimeStamp || !ioActionFlags)
        return au->lastRenderError = kAudio_ParamError;
    if (inNumberFrames > au->maxFrames)
        return au->lastRenderError = kAudioUnitErr_TooManyFramesToProcess;
    const UInt32 channels = au->outChannels;
    if (ioData->mNumberBuffers != channels)
        return au->lastRenderError = kAudio_ParamError;

    // Lock-free check on the audio thread when no render-notify callbacks are registered.
    bool hasNotify = au->hasRenderNotifies.load(std::memory_order_acquire);
    if (hasNotify)
    {
        AudioUnitRenderActionFlags preFlags = *ioActionFlags | kAudioUnitRenderAction_PreRender;
        std::lock_guard<std::mutex> lock(au->listenerMutex);
        for (const auto& n : au->renderNotifies)
            n.proc(n.userData, &preFlags, inTimeStamp, inOutputBusNumber, inNumberFrames, ioData);
    }

    // Prepare output buffers (handle null mData by supplying our pre-allocated buffers).
    float* outPtrs[2]{};
    const UInt32 byteSize = inNumberFrames * sizeof(float);
    for (UInt32 c = 0; c < channels; ++c)
    {
        if (!ioData->mBuffers[c].mData)
            ioData->mBuffers[c].mData = au->outBuf[c].data();
        ioData->mBuffers[c].mDataByteSize = byteSize;
        ioData->mBuffers[c].mNumberChannels = 1;
        outPtrs[c] = static_cast<float*>(ioData->mBuffers[c].mData);
    }

    // Pull input audio (in-place into ioData when inPlace is enabled, else into pullBuf).
    alignas(16) uint8_t ablStorage[sizeof(AudioBufferList) + sizeof(AudioBuffer)];
    auto* inList = reinterpret_cast<AudioBufferList*>(ablStorage);
    inList->mNumberBuffers = channels;
    for (UInt32 c = 0; c < channels; ++c)
    {
        inList->mBuffers[c].mNumberChannels = 1;
        inList->mBuffers[c].mDataByteSize = byteSize;
        inList->mBuffers[c].mData = au->inPlace ? outPtrs[c] : au->pullBuf[c].data();
    }

    AudioUnitRenderActionFlags pullFlags = 0;
    OSStatus err = noErr;
    if (au->renderCallback.inputProc)
    {
        err = au->renderCallback.inputProc(au->renderCallback.inputProcRefCon, &pullFlags, inTimeStamp, 0,
                                           inNumberFrames, inList);
    }
    else if (au->hasConnection)
    {
        err = AudioUnitRender(au->connection.sourceAudioUnit, &pullFlags, inTimeStamp,
                              au->connection.sourceOutputNumber, inNumberFrames, inList);
    }
    else
    {
        return au->lastRenderError = kAudioUnitErr_NoConnection;
    }
    if (err != noErr)
        return au->lastRenderError = err;

    float* inPtrs[2]{};
    for (UInt32 c = 0; c < channels; ++c)
    {
        inPtrs[c] = static_cast<float*>(inList->mBuffers[c].mData);
        if (!inPtrs[c])
            return au->lastRenderError = kAudio_ParamError;
    }

    if (inNumberFrames > 0)
    {
        light::ScopedFlushSubnormals flush;
        if (au->dirty.load(std::memory_order_acquire) && au->dirty.exchange(false, std::memory_order_acq_rel))
            au->dsp.configure(au->makeSettings(), au->sampleRate);

        if (au->hostCallbacks.transportStateProc)
        {
            Boolean isPlaying = false;
            if (au->hostCallbacks.transportStateProc(au->hostCallbacks.hostUserData, &isPlaying, nullptr, nullptr,
                                                     nullptr, nullptr, nullptr) == noErr)
                au->dsp.transport(isPlaying != 0);
        }

        au->dsp.process(inPtrs, outPtrs, int(channels), int(inNumberFrames));
        au->params[10].store(au->dsp.meter, std::memory_order_relaxed);
    }

    // Never falsely claim output is silent.
    *ioActionFlags &= ~kAudioUnitRenderAction_OutputIsSilence;

    if (hasNotify)
    {
        AudioUnitRenderActionFlags postFlags = *ioActionFlags | kAudioUnitRenderAction_PostRender;
        std::lock_guard<std::mutex> lock(au->listenerMutex);
        for (const auto& n : au->renderNotifies)
            n.proc(n.userData, &postFlags, inTimeStamp, inOutputBusNumber, inNumberFrames, ioData);
    }
    return noErr;
}

OSStatus auOpen(void* self, AudioComponentInstance ci)
{
    fromSelf(self)->componentInstance = ci;
    return noErr;
}

OSStatus auClose(void* self)
{
    delete fromSelf(self);
    return noErr;
}

AudioComponentMethod auLookup(SInt16 selector)
{
    switch (selector)
    {
    case kAudioUnitInitializeSelect:
        return reinterpret_cast<AudioComponentMethod>(auInitialize);
    case kAudioUnitUninitializeSelect:
        return reinterpret_cast<AudioComponentMethod>(auUninitialize);
    case kAudioUnitGetPropertyInfoSelect:
        return reinterpret_cast<AudioComponentMethod>(auGetPropertyInfo);
    case kAudioUnitGetPropertySelect:
        return reinterpret_cast<AudioComponentMethod>(auGetProperty);
    case kAudioUnitSetPropertySelect:
        return reinterpret_cast<AudioComponentMethod>(auSetProperty);
    case kAudioUnitAddPropertyListenerSelect:
        return reinterpret_cast<AudioComponentMethod>(auAddPropertyListener);
    case kAudioUnitRemovePropertyListenerSelect:
        return reinterpret_cast<AudioComponentMethod>(auRemovePropertyListener);
    case kAudioUnitRemovePropertyListenerWithUserDataSelect:
        return reinterpret_cast<AudioComponentMethod>(auRemovePropertyListenerWithUserData);
    case kAudioUnitAddRenderNotifySelect:
        return reinterpret_cast<AudioComponentMethod>(auAddRenderNotify);
    case kAudioUnitRemoveRenderNotifySelect:
        return reinterpret_cast<AudioComponentMethod>(auRemoveRenderNotify);
    case kAudioUnitGetParameterSelect:
        return reinterpret_cast<AudioComponentMethod>(auGetParameter);
    case kAudioUnitSetParameterSelect:
        return reinterpret_cast<AudioComponentMethod>(auSetParameter);
    case kAudioUnitScheduleParametersSelect:
        return reinterpret_cast<AudioComponentMethod>(auScheduleParameters);
    case kAudioUnitRenderSelect:
        return reinterpret_cast<AudioComponentMethod>(auRender);
    case kAudioUnitResetSelect:
        return reinterpret_cast<AudioComponentMethod>(auReset);
    default:
        return nullptr;
    }
}

} // namespace

extern "C" __attribute__((visibility("default"))) void* LightDeesserAUFactory(const AudioComponentDescription*)
{
    auto* au = new AUInstance;
    au->iface.Open = auOpen;
    au->iface.Close = auClose;
    au->iface.Lookup = auLookup;
    au->iface.reserved = nullptr;
    return &au->iface;
}
