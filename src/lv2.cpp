#include "dsp.h"
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <cstring>
#include <new>
#include <xmmintrin.h>

namespace
{
constexpr char mono[] = "https://github.com/D35P4C1T0/light-deesser#mono";
constexpr char stereo[] = "https://github.com/D35P4C1T0/light-deesser#stereo";

struct Instance
{
    double rate;
    int channels;
    light::DSP dsp;
    light::Settings last{};
    float* controls[10]{};
    float *latency{}, *meter{};
    const LV2_Atom_Sequence* events{};
    float* in[2]{};
    float* out[2]{};
    LV2_URID object{}, position{}, speed{}, number{};
    bool playing = false;

    light::Settings settings() const
    {
        auto value = [&](int i, float lo, float hi) {
            float v = *controls[i];
            return std::isfinite(v) ? std::clamp(v, lo, hi) : lo;
        };
        auto tenths = [&](int i, float lo, float hi) {
            return lo + .1f * std::round((value(i, lo, hi) - lo) * 10);
        };
        float ratio = 1 + .01f * std::round((value(2, 1, 10) - 1) * 100);
        return {value(0, 0, 1) >= .5f,
                tenths(1, -60, 0),
                ratio == 4 ? 4.00000048f : ratio,
                20 - .1f * std::round((20 - value(3, 0, 20)) * 10),
                int(std::round(value(4, 0, 3))),
                int(std::round(value(5, 0, 3))),
                tenths(6, 0, 100) * .01f,
                tenths(7, -10, 20),
                int(std::round(value(8, 0, 2))),
                value(9, 0, 1) >= .5f};
    }

    void updateTransport()
    {
        LV2_ATOM_SEQUENCE_FOREACH(events, event)
        {
            if (event->body.type != object || event->body.size < sizeof(LV2_Atom_Object_Body))
                continue;
            auto obj = reinterpret_cast<const LV2_Atom_Object*>(&event->body);
            if (obj->body.otype != position)
                continue;
            const LV2_Atom* v = nullptr;
            lv2_atom_object_get(obj, speed, &v, 0);
            if (v && v->type == number && v->size == sizeof(float))
                playing = reinterpret_cast<const LV2_Atom_Float*>(v)->body != 0;
        }
    }
};

LV2_Handle instantiate(const LV2_Descriptor* desc, double rate, const char*,
                       const LV2_Feature* const* features)
{
    if (!(rate >= 20 && rate <= 10000000))
        return nullptr;
    auto p = new (std::nothrow) Instance{rate, std::strcmp(desc->URI, mono) == 0 ? 1 : 2};
    if (!p)
        return nullptr;
    for (; features && *features; ++features)
    {
        if (std::strcmp((*features)->URI, LV2_URID__map) != 0)
            continue;
        auto map = static_cast<LV2_URID_Map*>((*features)->data);
        p->object = map->map(map->handle, LV2_ATOM__Object);
        p->position = map->map(map->handle, LV2_TIME__Position);
        p->speed = map->map(map->handle, LV2_TIME__speed);
        p->number = map->map(map->handle, LV2_ATOM__Float);
    }
    return p;
}

void connect(LV2_Handle handle, uint32_t port, void* buffer)
{
    auto& p = *static_cast<Instance*>(handle);
    auto samples = static_cast<float*>(buffer);
    if (port < 10)
        p.controls[port] = samples;
    else if (port == 10)
        p.latency = samples;
    else if (port == 11)
        p.events = static_cast<const LV2_Atom_Sequence*>(buffer);
    else if (port == 12 + 2 * p.channels)
        p.meter = samples;
    else if (port < 16)
        (port % 2 ? p.out : p.in)[(port - 12) / 2] = samples;
}

void activate(LV2_Handle handle)
{
    auto& p = *static_cast<Instance*>(handle);
    p.dsp = {};
    p.last = {};
    p.playing = false;
}

void run(LV2_Handle handle, uint32_t count)
{
    auto& p = *static_cast<Instance*>(handle);
    *p.latency = 70;
    if (!count)
    {
        if (p.meter)
            *p.meter = p.dsp.meter;
        return;
    }
    auto csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);
    auto settings = p.settings();
    if (settings != p.last)
    {
        p.dsp.configure(settings, p.rate);
        p.last = settings;
    }
    if (p.events && p.object)
        p.updateTransport();
    p.dsp.transport(p.playing);
    p.dsp.process(p.in, p.out, p.channels, count);
    if (p.meter)
        *p.meter = p.dsp.meter;
    _mm_setcsr(csr);
}

void cleanup(LV2_Handle handle)
{
    delete static_cast<Instance*>(handle);
}
} // namespace

LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index)
{
    static const LV2_Descriptor plugins[] = {
        {stereo, instantiate, connect, activate, run, nullptr, cleanup, nullptr},
        {mono, instantiate, connect, activate, run, nullptr, cleanup, nullptr}};
    return index < std::size(plugins) ? &plugins[index] : nullptr;
}
