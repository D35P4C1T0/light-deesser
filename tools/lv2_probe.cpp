#include "parameters.h"
#include <lilv/lilv.h>
#include <lv2/atom/forge.h>
#include <lv2/time/time.h>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

// Accept the same normalized events and interleaved floats as vst_probe.
int main(int argc, char** argv)
{
    if (argc < 9)
        return 1;
    const int channels = std::stoi(argv[5]), block = std::stoi(argv[6]);
    if ((channels != 1 && channels != 2) || block <= 0)
        return 1;
    auto world = lilv_world_new();
    auto bundle = lilv_new_file_uri(world, nullptr, argv[1]);
    lilv_world_load_bundle(world, bundle);
    lilv_node_free(bundle);
    auto uri = lilv_new_uri(world, channels == 1 ? "https://github.com/D35P4C1T0/light-deesser#mono"
                                                 : "https://github.com/D35P4C1T0/light-deesser#stereo");
    auto plugin = lilv_plugins_get_by_uri(lilv_world_get_all_plugins(world), uri);
    lilv_node_free(uri);
    if (!plugin || lilv_plugin_get_num_ports(plugin) != 13 + 2 * channels ||
        !lilv_plugin_has_latency(plugin) || lilv_plugin_get_latency_port_index(plugin) != 10)
        return 1;

    std::map<std::string, LV2_URID> urids;
    LV2_URID_Map map{&urids, [](void* data, const char* name) {
                         auto& table = *static_cast<decltype(urids)*>(data);
                         return table.emplace(name, table.size() + 1).first->second;
                     }};
    LV2_Feature feature{LV2_URID__map, &map};
    const LV2_Feature* features[] = {&feature, nullptr};
    auto instance = lilv_plugin_instantiate(plugin, std::stod(argv[4]), features);
    if (!instance)
        return 1;
    float ports[17]{};
    lilv_plugin_get_port_ranges_float(plugin, nullptr, nullptr, ports);
    for (unsigned i = 0; i <= 10; ++i)
        lilv_instance_connect_port(instance, i, &ports[i]);

    float meter = 0;
    lilv_instance_connect_port(instance, 12 + 2 * channels, &meter);
    LV2_Atom_Forge forge;
    lv2_atom_forge_init(&forge, &map);
    alignas(8) uint8_t events[256];
    lilv_instance_connect_port(instance, 11, events);
    std::vector<float> audio(block * channels), planar(audio.size());
    for (int c = 0; c < channels; ++c)
    {
        auto samples = planar.data() + block * c;
        lilv_instance_connect_port(instance, 12 + 2 * c, samples);
        lilv_instance_connect_port(instance, 13 + 2 * c, samples);
    }
    std::ifstream input(argv[2], std::ios::binary);
    std::ofstream output(argv[3], std::ios::binary);
    if (!input || !output)
        return 1;
    lilv_instance_activate(instance);
    int arg = 9;
    for (size_t pos = 0; input.peek() != EOF; pos += block)
    {
        input.read(reinterpret_cast<char*>(audio.data()), audio.size() * sizeof(float));
        auto count = input.gcount() / (channels * sizeof(float));
        lv2_atom_forge_set_buffer(&forge, events, sizeof(events));
        LV2_Atom_Forge_Frame sequence;
        lv2_atom_forge_sequence_head(&forge, &sequence, 0);
        while (arg < argc)
        {
            std::string token = argv[arg];
            if (token.starts_with('@') && std::stoull(token.substr(1)) > pos)
                break;
            ++arg;
            if (token.starts_with('@'))
                continue;
            if (token == "play" || token == "stop")
            {
                LV2_Atom_Forge_Frame object;
                lv2_atom_forge_frame_time(&forge, 0);
                lv2_atom_forge_object(&forge, &object, 0, urids.at(LV2_TIME__Position));
                lv2_atom_forge_key(&forge, urids.at(LV2_TIME__speed));
                lv2_atom_forge_float(&forge, token == "play" ? 1.f : 0.f);
                lv2_atom_forge_pop(&forge, &object);
                continue;
            }
            auto values = light::defaults;
            auto id = std::find(std::begin(light::ids), std::end(light::ids), std::stoul(token));
            if (id == std::end(light::ids))
                return 1;
            auto i = id - light::ids;
            values[i] = std::stod(token.substr(token.find('=') + 1));
            const auto s = light::settings(values);
            const float plain[] = {float(s.on),      s.threshold, s.ratio,  s.knee,        float(s.band),
                                   float(s.quality), s.mix * 100, s.makeup, float(s.mode), float(s.bypass)};
            ports[i] = plain[i];
        }
        lv2_atom_forge_pop(&forge, &sequence);
        for (int i = 0; i < count; ++i)
            for (int c = 0; c < channels; ++c)
                planar[c * block + i] = audio[i * channels + c];
        lilv_instance_run(instance, count);
        if (!std::isfinite(meter) || meter < 0 || (ports[9] >= .5f && meter != 0))
            return 1;
        for (int i = 0; i < count; ++i)
            for (int c = 0; c < channels; ++c)
                audio[i * channels + c] = planar[c * block + i];
        output.write(reinterpret_cast<char*>(audio.data()), input.gcount());
    }
    std::printf("reduction %.4f\n", meter);
    std::printf("latency %.0f\n", ports[10]);
    lilv_instance_deactivate(instance);
    lilv_instance_free(instance);
    lilv_world_free(world);
    return output ? 0 : 1;
}
