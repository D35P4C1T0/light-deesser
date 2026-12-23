#pragma once
#include "editor.h"
#include "parameters.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include <cstring>

namespace light
{
constexpr Steinberg::Vst::ParamID reductionId = 0x47524442;

class View final : public Steinberg::Vst::EditorView,
#if !defined(__APPLE__)
                   public Steinberg::Linux::ITimerHandler,
#endif
                   private Editor
{
#if !defined(__APPLE__)
    Steinberg::IPtr<Steinberg::Linux::IRunLoop> loop;
#endif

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
    void poll() override
    {
        for (size_t i = 0; i < std::size(ids); ++i)
            set(i, controller->normalizedParamToPlain(ids[i], controller->getParamNormalized(ids[i])));
        set(10, controller->getParamNormalized(reductionId) * 100);
    }

  public:
    explicit View(Steinberg::Vst::EditController* owner) : EditorView(owner) { rect = {0, 0, width, height}; }
    ~View() override { close(); }
    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override
    {
#if defined(__APPLE__)
        const auto expected = Steinberg::kPlatformTypeNSView;
#else
        const auto expected = Steinberg::kPlatformTypeX11EmbedWindowID;
#endif
        return type && !std::strcmp(type, expected) ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override
    {
        if (isPlatformTypeSupported(type) != Steinberg::kResultTrue || isAttached())
            return Steinberg::kResultFalse;
#if defined(__APPLE__)
        if (!open(reinterpret_cast<uintptr_t>(parent)))
            return Steinberg::kResultFalse;
        poll();
        idle();
        return EditorView::attached(parent, type);
#else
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
#endif
    }
    Steinberg::tresult PLUGIN_API removed() override
    {
#if !defined(__APPLE__)
        if (loop)
            loop->unregisterTimer(this);
        loop = nullptr;
#endif
        close();
        return EditorView::removed();
    }
#if !defined(__APPLE__)
    void PLUGIN_API onTimer() override
    {
        poll();
        idle();
    }
    DEFINE_INTERFACES
    DEF_INTERFACE(Steinberg::Linux::ITimerHandler)
    END_DEFINE_INTERFACES(EditorView)
    REFCOUNT_METHODS(EditorView)
#endif
};
} // namespace light
