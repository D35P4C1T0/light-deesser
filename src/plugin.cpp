#include "parameters.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/base/ibstream.h"
#include <atomic>
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include <xmmintrin.h>
#include "vst_editor.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
namespace
{
const FUID processorID(0xB7760A02, 0xF32C40EE, 0xB4076B63, 0x54FA9857);
const FUID controllerID(0x0F9770D8, 0x64044489, 0x8357A732, 0x31331841);
using namespace light;
bool readState(IBStream* stream, Values& v)
{
    int32 bytes = 0;
    return stream && stream->read(v.data(), sizeof(v), &bytes) == kResultOk && bytes == sizeof(v) &&
           std::all_of(v.begin(), v.end(), [](double x) { return x >= 0 && x <= 1; });
}
class Processor final : public AudioEffect
{
    light::DSP dsp;
    // Hosts may save or restore the component from the UI thread during playback.
    std::array<std::atomic<double>, defaults.size()> values;
    std::atomic<bool> changed{true};
    Values snapshot() const
    {
        Values v;
        for (size_t i = 0; i < v.size(); ++i)
            v[i] = values[i].load(std::memory_order_relaxed);
        return v;
    }
    void restore(const Values& v)
    {
        for (size_t i = 0; i < v.size(); ++i)
            values[i].store(v[i], std::memory_order_relaxed);
        changed.store(true, std::memory_order_release);
    }

  public:
    Processor()
    {
        setControllerClass(controllerID);
        processContextRequirements.needTransportState();
        restore(defaults);
    }
    static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new Processor); }
    tresult PLUGIN_API initialize(FUnknown* context) override
    {
        auto r = AudioEffect::initialize(context);
        if (r != kResultOk)
            return r;
        addAudioInput(STR16("Input"), SpeakerArr::kStereo);
        addAudioOutput(STR16("Output"), SpeakerArr::kStereo);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 ni, SpeakerArrangement* out,
                                          int32 no) override
    {
        if (ni != 1 || no != 1 || *in != *out || (*in != SpeakerArr::kMono && *in != SpeakerArr::kStereo))
            return kResultFalse;
        return AudioEffect::setBusArrangements(in, ni, out, no);
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override
    {
        if (!(setup.sampleRate >= 20 && setup.sampleRate <= 10000000))
            return kInvalidArgument;
        return AudioEffect::setupProcessing(setup);
    }
    uint32 PLUGIN_API getLatencySamples() override { return 70; }
    tresult PLUGIN_API setActive(TBool active) override
    {
        if (active)
        {
            dsp = {};
            changed = true;
        }
        return AudioEffect::setActive(active);
    }
    tresult PLUGIN_API getState(IBStream* stream) override
    {
        int32 bytes = 0;
        auto v = snapshot();
        return stream && stream->write(v.data(), sizeof(v), &bytes) == kResultOk && bytes == sizeof(v)
                   ? kResultOk
                   : kResultFalse;
    }
    tresult PLUGIN_API setState(IBStream* stream) override
    {
        Values v;
        if (!readState(stream, v))
            return kResultFalse;
        restore(v);
        return kResultOk;
    }
    tresult PLUGIN_API process(ProcessData& data) override
    {
        if (auto changes = data.inputParameterChanges)
        {
            for (int i = 0; i < changes->getParameterCount(); ++i)
            {
                auto q = changes->getParameterData(i);
                int32 offset;
                double v;
                if (!q || q->getPointCount() < 1 ||
                    q->getPoint(q->getPointCount() - 1, offset, v) != kResultOk || !std::isfinite(v))
                    continue;
                auto p = std::find(std::begin(ids), std::end(ids), q->getParameterId());
                if (p != std::end(ids))
                {
                    values[p - ids] = std::clamp(v, 0., 1.);
                    changed = true;
                }
            }
        }
        if (data.numSamples <= 0 || !data.numInputs || !data.numOutputs)
            return kResultOk;
        auto& in = data.inputs[0];
        auto& out = data.outputs[0];
        if (data.symbolicSampleSize != kSample32 || in.numChannels < 1 || in.numChannels > 2 ||
            in.numChannels != out.numChannels)
            return kResultFalse;
        auto csr = _mm_getcsr();
        _mm_setcsr(csr | 0x8040); // Flush subnormals only during audio processing.
        if (changed.load(std::memory_order_acquire) && changed.exchange(false))
            dsp.configure(settings(snapshot()), processSetup.sampleRate);
        if (data.processContext)
            dsp.transport(data.processContext->state & ProcessContext::kPlaying);
        dsp.process(in.channelBuffers32, out.channelBuffers32, in.numChannels, data.numSamples);
        _mm_setcsr(csr);
        if (data.outputParameterChanges)
        {
            int32 index = 0;
            if (auto queue = data.outputParameterChanges->addParameterData(reductionId, index))
                queue->addPoint(data.numSamples - 1, std::min(1., dsp.meter / 100.), index);
        }
        out.silenceFlags = 0;
        return kResultOk;
    }
};

class Intensity final : public RangeParameter
{
  public:
    Intensity() : RangeParameter(STR16("Intensity"), ids[2], STR16(":1"), 1, 10, 4)
    {
        info.defaultNormalizedValue = defaults[2];
        setNormalized(defaults[2]);
        setPrecision(1);
    }
    double toPlain(double x) const override { return ratio(x); }
    double toNormalized(double x) const override
    {
        return std::pow(std::clamp((x - 1) / 9, 0., 1.), 1. / 1.5849625);
    }
};

class Choice final : public StringListParameter
{
  public:
    using StringListParameter::StringListParameter;
    double toPlain(double x) const override
    {
        if (info.stepCount == 1)
            return x >= .5;
        return std::nearbyint(float(x) * info.stepCount);
    }
};
class Sharpness final : public RangeParameter
{
  public:
    Sharpness() : RangeParameter(u"Sharpness", ids[3], nullptr, 0, 20, 10) { setPrecision(1); }
    double toPlain(double x) const override { return 20 * (1 - x); }
    double toNormalized(double x) const override { return 1 - x / 20; }
};
class Controller final : public EditController
{
  public:
    static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller); }
    IPlugView* PLUGIN_API createView(FIDString name) override
    {
        return name && !std::strcmp(name, ViewType::kEditor) ? new View(this) : nullptr;
    }
    tresult PLUGIN_API initialize(FUnknown* context) override
    {
        auto r = EditController::initialize(context);
        if (r != kResultOk)
            return r;
        auto list = [&](int i, const TChar* name, std::initializer_list<const TChar*> labels,
                        int flags = ParameterInfo::kCanAutomate) {
            auto p = new Choice(name, ids[i], nullptr, flags);
            for (auto label : labels)
                p->appendString(label);
            p->getInfo().defaultNormalizedValue = defaults[i];
            p->setNormalized(defaults[i]);
            parameters.addParameter(p);
        };
        auto numeric = [&](int i, const TChar* name, const TChar* units, double lo, double hi) {
            auto p = new RangeParameter(name, ids[i], units, lo, hi, lo + (hi - lo) * defaults[i]);
            p->setPrecision(1);
            parameters.addParameter(p);
        };
        list(0, u"On", {u"Off", u"On"});
        numeric(1, u"Processing", u"dB", -60, 0);
        parameters.addParameter(new Intensity);
        parameters.addParameter(new Sharpness);
        list(4, u"Frequency Range", {u"Low-Hi", u"Mid-Hi", u"High", u"Hi-End"});
        list(5, u"Quality", {u"standard", u"good", u"great", u"ultra"}, 0);
        numeric(6, u"Mix", u"%", 0, 100);
        numeric(7, u"Make Up", u"dB", -10, 20);
        list(8, u"Output Mode", {u"normal", u"diff", u"filter"}, 0);
        list(9, u"Bypass", {u"Off", u"On"}, ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass);
        auto meter = new RangeParameter(u"S Gain Reduction", reductionId, u"dB", 0, 100, 0, 0,
                                        ParameterInfo::kIsReadOnly);
        meter->setPrecision(1);
        parameters.addParameter(meter);
        return kResultOk;
    }
    tresult PLUGIN_API setComponentState(IBStream* stream) override
    {
        Values v;
        if (!readState(stream, v))
            return kResultFalse;
        for (size_t i = 0; i < v.size(); ++i)
            setParamNormalized(ids[i], v[i]);
        return kResultOk;
    }
};
} // namespace
BEGIN_FACTORY_DEF("Light Deesser", "", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(processorID), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "Light Deesser", Vst::kDistributable, "Fx|Dynamics", "1.0.0", kVstVersionString, Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(controllerID), PClassInfo::kManyInstances, kVstComponentControllerClass,
           "Light Deesser Controller", 0, "", "1.0.0", kVstVersionString, Controller::create)
END_FACTORY
