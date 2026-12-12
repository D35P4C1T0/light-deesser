#include "editor.h"
#include <lv2/ui/ui.h>
#include <cstring>
#include <new>

namespace
{
struct UI final : light::Editor
{
    LV2UI_Write_Function send;
    LV2UI_Controller host;
    LV2UI_Touch* touch = nullptr;
    uint32_t meter;

    void gesture(int i, bool begin) override
    {
        if (touch)
            touch->touch(touch->handle, i, begin);
    }
    void write(int i, float value) override { send(host, i, sizeof(value), 0, &value); }
};

LV2UI_Handle instantiate(const LV2UI_Descriptor*, const char* plugin, const char*, LV2UI_Write_Function send,
                         LV2UI_Controller host, LV2UI_Widget* widget, const LV2_Feature* const* features)
{
    auto ui = new (std::nothrow) UI;
    if (!ui)
        return nullptr;
    ui->host = host;
    ui->send = send;
    ui->meter = std::strstr(plugin, "#mono") ? 14 : 16;
    uintptr_t parent = 0;
    for (; features && *features; ++features)
    {
        auto& f = **features;
        if (!std::strcmp(f.URI, LV2_UI__parent))
            parent = reinterpret_cast<uintptr_t>(f.data);
        if (!std::strcmp(f.URI, LV2_UI__touch))
            ui->touch = static_cast<LV2UI_Touch*>(f.data);
    }
    if (!ui->open(parent))
    {
        delete ui;
        return nullptr;
    }
    *widget = reinterpret_cast<LV2UI_Widget>(ui->handle());
    return ui;
}

void cleanup(LV2UI_Handle handle)
{
    auto ui = static_cast<UI*>(handle);
    ui->close();
    delete ui;
}

void event(LV2UI_Handle handle, uint32_t port, uint32_t size, uint32_t format, const void* data)
{
    auto ui = static_cast<UI*>(handle);
    if (!format && size == sizeof(float) && (port < 10 || port == ui->meter))
        ui->set(port == ui->meter ? 10 : port, *static_cast<const float*>(data));
}

const void* extension(const char* uri)
{
    static const LV2UI_Idle_Interface idle{[](LV2UI_Handle h) {
        static_cast<UI*>(h)->idle();
        return 0;
    }};
    return !std::strcmp(uri, LV2_UI__idleInterface) ? &idle : nullptr;
}
} // namespace

LV2_SYMBOL_EXPORT const LV2UI_Descriptor* lv2ui_descriptor(uint32_t index)
{
    static const LV2UI_Descriptor descriptor{"https://github.com/D35P4C1T0/light-deesser#editor", instantiate,
                                             cleanup, event, extension};
    return index ? nullptr : &descriptor;
}
