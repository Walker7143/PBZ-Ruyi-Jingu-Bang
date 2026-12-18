// Zero-console in-process Win64 16-voice 48kHz stereo polyphonic audio mixer for 如意金箍棒 Mod.
// Loaded via Lua package.loadlib(".../jgb_audio_native.dll", "jgb_audio_start").
// ABI-independent: takes opaque lua_State* and returns 0 (zero Lua C API symbols imported).
// Statically linked CRT (/MT): only imports KERNEL32.dll and WINMM.dll (zero VC++ Redist required).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "winmm.lib")

namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kBitsPerSample = 16;
constexpr int kBufferFrames = 384; // 8.0 ms per buffer
constexpr int kBufferSamples = kBufferFrames * kChannels;
constexpr int kBufferBytes = kBufferSamples * 2;
constexpr int kNumBuffers = 4;
constexpr int kMaxVoices = 16;
constexpr int kReleaseSamples = 1536; // 16 ms fade-out at 48kHz stereo

HMODULE g_module = nullptr;
std::atomic<long> g_started{0};
std::atomic<bool> g_stop{false};

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) {
        // Fallback to active ANSI code page if Lua wrote local-codepage TEMP path
        n = MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (n <= 0) return L"";
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], n);
        return w;
    }
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

bool read_file_bytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64LL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD total = 0;
    while (total < static_cast<DWORD>(out.size())) {
        DWORD got = 0;
        if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size()) - total, &got, nullptr) || got == 0) {
            break;
        }
        total += got;
    }
    CloseHandle(h);
    out.resize(total);
    return total > 0;
}

void write_small_file(const std::wstring& path, const std::string& content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
}

struct Voice {
    bool active = false;
    std::string cue;
    const std::vector<int16_t>* samples = nullptr;
    size_t pos = 0;
    int release = 0;
    float gain = 1.0f;
    uint64_t seq = 0;
};

class PolyMixer {
public:
    ~PolyMixer() { shutdown(); }

    int load_directory(const std::wstring& audioDir, const std::wstring& seeThroughPath) {
        if (!audioDir.empty()) {
            std::wstring pattern = audioDir + L"\\*.wav";
            WIN32_FIND_DATAW fd{};
            HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        std::wstring fname = fd.cFileName;
                        size_t dot = fname.find_last_of(L'.');
                        std::wstring stem = (dot == std::wstring::npos) ? fname : fname.substr(0, dot);
                        std::string cue = to_lower_ascii(wide_to_utf8(stem));
                        try_load_wav(cue, audioDir + L"\\" + fname);
                    }
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
        }
        if (!seeThroughPath.empty()) {
            try_load_wav("seethrough", seeThroughPath);
        }
        return static_cast<int>(bank_.size());
    }

    bool start() {
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = kChannels;
        fmt.nSamplesPerSec = kSampleRate;
        fmt.wBitsPerSample = kBitsPerSample;
        fmt.nBlockAlign = static_cast<WORD>(kChannels * (kBitsPerSample / 8));
        fmt.nAvgBytesPerSec = static_cast<DWORD>(kSampleRate * fmt.nBlockAlign);
        fmt.cbSize = 0;

        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_) return false;

        MMRESULT rc = waveOutOpen(&waveOut_, WAVE_MAPPER, &fmt,
            reinterpret_cast<DWORD_PTR>(event_), 0, CALLBACK_EVENT);
        if (rc != MMSYSERR_NOERROR || !waveOut_) {
            CloseHandle(event_);
            event_ = nullptr;
            return false;
        }

        for (int i = 0; i < kNumBuffers; ++i) {
            std::memset(buffers_[i], 0, kBufferBytes);
            std::memset(&headers_[i], 0, sizeof(WAVEHDR));
            headers_[i].lpData = reinterpret_cast<LPSTR>(buffers_[i]);
            headers_[i].dwBufferLength = kBufferBytes;
            waveOutPrepareHeader(waveOut_, &headers_[i], sizeof(WAVEHDR));
            waveOutWrite(waveOut_, &headers_[i], sizeof(WAVEHDR));
        }

        mixStop_.store(false);
        mixThread_ = CreateThread(nullptr, 0, &PolyMixer::mix_thread_proc, this, 0, nullptr);
        if (mixThread_) {
            SetThreadPriority(mixThread_, THREAD_PRIORITY_ABOVE_NORMAL);
        }
        return mixThread_ != nullptr;
    }

    void play(const std::string& rawCue, float gain) {
        std::string cue = to_lower_ascii(rawCue);
        if (cue.empty() || gain <= 0.0f) return;
        if (gain > 1.8f) gain = 1.8f;

        std::lock_guard<std::mutex> lk(mu_);
        int next = 0;
        auto itCnt = variantCounter_.find(cue);
        if (itCnt != variantCounter_.end()) next = itCnt->second;

        std::string actualKey = cue;
        if (next > 1) {
            std::string candidate = cue + "_v" + std::to_string(next);
            if (bank_.find(candidate) != bank_.end()) {
                actualKey = candidate;
            } else {
                next = 1;
            }
        } else {
            next = 1;
        }
        variantCounter_[cue] = next + 1;

        auto itBank = bank_.find(actualKey);
        if (itBank == bank_.end()) {
            itBank = bank_.find(cue);
            if (itBank == bank_.end()) return;
        }
        const std::vector<int16_t>* samples = &itBank->second;
        const bool isHit = cue.rfind("hit_", 0) == 0;

        int slot = -1;
        int oldestSlot = 0;
        uint64_t oldestSeq = UINT64_MAX;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (voices_[i].active) {
                if (voices_[i].release == 0 && voices_[i].cue == cue && voices_[i].pos < 2400 && !isHit) {
                    return; // 25ms dedup matching jgb_audio_engine.ps1
                }
                if (voices_[i].seq < oldestSeq) {
                    oldestSeq = voices_[i].seq;
                    oldestSlot = i;
                }
            } else if (slot < 0) {
                slot = i;
            }
        }
        if (slot < 0) slot = oldestSlot;
        voices_[slot].active = true;
        voices_[slot].cue = cue;
        voices_[slot].samples = samples;
        voices_[slot].pos = 0;
        voices_[slot].gain = gain;
        voices_[slot].release = 0;
        voices_[slot].seq = ++seqCounter_;
    }

    void stop_cue(const std::string& rawCue) {
        std::string cue = to_lower_ascii(rawCue);
        if (cue.empty()) return;
        std::lock_guard<std::mutex> lk(mu_);
        for (int i = 0; i < kMaxVoices; ++i) {
            if (voices_[i].active && voices_[i].cue == cue && voices_[i].release == 0) {
                voices_[i].release = kReleaseSamples;
            }
        }
    }

    void set_paused(bool paused) { paused_.store(paused); }

    void set_volume(float vol) {
        if (!std::isfinite(vol)) return;
        if (vol < 0.0f) vol = 0.0f;
        if (vol > 1.5f) vol = 1.5f;
        masterVolume_.store(vol);
    }

    void shutdown() {
        mixStop_.store(true);
        if (event_) SetEvent(event_);
        if (mixThread_) {
            WaitForSingleObject(mixThread_, 400);
            CloseHandle(mixThread_);
            mixThread_ = nullptr;
        }
        if (waveOut_) {
            waveOutReset(waveOut_);
            for (int i = 0; i < kNumBuffers; ++i) {
                if (headers_[i].dwFlags & WHDR_PREPARED) {
                    waveOutUnprepareHeader(waveOut_, &headers_[i], sizeof(WAVEHDR));
                }
            }
            waveOutClose(waveOut_);
            waveOut_ = nullptr;
        }
        if (event_) {
            CloseHandle(event_);
            event_ = nullptr;
        }
    }

private:
    bool try_load_wav(const std::string& cue, const std::wstring& path) {
        std::vector<uint8_t> raw;
        if (!read_file_bytes(path, raw) || raw.size() < 44) return false;
        if (std::memcmp(raw.data(), "RIFF", 4) != 0 || std::memcmp(raw.data() + 8, "WAVE", 4) != 0) return false;

        uint16_t fmtTag = 0, ch = 0, bps = 0;
        uint32_t sr = 0;
        bool hasFmt = false;
        size_t dataOff = 0, dataSize = 0;
        bool hasData = false;

        size_t pos = 12;
        while (pos + 8 <= raw.size()) {
            uint32_t sz = 0;
            std::memcpy(&sz, raw.data() + pos + 4, 4);
            if (std::memcmp(raw.data() + pos, "fmt ", 4) == 0 && pos + 8 + 16 <= raw.size()) {
                std::memcpy(&fmtTag, raw.data() + pos + 8, 2);
                std::memcpy(&ch, raw.data() + pos + 10, 2);
                std::memcpy(&sr, raw.data() + pos + 12, 4);
                std::memcpy(&bps, raw.data() + pos + 22, 2);
                hasFmt = true;
            } else if (std::memcmp(raw.data() + pos, "data", 4) == 0) {
                dataOff = pos + 8;
                dataSize = std::min<size_t>(sz, raw.size() - dataOff);
                hasData = true;
                break;
            }
            pos += 8 + sz + (sz & 1U);
        }
        if (!hasFmt || !hasData || fmtTag != 1 || bps != 16 || sr != kSampleRate || (ch != 1 && ch != 2) || dataSize < 4) {
            return false;
        }

        size_t srcSamples = dataSize / 2;
        std::vector<int16_t> stereo;
        if (ch == 2) {
            stereo.resize(srcSamples);
            std::memcpy(stereo.data(), raw.data() + dataOff, srcSamples * 2);
        } else {
            stereo.resize(srcSamples * 2);
            for (size_t i = 0; i < srcSamples; ++i) {
                int16_t s = 0;
                std::memcpy(&s, raw.data() + dataOff + i * 2, 2);
                stereo[2 * i] = s;
                stereo[2 * i + 1] = s;
            }
        }
        bank_[cue] = std::move(stereo);
        return true;
    }

    static DWORD WINAPI mix_thread_proc(LPVOID arg) {
        static_cast<PolyMixer*>(arg)->mix_loop();
        return 0;
    }

    void mix_loop() {
        float mix[kBufferSamples];
        while (!mixStop_.load() && !g_stop.load()) {
            WaitForSingleObject(event_, 20);
            if (mixStop_.load() || g_stop.load()) break;
            for (int b = 0; b < kNumBuffers; ++b) {
                if ((headers_[b].dwFlags & WHDR_DONE) == 0) continue;

                bool any = false;
                if (!paused_.load()) {
                    std::memset(mix, 0, sizeof(mix));
                    float master = masterVolume_.load();
                    std::lock_guard<std::mutex> lk(mu_);
                    for (int v = 0; v < kMaxVoices; ++v) {
                        if (!voices_[v].active || !voices_[v].samples) continue;
                        const auto& src = *voices_[v].samples;
                        size_t pos = voices_[v].pos;
                        if (pos >= src.size()) {
                            voices_[v].active = false;
                            voices_[v].samples = nullptr;
                            continue;
                        }
                        size_t rem = src.size() - pos;
                        size_t take = std::min<size_t>(rem, kBufferSamples);
                        float g = voices_[v].gain * master;
                        int rel = voices_[v].release;
                        if (rel > 0) {
                            take = std::min<size_t>(take, static_cast<size_t>(rel));
                            for (size_t i = 0; i < take; ++i) {
                                float env = static_cast<float>(rel - static_cast<int>(i & ~static_cast<size_t>(1))) /
                                            static_cast<float>(kReleaseSamples);
                                mix[i] += static_cast<float>(src[pos + i]) * g * env;
                            }
                            voices_[v].release -= static_cast<int>(take);
                        } else {
                            for (size_t i = 0; i < take; ++i) {
                                mix[i] += static_cast<float>(src[pos + i]) * g;
                            }
                        }
                        any = true;
                        pos += take;
                        if (pos >= src.size() || (rel > 0 && voices_[v].release <= 0)) {
                            voices_[v].active = false;
                            voices_[v].samples = nullptr;
                        } else {
                            voices_[v].pos = pos;
                        }
                    }
                }

                int16_t* dst = reinterpret_cast<int16_t*>(buffers_[b]);
                if (!any) {
                    std::memset(dst, 0, kBufferBytes);
                } else {
                    for (int i = 0; i < kBufferSamples; ++i) {
                        float x = mix[i];
                        if (x > 26000.0f) {
                            x = 26000.0f + 6000.0f * std::tanh((x - 26000.0f) / 12000.0f);
                        } else if (x < -26000.0f) {
                            x = -26000.0f + 6000.0f * std::tanh((x + 26000.0f) / 12000.0f);
                        }
                        int iv = static_cast<int>(x);
                        if (iv > 32767) iv = 32767;
                        else if (iv < -32768) iv = -32768;
                        dst[i] = static_cast<int16_t>(iv);
                    }
                }
                waveOutWrite(waveOut_, &headers_[b], sizeof(WAVEHDR));
            }
        }
    }

    std::unordered_map<std::string, std::vector<int16_t>> bank_;
    std::unordered_map<std::string, int> variantCounter_;
    Voice voices_[kMaxVoices];
    std::mutex mu_;
    uint64_t seqCounter_ = 0;
    std::atomic<bool> paused_{false};
    std::atomic<float> masterVolume_{1.0f};
    std::atomic<bool> mixStop_{false};

    HWAVEOUT waveOut_ = nullptr;
    HANDLE event_ = nullptr;
    HANDLE mixThread_ = nullptr;
    uint8_t buffers_[kNumBuffers][kBufferBytes];
    WAVEHDR headers_[kNumBuffers];
};

struct WorkerConfig {
    std::wstring audioDir;
    std::wstring seeThroughPath;
    std::wstring queuePath;
    std::wstring readyPath;
};

void dispatch_line(PolyMixer& mixer, const std::string& raw, bool& wantExit) {
    size_t a = 0;
    while (a < raw.size() && (raw[a] == ' ' || raw[a] == '\t' || raw[a] == '\r')) ++a;
    size_t b = raw.size();
    while (b > a && (raw[b - 1] == ' ' || raw[b - 1] == '\t' || raw[b - 1] == '\r')) --b;
    if (b <= a) return;
    std::string line = raw.substr(a, b - a);
    if (line == "EXIT") {
        wantExit = true;
        return;
    }
    bool allDigits = true;
    for (char c : line) {
        if (c < '0' || c > '9') { allDigits = false; break; }
    }
    if (allDigits) {
        mixer.play("seethrough", 1.0f);
        return;
    }

    // Split on spaces
    std::vector<std::string> parts;
    size_t p = 0;
    while (p < line.size()) {
        while (p < line.size() && line[p] == ' ') ++p;
        if (p >= line.size()) break;
        size_t e = line.find(' ', p);
        if (e == std::string::npos) e = line.size();
        parts.push_back(line.substr(p, e - p));
        p = e;
    }
    if (parts.empty()) return;
    const std::string& cmd = parts[0];
    if (cmd == "P" && parts.size() >= 2) {
        float gain = 1.0f;
        if (parts.size() >= 3) {
            char* endp = nullptr;
            float parsed = std::strtof(parts[2].c_str(), &endp);
            if (endp && endp != parts[2].c_str()) gain = parsed;
        }
        mixer.play(parts[1], gain);
    } else if (cmd == "S" && parts.size() >= 2) {
        mixer.stop_cue(parts[1]);
    } else if (cmd == "M" && parts.size() >= 2) {
        mixer.set_paused(parts[1] == "1");
    } else if (cmd == "V" && parts.size() >= 2) {
        char* endp = nullptr;
        float vol = std::strtof(parts[1].c_str(), &endp);
        if (endp && endp != parts[1].c_str()) mixer.set_volume(vol);
    }
}

DWORD WINAPI worker_thread_proc(LPVOID arg) {
    WorkerConfig* cfg = static_cast<WorkerConfig*>(arg);
    if (!cfg) return 0;

    PolyMixer mixer;
    int loaded = mixer.load_directory(cfg->audioDir, cfg->seeThroughPath);
    if (loaded <= 0 || !mixer.start()) {
        write_small_file(cfg->readyPath, "FAIL\n");
        delete cfg;
        return 0;
    }
    write_small_file(cfg->readyPath, "READY " + std::to_string(loaded) + "\n");

    LARGE_INTEGER offset{};
    std::string partial;
    bool wantExit = false;

    while (!g_stop.load() && !wantExit) {
        HANDLE h = CreateFileW(cfg->queuePath.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER fsz{};
            if (GetFileSizeEx(h, &fsz)) {
                if (fsz.QuadPart < offset.QuadPart) {
                    offset.QuadPart = 0;
                    partial.clear();
                }
                if (fsz.QuadPart > offset.QuadPart) {
                    SetFilePointerEx(h, offset, nullptr, FILE_BEGIN);
                    LONGLONG toRead = std::min<LONGLONG>(fsz.QuadPart - offset.QuadPart, 65536);
                    std::string buf(static_cast<size_t>(toRead), '\0');
                    DWORD got = 0;
                    if (ReadFile(h, &buf[0], static_cast<DWORD>(toRead), &got, nullptr) && got > 0) {
                        offset.QuadPart += got;
                        buf.resize(got);
                        partial.append(buf);
                        size_t start = 0;
                        while (true) {
                            size_t nl = partial.find('\n', start);
                            if (nl == std::string::npos) break;
                            dispatch_line(mixer, partial.substr(start, nl - start), wantExit);
                            start = nl + 1;
                            if (wantExit) break;
                        }
                        if (start > 0) partial.erase(0, start);
                    }
                }
            }
            CloseHandle(h);
        }
        if (!wantExit) Sleep(4);
    }

    mixer.shutdown();
    DeleteFileW(cfg->queuePath.c_str());
    DeleteFileW(cfg->readyPath.c_str());
    delete cfg;
    return 0;
}

std::wstring get_self_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(g_module, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (n == 0) return L"";
    std::wstring full(buf, n);
    size_t slash = full.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"" : full.substr(0, slash);
}

std::wstring read_launch_queue_path() {
    wchar_t tempDir[MAX_PATH * 2]{};
    DWORD n = GetTempPathW(static_cast<DWORD>(sizeof(tempDir) / sizeof(tempDir[0])), tempDir);
    if (n == 0) return L"";
    std::wstring ptrFile = std::wstring(tempDir) + L"PBZ-JGB-Audio-Launch.txt";
    std::vector<uint8_t> raw;
    if (!read_file_bytes(ptrFile, raw)) return L"";
    DeleteFileW(ptrFile.c_str());
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    if (s.empty()) return L"";
    return utf8_to_wide(s);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID /*lpvReserved*/) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_module = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_stop.store(true);
    }
    return TRUE;
}

// Exported ABI-independent Lua 5.4 C entry point (touches zero lua_State* symbols, returns 0).
extern "C" __declspec(dllexport) int __cdecl jgb_audio_start(void* /*L*/) {
    if (g_started.exchange(1) != 0) {
        return 0;
    }
    std::wstring queuePath = read_launch_queue_path();
    std::wstring selfDir = get_self_dir();
    if (queuePath.empty() || selfDir.empty()) {
        g_started.store(0);
        return 0;
    }
    std::wstring audioDir = selfDir + L"\\audio";
    std::wstring seeThroughPath = selfDir + L"\\seethrough.wav";
    std::wstring readyPath = queuePath + L".ready";

    auto* cfg = new WorkerConfig{audioDir, seeThroughPath, queuePath, readyPath};
    // Write early launch ack so Lua knows native DLL took ownership synchronously (worker updates with loaded count).
    write_small_file(readyPath, "STARTING\n");

    HANDLE th = CreateThread(nullptr, 0, &worker_thread_proc, cfg, 0, nullptr);
    if (!th) {
        DeleteFileW(readyPath.c_str());
        delete cfg;
        g_started.store(0);
        return 0;
    }
    CloseHandle(th);
    return 0;
}
