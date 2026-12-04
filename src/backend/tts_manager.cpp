#include "tts_manager.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

size_t escrever_arquivo_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::ofstream*>(userdata);
    const size_t total = size * nmemb;
    out->write(static_cast<const char*>(ptr), static_cast<std::streamsize>(total));
    return out->good() ? total : 0;
}

bool arquivo_valido(const std::string& caminho) {
    struct stat st {};
    return (::stat(caminho.c_str(), &st) == 0) && (st.st_size > 44);
}

std::string gerar_nome_cache(const std::string& cache_dir, const std::string& texto) {
    std::string nome = texto;
    std::transform(nome.begin(), nome.end(), nome.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    for (char& c : nome) {
        if (!std::isalnum(static_cast<unsigned char>(c))) {
            c = '_';
        }
    }
    if (nome.size() > 30) {
        nome.resize(30);
    }
    return cache_dir + "/" + nome + ".wav";
}

bool tocar_wav_aplay(const std::string& caminho_wav) {
    const std::string cmd = "aplay -q \"" + caminho_wav + "\"";
    return std::system(cmd.c_str()) == 0;
}

}  // namespace

ConfigTtsLocal tts_config_do_ambiente() {
    ConfigTtsLocal cfg;
    if (const char* u = std::getenv("TTS_LOCAL_URL")) {
        if (*u) cfg.url = u;
    }
    if (const char* d = std::getenv("TTS_CACHE_DIR")) {
        if (*d) cfg.cache_dir = d;
    }
    return cfg;
}

bool gerar_audio_tts_local(const std::string& texto,
                           const std::string& caminho_wav,
                           const ConfigTtsLocal& cfg) {
    if (texto.empty() || caminho_wav.empty()) return false;

    std::error_code ec;
    const fs::path destino(caminho_wav);
    if (destino.has_parent_path()) {
        fs::create_directories(destino.parent_path(), ec);
    }
    const fs::path temporario = fs::path(caminho_wav + ".tmp");

    static const CURLcode curl_init_ok = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl_init_ok != CURLE_OK) {
        std::cerr << "[TTS Local] Falha no curl_global_init\n";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::cerr << "[TTS Local] Falha no curl_easy_init\n";
        return false;
    }

    std::ofstream ofs(temporario, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        curl_easy_cleanup(curl);
        std::cerr << "[TTS Local] Não foi possível abrir arquivo temporário: " << temporario << "\n";
        return false;
    }

    const json body = {{"texto", texto}};
    const std::string payload = body.dump();

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, cfg.url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, cfg.connect_timeout_s);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, cfg.timeout_s);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, escrever_arquivo_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ofs);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    const CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    ofs.close();
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        fs::remove(temporario, ec);
        std::cerr << "[TTS Local] Erro cURL: " << curl_easy_strerror(res) << "\n";
        return false;
    }

    if (http_code != 200 || !arquivo_valido(temporario.string())) {
        fs::remove(temporario, ec);
        std::cerr << "[TTS Local] Falha na síntese (HTTP " << http_code << ")\n";
        return false;
    }

    fs::rename(temporario, destino, ec);
    if (ec) {
        fs::remove(temporario, ec);
        std::cerr << "[TTS Local] Falha ao mover WAV para destino: " << ec.message() << "\n";
        return false;
    }
    return true;
}

bool sintetizar_e_falar(const std::string& texto,
                        bool usar_cache,
                        const ConfigTtsLocal& cfg) {
    std::error_code ec;
    fs::create_directories(cfg.cache_dir, ec);

    const std::string caminho_cache = gerar_nome_cache(cfg.cache_dir, texto);

    if (usar_cache && arquivo_valido(caminho_cache)) {
        std::cout << "[Cache Hit]: Tocando áudio estático para: \"" << texto << "\"\n";
        return tocar_wav_aplay(caminho_cache);
    }

    std::cout << "[TTS Remoto]: Solicitando síntese em " << cfg.url << "...\n";
    if (!gerar_audio_tts_local(texto, caminho_cache, cfg)) {
        std::cerr << "[Erro]: Falha ao obter áudio do servidor TTS local.\n";
        return false;
    }

    return tocar_wav_aplay(caminho_cache);
}

#ifndef TTS_AS_LIB
int main() {
    const ConfigTtsLocal cfg = tts_config_do_ambiente();

    std::cout << "\n--- Teste 1: Frases Fixas (Com Cache) ---\n";
    sintetizar_e_falar("Lâmpada ligada.", true, cfg);
    sintetizar_e_falar("Lâmpada ligada.", true, cfg);

    std::cout << "\n--- Teste 2: Resposta Dinâmica ---\n";
    sintetizar_e_falar("Adicionei leite e pão na sua lista de compras com sucesso.", false, cfg);
    return 0;
}
#endif
