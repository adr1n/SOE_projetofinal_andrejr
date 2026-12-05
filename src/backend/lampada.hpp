// lampada.hpp: controle local de lâmpada Tuya/Tramontina (protocolo 3.5), em C++ puro, sem Python.
//
// Fala direto com a lâmpada na rede local (TCP 6668): handshake de sessão, AES-128-GCM e
// comandos de ligar, desligar, branco, cor e brilho. Também acha o IP da lâmpada por UDP.
//
// Dependências: OpenSSL (libcrypto) e nlohmann/json (somente header).
//
// Variáveis de ambiente lidas por lampada_config_do_ambiente():
//   LAMPADA_ID    Device ID da lâmpada          (obrigatória)
//   LAMPADA_KEY   Local Key, 16 caracteres      (obrigatória)
//   LAMPADA_IP    IP da lâmpada                 (opcional: vazio = descobrir pela rede)
//   LAMPADA_PORT  porta TCP                     (opcional, padrão 6668)
//   LAMPADA_DEBUG 1 = despeja os quadros em hexa no stderr
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ConfigLampada {
    std::string id;                 // Device ID
    std::string chave;              // Local Key (16 caracteres ASCII)
    std::string ip;                 // vazio = descobrir por UDP (e guardar aqui)
    uint16_t porta = 6668;
    int timeout_s = 3;              // tempo máximo de cada etapa (conexão, resposta)
    int timeout_descoberta_s = 8;   // tempo máximo da busca por UDP
    bool depurar = false;           // hexdump dos quadros no stderr

    // Preenchido pela biblioteca: true se 'ip' veio da descoberta por UDP. Nesse caso, se a
    // conexão falhar (o roteador/hotspot trocou o IP), o IP é descoberto de novo uma vez.
    bool ip_automatico = false;

    // Ajustes da descoberta por UDP. Só mudam em testes.
    uint16_t udp_requisicao = 7000;                   // porta que recebe o pedido de anúncio
    std::vector<uint16_t> udp_escuta = {6667, 7000};  // portas onde a lâmpada anuncia
    std::string broadcast_extra;                      // endereço extra para o pedido
};

struct ResultadoLampada {
    bool ok = false;
    std::string erro;       // motivo da falha (vazio se ok)
    std::string resposta;   // JSON devolvido pela lâmpada, quando houver
};

// Lê LAMPADA_ID, LAMPADA_KEY, LAMPADA_IP, LAMPADA_PORT e LAMPADA_DEBUG. Nunca lança exceção.
ConfigLampada lampada_config_do_ambiente();

// true se id e chave estão preenchidos e a chave tem 16 caracteres.
bool lampada_config_valida(const ConfigLampada& cfg, std::string* motivo = nullptr);

// --- Ações -------------------------------------------------------------------------------
// Todas recebem 'cfg' por referência: se cfg.ip estiver vazio, o IP é descoberto na primeira
// chamada e guardado em cfg.ip, então as chamadas seguintes já conectam direto. Nenhuma lança
// exceção: a falha vem em ResultadoLampada.

ResultadoLampada lampada_ligar(ConfigLampada& cfg);
ResultadoLampada lampada_desligar(ConfigLampada& cfg);

// Modo branco. brilho_pct: 1 a 100. temp_pct: 0 (quente) a 100 (frio).
ResultadoLampada lampada_branco(ConfigLampada& cfg, int brilho_pct = 100, int temp_pct = 50);

// Modo cor. h: 0 a 360 graus; s e v: 0 a 100 por cento.
ResultadoLampada lampada_cor_hsv(ConfigLampada& cfg, int h_graus, int s_pct, int v_pct);

// Modo cor a partir de RGB (0 a 255 cada).
ResultadoLampada lampada_cor_rgb(ConfigLampada& cfg, int r, int g, int b);

// Por nome ("azul", "vermelho", ..., "branco", "branco quente", "branco frio") ou "#RRGGBB".
// A lista de nomes aceitos está em lampada_nomes_de_cores().
ResultadoLampada lampada_cor_nome(ConfigLampada& cfg, const std::string& nome);

// Brilho do modo branco, 1 a 100 por cento.
ResultadoLampada lampada_brilho(ConfigLampada& cfg, int pct);

// Consulta os DPs atuais; o JSON vem em resposta.
ResultadoLampada lampada_status(ConfigLampada& cfg);

// Procura a lâmpada (pelo cfg.id) na rede local por UDP. Devolve o IP, ou "" se não achar
// (nesse caso 'erro' recebe o motivo).
std::string lampada_descobrir_ip(const ConfigLampada& cfg, std::string* erro = nullptr);

// Nomes de cor aceitos por lampada_cor_nome(), em minúsculas.
std::vector<std::string> lampada_nomes_de_cores();
