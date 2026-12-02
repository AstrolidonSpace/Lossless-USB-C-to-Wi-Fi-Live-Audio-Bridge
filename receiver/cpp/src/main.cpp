#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef HAVE_PORTAUDIO
#include <portaudio.h>
#endif
#endif

#include "protocol.hpp"
#include "jitter_buffer.hpp"
#include "drift_resampler.hpp"

using namespace audio_bridge;

static std::atomic<bool> g_running{true};

static void signal_handler(int) {
    g_running = false;
}

#ifdef _WIN32
static void run_wasapi_output(SequenceJitterBuffer& jb, AdaptiveDriftResampler& resampler) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;

    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator)))) {
        std::cerr << "[WASAPI] Failed to create MMDeviceEnumerator\n";
        CoUninitialize();
        return;
    }

    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&client)))) {
        std::cerr << "[WASAPI] Failed to activate default audio endpoint\n";
        if (device) device->Release();
        enumerator->Release();
        CoUninitialize();
        return;
    }

    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = jb.channels();
    wf.Format.nSamplesPerSec = jb.sample_rate();
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = (wf.Format.nChannels * wf.Format.wBitsPerSample) / 8;
    wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
    wf.Format.cbSize = 22;
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    /* 10 ms shared-mode event-driven buffer with automatic SRC if OS mixer rate differs */
    constexpr REFERENCE_TIME buffer_duration = 100000; /* 10 ms in 100-ns units */
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                  AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buffer_duration, 0,
                                    &wf.Format, nullptr);
    if (FAILED(hr)) {
        std::cerr << "[WASAPI] Initialize failed: 0x" << std::hex << hr << std::dec << "\n";
        client->Release();
        device->Release();
        enumerator->Release();
        CoUninitialize();
        return;
    }

    HANDLE event_handle = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    client->SetEventHandle(event_handle);

    UINT32 buffer_frames = 0;
    client->GetBufferSize(&buffer_frames);
    client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    client->Start();
    std::vector<float> tmp;

    while (g_running.load()) {
        DWORD wait_res = WaitForSingleObject(event_handle, 100);
        if (wait_res != WAIT_OBJECT_0) continue;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) continue;
        const UINT32 avail = buffer_frames - padding;
        if (avail == 0) continue;

        BYTE* data = nullptr;
        if (SUCCEEDED(render->GetBuffer(avail, &data))) {
            tmp.resize(avail * jb.channels());
            resampler.pull_resampled(tmp.data(), avail);
            std::memcpy(data, tmp.data(), tmp.size() * sizeof(float));
            render->ReleaseBuffer(avail, 0);
        }
    }

    client->Stop();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CloseHandle(event_handle);
    render->Release();
    client->Release();
    device->Release();
    enumerator->Release();
    CoUninitialize();
}
#endif

int main(int argc, char** argv) {
    uint16_t port = DEFAULT_PORT;
    uint32_t rate = 44100;
    uint8_t bits = 16;
    double prebuffer_ms = 22.0;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--rate" && i + 1 < argc) rate = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--bits" && i + 1 < argc) bits = static_cast<uint8_t>(std::stoi(argv[++i]));
        else if (arg == "--prebuffer-ms" && i + 1 < argc) prebuffer_ms = std::stod(argv[++i]);
    }

    std::signal(SIGINT, signal_handler);

#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#else
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
#endif

    int rcvbuf = 4 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::cerr << "Failed to bind UDP port " << port << "\n";
        return 1;
    }

#ifdef _WIN32
    DWORD timeout_ms = 100;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
    timeval tv{0, 100000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    SequenceJitterBuffer jb(rate, 2, prebuffer_ms);
    AdaptiveDriftResampler resampler(jb, prebuffer_ms);
    std::atomic<uint8_t> current_bits{bits};

    std::cout << "C++ Audio Bridge Receiver listening on 0.0.0.0:" << port
              << " (" << static_cast<int>(bits) << "-bit / " << rate << " Hz)\n";

    std::thread ingest([&]() {
        std::vector<uint8_t> buf(4096);
        std::vector<float> pcm;
        while (g_running.load()) {
            int n = recvfrom(sock, reinterpret_cast<char*>(buf.data()),
                             static_cast<int>(buf.size()), 0, nullptr, nullptr);
            if (n < static_cast<int>(HEADER_SIZE)) continue;

            uint16_t magic = 0;
            std::memcpy(&magic, buf.data(), 2);
            if (magic == MAGIC_META && n >= static_cast<int>(sizeof(MetaPacket))) {
                MetaPacket meta{};
                std::memcpy(&meta, buf.data(), sizeof(meta));
                if ((meta.sample_rate_hz == 44100 || meta.sample_rate_hz == 48000) &&
                    (meta.bit_depth == 16 || meta.bit_depth == 24)) {
                    current_bits.store(meta.bit_depth);
                    jb.reconfigure(meta.sample_rate_hz, meta.channels);
                }
                continue;
            }
            if (magic == MAGIC_DATA) {
                AudioPacketHeader hdr{};
                std::memcpy(&hdr, buf.data(), sizeof(hdr));
                if (hdr.payload_len > 0 && n >= static_cast<int>(HEADER_SIZE + hdr.payload_len)) {
                    decode_pcm_to_float(buf.data() + HEADER_SIZE, hdr.payload_len,
                                        current_bits.load(), jb.channels(), pcm);
                    jb.push_packet(hdr.seq_num, pcm);
                }
            }
        }
    });

#ifdef _WIN32
    std::thread audio_thread([&]() { run_wasapi_output(jb, resampler); });
#endif

    while (g_running.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        auto st = jb.stats();
        std::cout << "[RX] pkts=" << st.packets_received
                  << " plc=" << st.packets_concealed
                  << " underrun=" << st.underruns
                  << " buf=" << jb.occupancy_ms() << "ms"
                  << " drift=" << resampler.drift_ppm() << "ppm\n";
    }

#ifdef _WIN32
    audio_thread.join();
    closesocket(sock);
    WSACleanup();
#else
    close(sock);
#endif
    ingest.join();
    return 0;
}
