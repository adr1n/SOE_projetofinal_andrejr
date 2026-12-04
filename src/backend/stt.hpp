#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

struct ErroAudio : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct ErroAPI : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct ConfigSTT {
    int dispositivo = -1;
    int taxa = 16000;
    std::string modelo = "whisper-large-v3";
    std::string idioma = "pt";
    std::string url = "https://api.groq.com/openai/v1/audio/transcriptions";
    int timeout_s = 15;

    // Parâmetros do VAD (Detecção de Fim de Fala)
    double limiar_rms = 250.0;        // Limiar de energia para considerar voz
    double duracao_maxima_s = 15.0;   // Limite máximo do prompt
    double silencio_fim_s = 1.3;      // Tempo de silêncio após fala para encerrar
    double timeout_inicial_s = 4.0;   // Tempo máximo aguardando início da fala
    double pre_buffer_s = 0.3;        // Pré-buffer para não cortar a 1ª sílaba
};

std::vector<int16_t> gravar_audio(const ConfigSTT& cfg, double duracao_s);
std::vector<int16_t> gravar_audio_ate_silencio(const ConfigSTT& cfg);
double rms(const std::vector<int16_t>& pcm);
std::vector<uint8_t> montar_wav(const std::vector<int16_t>& pcm, int taxa);
std::string transcrever(const ConfigSTT& cfg, const std::string& chave, const std::vector<uint8_t>& wav);
void listar_dispositivos();
