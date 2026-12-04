#pragma once

#include <string>

struct ConfigTtsLocal {
    std::string url = "http://127.0.0.1:8891/tts";
    std::string cache_dir = "./audio_cache";
    long connect_timeout_s = 2;
    long timeout_s = 12;
};

ConfigTtsLocal tts_config_do_ambiente();

// Baixa o WAV do servidor TTS local e grava em caminho_wav (via arquivo temporário + rename).
bool gerar_audio_tts_local(const std::string& texto,
                           const std::string& caminho_wav,
                           const ConfigTtsLocal& cfg = {});

// Usa o cache local se disponível; caso contrário, solicita ao servidor TTS local e reproduz com aplay.
bool sintetizar_e_falar(const std::string& texto,
                        bool usar_cache = true,
                        const ConfigTtsLocal& cfg = {});
