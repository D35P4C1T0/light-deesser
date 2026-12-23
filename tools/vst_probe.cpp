#include "vst3_c_api.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <dlfcn.h>

using namespace std::chrono;

static void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

#define CALL(object, method, ...) ((object)->lpVtbl->method((object)__VA_OPT__(, ) __VA_ARGS__))
#define OK(call) require((call) == Steinberg_kResultOk, #call)

using QueueInterface = Steinberg_Vst_IParamValueQueue;
using ChangesInterface = Steinberg_Vst_IParameterChanges;
using Result = Steinberg_tresult;
using Int = Steinberg_int32;

struct Queue : QueueInterface
{
    Steinberg_Vst_ParamID id;
    double value;
};

struct Changes : ChangesInterface
{
    std::vector<Queue> queues;
};

static Steinberg_Vst_IParamValueQueueVtbl queueMethods = {
    nullptr,
    nullptr,
    nullptr,
    [](void* self) { return static_cast<Queue*>(self)->id; },
    [](void*) -> Int { return 1; },
    [](void* self, Int index, Int* offset, double* value) -> Result {
        if (index != 0)
            return Steinberg_kInvalidArgument;
        *offset = 0;
        *value = static_cast<Queue*>(self)->value;
        return Steinberg_kResultOk;
    },
    [](void* self, Int, double value, Int* index) -> Result {
        static_cast<Queue*>(self)->value = value;
        *index = 0;
        return Steinberg_kResultOk;
    }};
static Steinberg_Vst_IParameterChangesVtbl changesMethods = {
    nullptr,
    nullptr,
    nullptr,
    [](void* self) -> Int { return static_cast<Int>(static_cast<Changes*>(self)->queues.size()); },
    [](void* self, Int index) -> QueueInterface* { return &static_cast<Changes*>(self)->queues.at(index); },
    [](void* self, const Steinberg_Vst_ParamID* id, Int* index) -> QueueInterface* {
        auto& queues = static_cast<Changes*>(self)->queues;
        if (queues.empty() || queues[0].id != *id)
            return nullptr;
        *index = 0;
        return &queues[0];
    }};

static std::string ascii(const Steinberg_Vst_TChar* source)
{
    std::string result;
    for (; *source; ++source)
        result += *source < 128 ? static_cast<char>(*source) : '?';
    return result;
}

struct Event
{
    Changes changes{{&changesMethods}, {}};
    int transport = -1;
};
using Timeline = std::map<size_t, Event>;

template <typename Sample>
static void render(Steinberg_Vst_IComponent* component, Steinberg_Vst_IAudioProcessor* processor,
                   int channels, int block, double rate, int repeats, char** argv, Changes& changes,
                   Timeline& timeline)
{
    const int format = sizeof(Sample) == 4 ? 0 : 1;
    auto layout = channels == 1 ? Steinberg_Vst_SpeakerArr_kMono : Steinberg_Vst_SpeakerArr_kStereo;
    OK(CALL(processor, setBusArrangements, &layout, 1, &layout, 1));
    for (int dir = 0; dir < 2; ++dir)
        OK(CALL(component, activateBus, 0, dir, 0, 1));

    Steinberg_Vst_ProcessSetup setup{0, format, block, rate};
    OK(CALL(processor, setupProcessing, &setup));
    OK(CALL(component, setActive, 1));
    CALL(processor, setProcessing, 1);

    // Send initial parameter changes before the first block of audio.
    Steinberg_Vst_ProcessData flush{0, format, 0, 0, 0, nullptr, nullptr, &changes};
    OK(CALL(processor, process, &flush));
    std::printf("latency %u\n", CALL(processor, getLatencySamples));

    std::ifstream input(argv[2], std::ios::binary | std::ios::ate);
    require(input.good(), "Cannot open input");
    const auto bytes = static_cast<std::streamoff>(input.tellg());
    require(bytes > 0 && bytes % (channels * sizeof(Sample)) == 0, "Invalid raw input length");
    std::vector<Sample> samples(bytes / sizeof(Sample));
    input.seekg(0);
    require(bool(input.read(reinterpret_cast<char*>(samples.data()), bytes)), "Cannot read input");
    std::vector<Sample> result(samples.size());

    std::vector<Sample> inStorage(block * channels);
    std::vector<Sample> outStorage(block * channels);
    Sample* in[2] = {inStorage.data(), channels == 2 ? inStorage.data() + block : nullptr};
    Sample* out[2] = {outStorage.data(), channels == 2 ? outStorage.data() + block : nullptr};
    Steinberg_Vst_AudioBusBuffers inputBus{}, outputBus{};
    inputBus.numChannels = outputBus.numChannels = channels;
    if constexpr (sizeof(Sample) == 4)
    {
        inputBus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = in;
        outputBus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = out;
    }
    else
    {
        inputBus.Steinberg_Vst_AudioBusBuffers_channelBuffers64 = in;
        outputBus.Steinberg_Vst_AudioBusBuffers_channelBuffers64 = out;
    }

    Steinberg_Vst_ProcessContext context{};
    context.sampleRate = rate;
    Steinberg_Vst_ProcessData data{0,          format,  0,       1,       1,       &inputBus,
                                   &outputBus, nullptr, nullptr, nullptr, nullptr, &context};
    Changes outputChanges{{&changesMethods}, {{{&queueMethods}, 0x47524442, 0}}};
    data.outputParameterChanges = &outputChanges;
    steady_clock::duration elapsed{};
    for (int pass = 0; pass < repeats; ++pass)
    {
        context.state = 0;
        const auto frames = samples.size() / channels;
        for (size_t pos = 0; pos < frames; pos += block)
        {
            data.numSamples = static_cast<int>(std::min<size_t>(block, frames - pos));
            context.projectTimeSamples = pos;
            data.inputParameterChanges = nullptr;
            if (auto event = timeline.find(pos); event != timeline.end())
            {
                if (event->second.transport >= 0)
                    context.state = event->second.transport;
                data.inputParameterChanges = &event->second.changes;
            }
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < data.numSamples; ++i)
                    in[ch][i] = samples[(pos + i) * channels + ch];

            const auto start = steady_clock::now();
            OK(CALL(processor, process, &data));
            elapsed += steady_clock::now() - start;

            if (pass == 0)
                for (int ch = 0; ch < channels; ++ch)
                    for (int i = 0; i < data.numSamples; ++i)
                        result[(pos + i) * channels + ch] = out[ch][i];
        }
    }

    std::ofstream output(argv[3], std::ios::binary);
    require(bool(output.write(reinterpret_cast<const char*>(result.data()), bytes)), "Cannot write output");
    std::printf("reduction %.4f\n", outputChanges.queues[0].value * 100);
    std::printf("ns/frame %.3f\n",
                duration<double, std::nano>(elapsed).count() / (samples.size() / channels) / repeats);
    CALL(processor, setProcessing, 0);
    OK(CALL(component, setActive, 0));
}

int main(int argc, char** argv)
{
    require(argc == 2 || argc >= 9, "Usage: vst_probe MODULE [INPUT OUTPUT RATE CHANNELS BLOCK BITS REPEATS "
                                    "[ID=VALUE ... [@FRAME [play|stop] ID=VALUE ...]...]]");
    auto module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    require(module, module ? "" : dlerror());
    auto symbol = [module](const char* name) { return dlsym(module, name); };
    auto init = reinterpret_cast<bool (*)(void*)>(symbol("ModuleEntry"));
    auto exitModule = reinterpret_cast<bool (*)()>(symbol("ModuleExit"));
    if (init)
    {
        require(init(module), "ModuleEntry failed");
        require(exitModule, "Missing ModuleExit");
    }
    else
    {
        auto bInit = reinterpret_cast<bool (*)(void*)>(symbol("bundleEntry"));
        require(bInit && bInit(nullptr), "ModuleEntry/bundleEntry failed");
    }
    auto getFactory = reinterpret_cast<Steinberg_IPluginFactory* (*)()>(symbol("GetPluginFactory"));
    require(getFactory, "Missing factory");
    auto* factory = getFactory();
    require(factory, "Null factory");

    Steinberg_PClassInfo info{};
    for (int i = 0; i < CALL(factory, countClasses); ++i)
    {
        OK(CALL(factory, getClassInfo, i, &info));
        if (std::strcmp(info.category, "Audio Module Class") == 0)
            break;
    }
    require(std::strcmp(info.category, "Audio Module Class") == 0, "No audio class");
    Steinberg_Vst_IComponent* component = nullptr;
    OK(CALL(factory, createInstance, info.cid, Steinberg_Vst_IComponent_iid,
            reinterpret_cast<void**>(&component)));
    OK(CALL(component, initialize, nullptr));
    Steinberg_Vst_IAudioProcessor* processor = nullptr;
    OK(CALL(component, queryInterface, Steinberg_Vst_IAudioProcessor_iid,
            reinterpret_cast<void**>(&processor)));

    if (argc == 2)
    {
        std::printf("%s\n", info.name);
        Steinberg_TUID controllerId{};
        Steinberg_Vst_IEditController* controller = nullptr;
        OK(CALL(component, getControllerClassId, controllerId));
        OK(CALL(factory, createInstance, controllerId, Steinberg_Vst_IEditController_iid,
                reinterpret_cast<void**>(&controller)));
        OK(CALL(controller, initialize, nullptr));
        Steinberg_Vst_IConnectionPoint *a = nullptr, *b = nullptr;
        if (CALL(component, queryInterface, Steinberg_Vst_IConnectionPoint_iid, (void**)&a) ==
                Steinberg_kResultOk &&
            CALL(controller, queryInterface, Steinberg_Vst_IConnectionPoint_iid, (void**)&b) ==
                Steinberg_kResultOk)
        {
            CALL(a, connect, b);
            CALL(b, connect, a);
        }
        for (int i = 0; i < CALL(controller, getParameterCount); ++i)
        {
            Steinberg_Vst_ParameterInfo param{};
            OK(CALL(controller, getParameterInfo, i, &param));
            std::printf("%u\t%s\tsteps %i\tdefault %.12g\tflags %x", param.id, ascii(param.title).c_str(),
                        param.stepCount, param.defaultNormalizedValue, param.flags);
            const int steps = std::max(4, param.stepCount);
            for (int step = 0; step <= steps; ++step)
            {
                Steinberg_Vst_String128 label{};
                const double norm = double(step) / steps;
                OK(CALL(controller, getParamStringByValue, param.id, norm, label));
                std::printf("\t%.4g=%s", norm, ascii(label).c_str());
            }
            std::puts("");
        }
        if (a && b)
        {
            CALL(b, disconnect, a);
            CALL(a, disconnect, b);
        }
        if (a)
            CALL(a, release);
        if (b)
            CALL(b, release);
        OK(CALL(controller, terminate));
        CALL(controller, release);
    }
    else
    {
        const double rate = std::stod(argv[4]);
        const int channels = std::stoi(argv[5]), block = std::stoi(argv[6]);
        const int bits = std::stoi(argv[7]), repeats = std::stoi(argv[8]);
        require((channels == 1 || channels == 2) && rate > 0 && block > 0 && repeats > 0 &&
                    (bits == 32 || bits == 64),
                "Invalid render settings");
        OK(CALL(processor, canProcessSampleSize, bits == 32 ? 0 : 1));
        Changes changes{{&changesMethods}, {}};
        Timeline timeline;
        Event* event = nullptr;
        for (int i = 9; i < argc; ++i)
        {
            const std::string arg = argv[i];
            if (arg.starts_with('@'))
            {
                const auto changeAt = std::stoull(arg.substr(1));
                require(changeAt % block == 0, "Change frame must be a block boundary");
                event = &timeline[changeAt];
                continue;
            }
            if (event && (arg == "play" || arg == "stop"))
            {
                event->transport = arg == "play" ? Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying : 0;
                continue;
            }
            const auto equals = arg.find('=');
            require(equals != std::string::npos, "Expected ID=VALUE");
            (event ? event->changes : changes)
                .queues.push_back({{&queueMethods},
                                   static_cast<Steinberg_Vst_ParamID>(std::stoul(arg)),
                                   std::stod(arg.substr(equals + 1))});
        }
        if (bits == 32)
            render<float>(component, processor, channels, block, rate, repeats, argv, changes, timeline);
        else
            render<double>(component, processor, channels, block, rate, repeats, argv, changes, timeline);
    }
    CALL(processor, release);
    OK(CALL(component, terminate));
    CALL(component, release);
    CALL(factory, release);
    if (exitModule)
        require(exitModule(), "Module exit failed");
    dlclose(module);
}
