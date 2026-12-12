#pragma once
#include "editor.h"
#include "parameters.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include <cstring>

namespace light
{
constexpr Steinberg::Vst::ParamID reductionId = 0x47524442;

class View final : public Steinberg::Vst::EditorView, public Steinberg::Linux::ITimerHandler, private Editor
{
    Steinberg::IPtr<Steinberg::Linux::IRunLoop> loop;

    void gesture(int i, bool begin) override
    {
        if (begin)
            controller->beginEdit(ids[i]);
        else
            controller->endEdit(ids[i]);
    }
    void write(int i, float value) override
    {
        auto normalized = controller->plainParamToNormalized(ids[i], value);
        controller->setParamNormalized(ids[i], normalized);
        controller->performEdit(ids[i], normalized);
    }

  public:
    explicit View(Steinberg::Vst::EditController* owner) : EditorView(owner) { rect = {0, 0, width, height}; }
    ~View() override { close(); }
    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override
    {
        return type && !std::strcmp(type, Steinberg::kPlatformTypeX11EmbedWindowID) ? Steinberg::kResultTrue
                                                                                    : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override
    {
        if (isPlatformTypeSupported(type) != Steinberg::kResultTrue || isAttached())
            return Steinberg::kResultFalse;
        Steinberg::FUnknownPtr<Steinberg::Linux::IRunLoop> hostLoop(plugFrame);
        if (!hostLoop || !open(reinterpret_cast<uintptr_t>(parent)))
            return Steinberg::kResultFalse;
        if (hostLoop->registerTimer(this, 33) != Steinberg::kResultOk)
        {
            close();
            return Steinberg::kResultFalse;
        }
        loop = hostLoop;
        onTimer();
        return EditorView::attached(parent, type);
    }
    Steinberg::tresult PLUGIN_API removed() override
    {
        if (loop)
            loop->unregisterTimer(this);
        loop = nullptr;
        close();
        return EditorView::removed();
    }
    void PLUGIN_API onTimer() override
    {
        for (size_t i = 0; i < std::size(ids); ++i)
            set(i, controller->normalizedParamToPlain(ids[i], controller->getParamNormalized(ids[i])));
        set(10, controller->getParamNormalized(reductionId) * 100);
        idle();
    }
    DEFINE_INTERFACES
    DEF_INTERFACE(Steinberg::Linux::ITimerHandler)
    END_DEFINE_INTERFACES(EditorView)
    REFCOUNT_METHODS(EditorView)
};
} // namespace light
