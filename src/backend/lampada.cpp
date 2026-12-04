// lampada.cpp: controle local de lâmpada Tuya/Tramontina (protocolo 3.5), em C++ puro.
//
// Resumo do protocolo 3.5 (porta TCP 6668), conforme a implementação de referência (tinytuya):
//
//  Quadro (prefixo 0x6699):
//    [prefixo 4B = 00 00 66 99][reservado 2B = 0][seq 4B][cmd 4B][tamanho 4B]   <- cabeçalho, 18 bytes
//    [IV 12B][dados cifrados][tag GCM 16B][sufixo 4B = 00 00 99 66]
//    tamanho = 12 + dados + 16 (NÃO inclui o sufixo). AAD do GCM = cabeçalho sem o prefixo (14 bytes).
//    Quadros que vêm da lâmpada trazem 4 bytes de "retcode" no início do texto claro.
//
//  Sessão:
//    1) cliente -> cmd 3: nonce_local (16B), cifrado com a LOCAL_KEY
//    2) lâmpada -> cmd 4: nonce_remoto (16B) + HMAC-SHA256(LOCAL_KEY, nonce_local) (32B)
//    3) cliente verifica o HMAC e envia cmd 5: HMAC-SHA256(LOCAL_KEY, nonce_remoto)
//    4) chave de sessão = AES-128-GCM(LOCAL_KEY, iv = nonce_local[0..12), claro = nonce_local XOR nonce_remoto),
//       só os 16 primeiros bytes do cifrado (sem a tag)
//
//  Comandos (cifrados com a chave de sessão):
//    cmd 0x0D (CONTROL_NEW): "3.5" + 12 bytes zero + {"protocol":5,"t":<epoch>,"data":{"dps":{...}}}
//    cmd 0x10 (DP_QUERY_NEW): {}
//
//  DPs desta lâmpada: 20 liga/desliga (bool) | 21 modo ("white"/"colour") | 22 brilho 10..1000
//    | 23 temperatura 0 (quente)..1000 (frio) | 24 cor HSV em hexa "hhhhssssvvvv" (h 0..360, s/v 0..1000)

#include "lampada.hpp"

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <utility>

namespace {

using json = nlohmann::ordered_json;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t PREFIXO = 0x00006699;
constexpr uint32_t SUFIXO = 0x00009966;
constexpr size_t TAM_CAB = 18, TAM_IV = 12, TAM_TAG = 16;

constexpr uint32_t CMD_NEG_INICIO = 0x03;
constexpr uint32_t CMD_NEG_RESP = 0x04;
constexpr uint32_t CMD_NEG_FIM = 0x05;
constexpr uint32_t CMD_CONTROLE = 0x0D;   // CONTROL_NEW
constexpr uint32_t CMD_CONSULTA = 0x10;   // DP_QUERY_NEW
constexpr uint32_t CMD_REQ_DEVINFO = 0x25;

std::string trim(const std::string& s) {
    const char* esp = " \t\r\n";
    const size_t a = s.find_first_not_of(esp);
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(esp) - a + 1);
}

std::string env(const char* nome) {
    const char* v = std::getenv(nome);
    return v ? trim(v) : "";
}

std::string str_campo(const json& j, const char* chave) {
    auto it = j.find(chave);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : "";
}

void hexdump(const char* rotulo, const Bytes& b) {
    std::cerr << "[lampada] " << rotulo << " (" << b.size() << " bytes): ";
    char tmp[4];
    for (uint8_t x : b) {
        std::snprintf(tmp, sizeof tmp, "%02x", x);
        std::cerr << tmp;
    }
    std::cerr << "\n";
}

struct Fd {
    int fd = -1;
    Fd() = default;
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
};

// ---------------------------------------------------------------------------------------------
// Criptografia
// ---------------------------------------------------------------------------------------------

struct CtxGuarda {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    ~CtxGuarda() { EVP_CIPHER_CTX_free(c); }
};

bool gcm_cifrar(const Bytes& chave, const uint8_t* iv, const uint8_t* aad, size_t aad_len,
                const uint8_t* claro, size_t n, Bytes& cifrado, uint8_t tag[16]) {
    if (chave.size() != 16) return false;
    CtxGuarda g;
    if (!g.c) return false;
    Bytes buf(n + 16);
    int len = 0, total = 0;
    if (EVP_EncryptInit_ex(g.c, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1) return false;
    if (EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(TAM_IV), nullptr) != 1) return false;
    if (EVP_EncryptInit_ex(g.c, nullptr, nullptr, chave.data(), iv) != 1) return false;
    if (aad_len && EVP_EncryptUpdate(g.c, nullptr, &len, aad, static_cast<int>(aad_len)) != 1) return false;
    if (n) {
        if (EVP_EncryptUpdate(g.c, buf.data(), &len, claro, static_cast<int>(n)) != 1) return false;
        total = len;
    }
    if (EVP_EncryptFinal_ex(g.c, buf.data() + total, &len) != 1) return false;
    total += len;
    if (EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_GET_TAG, static_cast<int>(TAM_TAG), tag) != 1) return false;
    cifrado.assign(buf.begin(), buf.begin() + total);
    return true;
}

bool gcm_decifrar(const Bytes& chave, const uint8_t* iv, const uint8_t* aad, size_t aad_len,
                  const uint8_t* cifrado, size_t n, const uint8_t* tag, Bytes& claro) {
    if (chave.size() != 16) return false;
    CtxGuarda g;
    if (!g.c) return false;
    Bytes buf(n + 16);
    int len = 0, total = 0;
    uint8_t tag_copia[16];
    std::memcpy(tag_copia, tag, 16);
    if (EVP_DecryptInit_ex(g.c, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1) return false;
    if (EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(TAM_IV), nullptr) != 1) return false;
    if (EVP_DecryptInit_ex(g.c, nullptr, nullptr, chave.data(), iv) != 1) return false;
    if (aad_len && EVP_DecryptUpdate(g.c, nullptr, &len, aad, static_cast<int>(aad_len)) != 1) return false;
    if (n) {
        if (EVP_DecryptUpdate(g.c, buf.data(), &len, cifrado, static_cast<int>(n)) != 1) return false;
        total = len;
    }
    if (EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_TAG, static_cast<int>(TAM_TAG), tag_copia) != 1) return false;
    if (EVP_DecryptFinal_ex(g.c, buf.data() + total, &len) <= 0) return false;   // tag não confere
    total += len;
    claro.assign(buf.begin(), buf.begin() + total);
    return true;
}

Bytes hmac_sha256(const Bytes& chave, const Bytes& dados) {
    Bytes out(32);
    unsigned int n = 0;
    HMAC(EVP_sha256(), chave.data(), static_cast<int>(chave.size()), dados.data(), dados.size(),
         out.data(), &n);
    return out;
}

// Chave fixa dos anúncios UDP da Tuya: MD5("yGAdlopoPVldABfn")
const Bytes& chave_udp() {
    static const Bytes k = [] {
        Bytes out(16);
        unsigned int n = 0;
        const char* s = "yGAdlopoPVldABfn";
        EVP_Digest(s, std::strlen(s), out.data(), &n, EVP_md5(), nullptr);
        return out;
    }();
    return k;
}

// ---------------------------------------------------------------------------------------------
// Quadros 0x6699
// ---------------------------------------------------------------------------------------------

void put32(Bytes& v, uint32_t x) {
    for (int i = 3; i >= 0; i--) v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
}
uint32_t get32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

struct Quadro {
    uint32_t seq = 0, cmd = 0, retcode = 0;
    Bytes dados;
};

Bytes montar_quadro(const Bytes& chave, uint32_t seq, uint32_t cmd, const Bytes& claro) {
    uint8_t iv[TAM_IV];
    if (RAND_bytes(iv, static_cast<int>(TAM_IV)) != 1) return {};

    Bytes q;
    put32(q, PREFIXO);
    q.push_back(0);
    q.push_back(0);   // campo reservado
    put32(q, seq);
    put32(q, cmd);
    put32(q, static_cast<uint32_t>(TAM_IV + claro.size() + TAM_TAG));

    Bytes cifrado;
    uint8_t tag[TAM_TAG];
    if (!gcm_cifrar(chave, iv, q.data() + 4, q.size() - 4, claro.data(), claro.size(), cifrado, tag))
        return {};
    q.insert(q.end(), iv, iv + TAM_IV);
    q.insert(q.end(), cifrado.begin(), cifrado.end());
    q.insert(q.end(), tag, tag + TAM_TAG);
    put32(q, SUFIXO);
    return q;
}

// 'buf' = quadro completo (cabeçalho + corpo + sufixo). Verifica a tag e separa o retcode.
bool decifrar_quadro(const Bytes& buf, const Bytes& chave, Quadro& q, std::string& erro) {
    if (buf.size() < TAM_CAB + TAM_IV + TAM_TAG + 4) { erro = "quadro curto demais"; return false; }
    if (get32(buf.data()) != PREFIXO) { erro = "prefixo inválido"; return false; }
    q.seq = get32(&buf[6]);
    q.cmd = get32(&buf[10]);
    const uint32_t comp = get32(&buf[14]);
    if (comp < TAM_IV + TAM_TAG || buf.size() < TAM_CAB + size_t(comp) + 4) {
        erro = "tamanho do quadro inconsistente";
        return false;
    }
    if (get32(&buf[TAM_CAB + comp]) != SUFIXO) { erro = "sufixo inválido"; return false; }

    const uint8_t* iv = &buf[TAM_CAB];
    const uint8_t* cifrado = iv + TAM_IV;
    const size_t n = comp - TAM_IV - TAM_TAG;
    const uint8_t* tag = cifrado + n;

    Bytes claro;
    if (!gcm_decifrar(chave, iv, &buf[4], TAM_CAB - 4, cifrado, n, tag, claro)) {
        erro = "falha na autenticação do quadro (chave incorreta?)";
        return false;
    }
    if (!claro.empty() && claro[0] == '{') {            // sem retcode
        q.retcode = 0;
        q.dados = claro;
    } else if (claro.size() >= 4) {                     // retcode + dados
        q.retcode = get32(claro.data());
        q.dados.assign(claro.begin() + 4, claro.end());
    } else {
        q.retcode = 0;
        q.dados = claro;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Rede (TCP)
// ---------------------------------------------------------------------------------------------

bool receber_exato(int fd, uint8_t* p, size_t n) {
    size_t got = 0;
    while (got < n) {
        const ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r > 0) got += static_cast<size_t>(r);
        else if (r < 0 && errno == EINTR) continue;
        else return false;   // 0 = conexão fechada; <0 = erro ou tempo esgotado
    }
    return true;
}

bool enviar_tudo(int fd, const Bytes& b) {
    size_t sent = 0;
    while (sent < b.size()) {
        const ssize_t r = ::send(fd, b.data() + sent, b.size() - sent, MSG_NOSIGNAL);
        if (r > 0) sent += static_cast<size_t>(r);
        else if (r < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

bool ler_quadro(int fd, const Bytes& chave, Quadro& q, std::string& erro, bool dbg) {
    Bytes buf(TAM_CAB);
    if (!receber_exato(fd, buf.data(), TAM_CAB)) {
        erro = "sem resposta (tempo esgotado ou conexão fechada)";
        return false;
    }
    if (get32(buf.data()) != PREFIXO) {
        erro = "resposta em formato desconhecido (a lâmpada usa mesmo o protocolo 3.5?)";
        return false;
    }
    const uint32_t comp = get32(&buf[14]);
    if (comp > 4096) { erro = "quadro grande demais"; return false; }
    buf.resize(TAM_CAB + comp + 4);
    if (!receber_exato(fd, buf.data() + TAM_CAB, comp + 4)) { erro = "quadro incompleto"; return false; }
    if (dbg) hexdump("<-", buf);
    return decifrar_quadro(buf, chave, q, erro);
}

int conectar(const std::string& ip, uint16_t porta, int timeout_s, std::string& erro) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { erro = std::string("socket: ") + std::strerror(errno); return -1; }

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(porta);
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) {
        erro = "IP inválido: " + ip;
        ::close(fd);
        return -1;
    }

    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    if (r < 0 && errno != EINPROGRESS) {
        erro = "falha ao conectar em " + ip + ":" + std::to_string(porta) + ": " + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    if (r < 0) {
        pollfd p{fd, POLLOUT, 0};
        if (::poll(&p, 1, timeout_s * 1000) <= 0) {
            erro = "tempo esgotado ao conectar em " + ip + ":" + std::to_string(porta);
            ::close(fd);
            return -1;
        }
        int se = 0;
        socklen_t sl = sizeof se;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &se, &sl);
        if (se != 0) {
            erro = "falha ao conectar em " + ip + ":" + std::to_string(porta) + ": " + std::strerror(se);
            ::close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);   // volta a bloqueante, com timeouts de envio/recebimento
    timeval tv{};
    tv.tv_sec = timeout_s;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    const int um = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &um, sizeof um);
    return fd;
}

// ---------------------------------------------------------------------------------------------
// Sessão e comandos
// ---------------------------------------------------------------------------------------------

bool negociar(int fd, const Bytes& chave_real, uint32_t& seq, Bytes& chave_sessao, std::string& erro,
              bool dbg) {
    Bytes nonce_local(16);
    if (RAND_bytes(nonce_local.data(), 16) != 1) { erro = "RAND_bytes falhou"; return false; }

    const Bytes q1 = montar_quadro(chave_real, seq++, CMD_NEG_INICIO, nonce_local);
    if (q1.empty() || !enviar_tudo(fd, q1)) { erro = "handshake: falha ao enviar o início"; return false; }
    if (dbg) hexdump("->", q1);

    Quadro r;
    for (int i = 0; i < 4; i++) {
        std::string e;
        if (!ler_quadro(fd, chave_real, r, e, dbg)) {
            erro = "handshake: " + e +
                   " (confira LAMPADA_KEY, LAMPADA_ID e se a lâmpada fala o protocolo 3.5)";
            return false;
        }
        if (r.cmd == CMD_NEG_RESP) break;
    }
    if (r.cmd != CMD_NEG_RESP || r.dados.size() < 48) {
        erro = "handshake: resposta inesperada da lâmpada";
        return false;
    }

    const Bytes nonce_remoto(r.dados.begin(), r.dados.begin() + 16);
    const Bytes hmac_esperado = hmac_sha256(chave_real, nonce_local);
    if (CRYPTO_memcmp(hmac_esperado.data(), r.dados.data() + 16, 32) != 0) {
        erro = "handshake: HMAC não confere (LAMPADA_KEY incorreta?)";
        return false;
    }

    const Bytes q3 = montar_quadro(chave_real, seq++, CMD_NEG_FIM, hmac_sha256(chave_real, nonce_remoto));
    if (q3.empty() || !enviar_tudo(fd, q3)) { erro = "handshake: falha ao enviar a conclusão"; return false; }
    if (dbg) hexdump("->", q3);

    Bytes misto(16);
    for (size_t i = 0; i < 16; i++) misto[i] = nonce_local[i] ^ nonce_remoto[i];
    Bytes cifrado;
    uint8_t tag[TAM_TAG];
    if (!gcm_cifrar(chave_real, nonce_local.data(), nullptr, 0, misto.data(), misto.size(), cifrado, tag) ||
        cifrado.size() != 16) {
        erro = "handshake: falha ao derivar a chave de sessão";
        return false;
    }
    chave_sessao = cifrado;
    return true;
}

struct Conversa {
    bool ok = false;
    bool falha_conexao = false;   // não conseguiu nem abrir o TCP (IP provavelmente mudou)
    std::string erro;
    std::string resposta;
};

Conversa conversar(const ConfigLampada& cfg, const std::string& ip, uint32_t cmd, const Bytes& claro,
                   uint32_t cmd_ack) {
    Conversa c;
    std::string erro;
    Fd s;
    s.fd = conectar(ip, cfg.porta, cfg.timeout_s, erro);
    if (s.fd < 0) {
        c.falha_conexao = true;
        c.erro = erro;
        return c;
    }

    const Bytes chave_real(cfg.chave.begin(), cfg.chave.end());
    uint32_t seq = 1;
    Bytes chave_sessao;
    if (!negociar(s.fd, chave_real, seq, chave_sessao, erro, cfg.depurar)) {
        c.erro = erro;
        return c;
    }

    const Bytes q = montar_quadro(chave_sessao, seq++, cmd, claro);
    if (q.empty() || !enviar_tudo(s.fd, q)) {
        c.erro = "falha ao enviar o comando";
        return c;
    }
    if (cfg.depurar) hexdump("->", q);

    // Espera a confirmação. Relatórios de status (cmd 8) podem chegar antes dela.
    for (int i = 0; i < 8; i++) {
        Quadro r;
        if (!ler_quadro(s.fd, chave_sessao, r, erro, cfg.depurar)) {
            c.erro = "sem confirmação da lâmpada: " + erro;
            return c;
        }
        if (r.cmd != cmd_ack) continue;
        if (r.retcode != 0) {
            c.erro = "a lâmpada recusou o comando (retcode " + std::to_string(r.retcode) + ")";
            return c;
        }
        c.ok = true;
        c.resposta.assign(r.dados.begin(), r.dados.end());
        return c;
    }
    c.erro = "sem confirmação da lâmpada";
    return c;
}

ResultadoLampada executar(ConfigLampada& cfg, uint32_t cmd, const Bytes& claro, uint32_t cmd_ack) {
    ResultadoLampada res;
    std::string motivo;
    if (!lampada_config_valida(cfg, &motivo)) {
        res.erro = motivo;
        return res;
    }

    bool acabou_de_descobrir = false;
    for (int tentativa = 0; tentativa < 2; tentativa++) {
        if (cfg.ip.empty()) {
            std::string e;
            cfg.ip = lampada_descobrir_ip(cfg, &e);
            if (cfg.ip.empty()) {
                res.erro = "lâmpada não encontrada na rede: " + e;
                return res;
            }
            cfg.ip_automatico = true;
            acabou_de_descobrir = true;
        }
        const Conversa c = conversar(cfg, cfg.ip, cmd, claro, cmd_ack);
        if (c.ok) {
            res.ok = true;
            res.resposta = c.resposta;
            return res;
        }
        // O IP guardado de uma descoberta anterior pode estar velho (hotspot/roteador trocou).
        if (c.falha_conexao && cfg.ip_automatico && !acabou_de_descobrir) {
            cfg.ip.clear();
            continue;
        }
        res.erro = c.erro;
        return res;
    }
    return res;
}

Bytes payload_controle(const json& dps) {
    json data = json::object();
    data["dps"] = dps;
    json j = json::object();
    j["protocol"] = 5;
    j["t"] = static_cast<long long>(std::time(nullptr));
    j["data"] = data;
    const std::string s = j.dump();   // compacto, sem espaços (a lâmpada não responde com espaços)

    Bytes b = {'3', '.', '5'};
    b.insert(b.end(), 12, 0);          // cabeçalho de versão: "3.5" + 12 bytes zero
    b.insert(b.end(), s.begin(), s.end());
    return b;
}

ResultadoLampada controlar(ConfigLampada& cfg, const json& dps) {
    return executar(cfg, CMD_CONTROLE, payload_controle(dps), CMD_CONTROLE);
}

int limitar(int v, int lo, int hi) { return std::max(lo, std::min(hi, v)); }

std::string hsv_hex(int h, int s1000, int v1000) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%04x%04x%04x", limitar(h, 0, 360), limitar(s1000, 0, 1000),
                  limitar(v1000, 0, 1000));
    return buf;
}

ResultadoLampada cor_hsv_1000(ConfigLampada& cfg, int h, int s1000, int v1000) {
    json dps = json::object();
    dps["20"] = true;
    dps["21"] = "colour";
    dps["24"] = hsv_hex(h, s1000, v1000);
    return controlar(cfg, dps);
}

void rgb_para_hsv(int r, int g, int b, int& h, int& s1000, int& v1000) {
    const float rf = limitar(r, 0, 255) / 255.f, gf = limitar(g, 0, 255) / 255.f,
                bf = limitar(b, 0, 255) / 255.f;
    const float mx = std::max({rf, gf, bf}), mn = std::min({rf, gf, bf}), d = mx - mn;
    float hh = 0.f;
    if (d > 0.f) {
        if (mx == rf)      hh = 60.f * std::fmod((gf - bf) / d, 6.f);
        else if (mx == gf) hh = 60.f * ((bf - rf) / d + 2.f);
        else               hh = 60.f * ((rf - gf) / d + 4.f);
        if (hh < 0.f) hh += 360.f;
    }
    h = static_cast<int>(std::lround(hh)) % 361;
    s1000 = mx == 0.f ? 0 : static_cast<int>(std::lround(d / mx * 1000.f));
    v1000 = static_cast<int>(std::lround(mx * 1000.f));
}

struct CorNome {
    const char* nome;
    int h, s_pct, v_pct;
};
const CorNome CORES[] = {
    {"vermelho", 0, 100, 100}, {"laranja", 30, 100, 100}, {"amarelo", 60, 100, 100},
    {"verde", 120, 100, 100},  {"ciano", 180, 100, 100},  {"azul", 240, 100, 100},
    {"roxo", 280, 100, 100},   {"magenta", 300, 100, 100}, {"rosa", 330, 60, 100},
};

std::string normalizar_nome(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '_' || c == '-') c = ' ';
        o += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    o = trim(o);
    std::string r;   // colapsa espaços repetidos
    for (char c : o)
        if (!(c == ' ' && !r.empty() && r.back() == ' ')) r += c;
    return r;
}

// ---------------------------------------------------------------------------------------------
// Descoberta por UDP
// ---------------------------------------------------------------------------------------------

struct VariosFds {
    std::vector<int> v;
    ~VariosFds() {
        for (int f : v) ::close(f);
    }
};

}  // namespace

// =============================================================================================
// API pública
// =============================================================================================

ConfigLampada lampada_config_do_ambiente() {
    ConfigLampada c;
    c.id = env("LAMPADA_ID");
    c.chave = env("LAMPADA_KEY");
    c.ip = env("LAMPADA_IP");
    c.ip_automatico = false;
    const std::string porta = env("LAMPADA_PORT");
    if (!porta.empty()) {
        const long p = std::strtol(porta.c_str(), nullptr, 10);
        if (p > 0 && p < 65536) c.porta = static_cast<uint16_t>(p);
    }
    c.depurar = env("LAMPADA_DEBUG") == "1";
    return c;
}

bool lampada_config_valida(const ConfigLampada& cfg, std::string* motivo) {
    auto falha = [&](const char* m) {
        if (motivo) *motivo = m;
        return false;
    };
    if (cfg.id.empty()) return falha("LAMPADA_ID não definido");
    if (cfg.chave.empty()) return falha("LAMPADA_KEY não definida");
    if (cfg.chave.size() != 16) return falha("LAMPADA_KEY deve ter exatamente 16 caracteres");
    return true;
}

ResultadoLampada lampada_ligar(ConfigLampada& cfg) {
    json dps = json::object();
    dps["20"] = true;
    return controlar(cfg, dps);
}

ResultadoLampada lampada_desligar(ConfigLampada& cfg) {
    json dps = json::object();
    dps["20"] = false;
    return controlar(cfg, dps);
}

ResultadoLampada lampada_branco(ConfigLampada& cfg, int brilho_pct, int temp_pct) {
    json dps = json::object();
    dps["20"] = true;
    dps["21"] = "white";
    dps["22"] = limitar(brilho_pct, 1, 100) * 10;   // 10..1000
    dps["23"] = limitar(temp_pct, 0, 100) * 10;     // 0..1000
    return controlar(cfg, dps);
}

ResultadoLampada lampada_cor_hsv(ConfigLampada& cfg, int h_graus, int s_pct, int v_pct) {
    return cor_hsv_1000(cfg, h_graus, limitar(s_pct, 0, 100) * 10, limitar(v_pct, 0, 100) * 10);
}

ResultadoLampada lampada_cor_rgb(ConfigLampada& cfg, int r, int g, int b) {
    int h = 0, s = 0, v = 0;
    rgb_para_hsv(r, g, b, h, s, v);
    return cor_hsv_1000(cfg, h, s, v);
}

ResultadoLampada lampada_cor_nome(ConfigLampada& cfg, const std::string& nome) {
    const std::string n = normalizar_nome(nome);

    if (n == "branco") return lampada_branco(cfg, 100, 50);
    if (n == "branco quente") return lampada_branco(cfg, 100, 0);
    if (n == "branco frio") return lampada_branco(cfg, 100, 100);

    if (n.size() == 7 && n[0] == '#') {   // "#RRGGBB"
        char* fim = nullptr;
        const unsigned long v = std::strtoul(n.c_str() + 1, &fim, 16);
        if (fim && *fim == '\0')
            return lampada_cor_rgb(cfg, static_cast<int>((v >> 16) & 0xFF),
                                   static_cast<int>((v >> 8) & 0xFF), static_cast<int>(v & 0xFF));
    }
    for (const CorNome& c : CORES)
        if (n == c.nome) return lampada_cor_hsv(cfg, c.h, c.s_pct, c.v_pct);

    ResultadoLampada r;
    r.erro = "cor desconhecida: '" + nome + "'";
    return r;
}

ResultadoLampada lampada_brilho(ConfigLampada& cfg, int pct) {
    json dps = json::object();
    dps["22"] = limitar(pct, 1, 100) * 10;
    return controlar(cfg, dps);
}

ResultadoLampada lampada_status(ConfigLampada& cfg) {
    const std::string vazio = "{}";
    return executar(cfg, CMD_CONSULTA, Bytes(vazio.begin(), vazio.end()), CMD_CONSULTA);
}

std::vector<std::string> lampada_nomes_de_cores() {
    std::vector<std::string> v = {"branco", "branco quente", "branco frio"};
    for (const CorNome& c : CORES) v.push_back(c.nome);
    return v;
}

std::string lampada_descobrir_ip(const ConfigLampada& cfg, std::string* erro) {
    auto falha = [&](const std::string& m) {
        if (erro) *erro = m;
        return std::string();
    };
    if (cfg.id.empty()) return falha("LAMPADA_ID não definido");

    // Sockets que escutam os anúncios da lâmpada
    VariosFds escuta;
    for (uint16_t porta : cfg.udp_escuta) {
        const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) continue;
        const int um = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &um, sizeof um);
#ifdef SO_REUSEPORT
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &um, sizeof um);
#endif
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &um, sizeof um);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(porta);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            ::close(fd);
            continue;
        }
        escuta.v.push_back(fd);
    }
    if (escuta.v.empty()) return falha("não foi possível abrir as portas UDP de escuta");

    Fd envio;
    envio.fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (envio.fd < 0) return falha("socket UDP falhou");
    const int um = 1;
    setsockopt(envio.fd, SOL_SOCKET, SO_BROADCAST, &um, sizeof um);

    // Pedidos de anúncio: um por interface (broadcast da sub-rede) + 255.255.255.255
    struct Destino {
        std::string bcast, ip_local;
    };
    std::vector<Destino> destinos;
    ifaddrs* lista = nullptr;
    if (getifaddrs(&lista) == 0) {
        for (ifaddrs* a = lista; a; a = a->ifa_next) {
            if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_broadaddr) continue;
            if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK) || !(a->ifa_flags & IFF_BROADCAST))
                continue;
            char loc[INET_ADDRSTRLEN] = {0}, bc[INET_ADDRSTRLEN] = {0};
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr, loc, sizeof loc);
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ifa_broadaddr)->sin_addr, bc, sizeof bc);
            destinos.push_back({bc, loc});
        }
        freeifaddrs(lista);
    }
    destinos.push_back({"255.255.255.255", ""});
    if (!cfg.broadcast_extra.empty()) destinos.push_back({cfg.broadcast_extra, "127.0.0.1"});

    std::vector<std::pair<sockaddr_in, Bytes>> pedidos;
    for (const Destino& d : destinos) {
        json req = json::object();
        req["from"] = "app";
        req["ip"] = d.ip_local;
        const std::string s = req.dump();
        const Bytes q = montar_quadro(chave_udp(), 0, CMD_REQ_DEVINFO, Bytes(s.begin(), s.end()));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(cfg.udp_requisicao);
        if (q.empty() || inet_pton(AF_INET, d.bcast.c_str(), &a.sin_addr) != 1) continue;
        pedidos.emplace_back(a, q);
    }

    using Relogio = std::chrono::steady_clock;
    const auto fim = Relogio::now() + std::chrono::seconds(cfg.timeout_descoberta_s);
    auto proximo_envio = Relogio::now();

    std::vector<pollfd> pfds;
    for (int fd : escuta.v) pfds.push_back({fd, POLLIN, 0});

    while (Relogio::now() < fim) {
        if (Relogio::now() >= proximo_envio) {
            for (const auto& p : pedidos)
                ::sendto(envio.fd, p.second.data(), p.second.size(), 0,
                         reinterpret_cast<const sockaddr*>(&p.first), sizeof p.first);
            proximo_envio = Relogio::now() + std::chrono::seconds(2);
        }
        if (::poll(pfds.data(), pfds.size(), 200) <= 0) continue;

        for (pollfd& pf : pfds) {
            if (!(pf.revents & POLLIN)) continue;
            uint8_t dat[2048];
            sockaddr_in de{};
            socklen_t dl = sizeof de;
            const ssize_t n = ::recvfrom(pf.fd, dat, sizeof dat, 0, reinterpret_cast<sockaddr*>(&de), &dl);
            if (n < static_cast<ssize_t>(TAM_CAB)) continue;

            const Bytes buf(dat, dat + n);
            Quadro q;
            std::string e;
            if (get32(buf.data()) != PREFIXO || !decifrar_quadro(buf, chave_udp(), q, e)) continue;

            std::string txt(q.dados.begin(), q.dados.end());
            while (!txt.empty() && txt.back() == '\0') txt.pop_back();   // alguns anúncios vêm com NULs
            const json j = json::parse(txt, nullptr, false);
            if (!j.is_object()) continue;
            if (str_campo(j, "gwId") != cfg.id && str_campo(j, "id") != cfg.id) continue;

            std::string ip = str_campo(j, "ip");
            if (ip.empty()) {
                char tmp[INET_ADDRSTRLEN] = {0};
                inet_ntop(AF_INET, &de.sin_addr, tmp, sizeof tmp);
                ip = tmp;
            }
            return ip;
        }
    }
    return falha("nenhum anúncio da lâmpada em " + std::to_string(cfg.timeout_descoberta_s) +
                 " s (a lâmpada e este computador estão na mesma rede? o hotspot isola clientes?)");
}

// =============================================================================================
// Teste direto pelo terminal. Compile sem -DLAMPADA_AS_LIB para gerar o executável "lampada".
// =============================================================================================
#ifndef LAMPADA_AS_LIB

namespace {

void uso() {
    std::cerr <<
        "Uso: lampada [opções] <comando> [argumentos]\n"
        "\n"
        "Comandos:\n"
        "  ligar | on                 liga\n"
        "  desligar | off             desliga\n"
        "  branco [brilho] [temp]     modo branco; brilho 1-100 (padrão 100), temp 0=quente..100=frio (padrão 50)\n"
        "  cor <nome>                 vermelho laranja amarelo verde ciano azul roxo magenta rosa\n"
        "                             branco, \"branco quente\", \"branco frio\"\n"
        "  cor #RRGGBB                cor em hexadecimal\n"
        "  cor <h> <s> <v>            HSV: h 0-360, s e v 0-100\n"
        "  brilho <1-100>             brilho do modo branco\n"
        "  status                     consulta o estado atual (JSON)\n"
        "  descobrir                  procura a lâmpada na rede por UDP e mostra o IP\n"
        "  cores                      lista os nomes de cor\n"
        "\n"
        "Opções:\n"
        "  --ip IP        IP da lâmpada (padrão: LAMPADA_IP; vazio = descobrir pela rede)\n"
        "  --porta N      porta TCP (padrão 6668)\n"
        "  --tempo N      segundos de timeout de cada etapa (padrão 3)\n"
        "  --depurar      mostra os quadros em hexa no stderr\n"
        "\n"
        "Variáveis de ambiente: LAMPADA_ID, LAMPADA_KEY (16 caracteres), LAMPADA_IP\n"
        "Códigos de saída: 0 ok | 1 uso ou configuração | 2 falha ao falar com a lâmpada\n";
}

bool so_digitos(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

}  // namespace

int main(int argc, char** argv) {
    ConfigLampada cfg = lampada_config_do_ambiente();
    std::vector<std::string> args;

    try {
        for (int i = 1; i < argc; i++) {
            const std::string a = argv[i];
            auto valor = [&]() -> std::string {
                if (i + 1 >= argc) throw std::invalid_argument(a + " requer um valor");
                return argv[++i];
            };
            if (a == "--ip")          { cfg.ip = valor(); cfg.ip_automatico = false; }
            else if (a == "--porta")  cfg.porta = static_cast<uint16_t>(std::stoi(valor()));
            else if (a == "--tempo")  cfg.timeout_s = std::stoi(valor());
            else if (a == "--depurar") cfg.depurar = true;
            else if (a == "-h" || a == "--help") { uso(); return 0; }
            else args.push_back(a);
        }
    } catch (const std::exception& e) {
        std::cerr << "[ERRO] argumento inválido: " << e.what() << "\n";
        uso();
        return 1;
    }
    if (args.empty()) { uso(); return 1; }

    const std::string cmd = normalizar_nome(args[0]);

    if (cmd == "cores") {
        for (const std::string& n : lampada_nomes_de_cores()) std::cout << n << "\n";
        return 0;
    }

    std::string motivo;
    if (!lampada_config_valida(cfg, &motivo)) {
        std::cerr << "[ERRO] " << motivo << "\n";
        return 1;
    }

    if (cmd == "descobrir") {
        std::string e;
        const std::string ip = lampada_descobrir_ip(cfg, &e);
        if (ip.empty()) { std::cerr << "[ERRO] " << e << "\n"; return 2; }
        std::cout << ip << "\n";
        return 0;
    }

    ResultadoLampada r;
    try {
        if (cmd == "ligar" || cmd == "on") r = lampada_ligar(cfg);
        else if (cmd == "desligar" || cmd == "off") r = lampada_desligar(cfg);
        else if (cmd == "branco") {
            const int b = args.size() > 1 ? std::stoi(args[1]) : 100;
            const int t = args.size() > 2 ? std::stoi(args[2]) : 50;
            r = lampada_branco(cfg, b, t);
        } else if (cmd == "cor") {
            if (args.size() == 4 && so_digitos(args[1]) && so_digitos(args[2]) && so_digitos(args[3]))
                r = lampada_cor_hsv(cfg, std::stoi(args[1]), std::stoi(args[2]), std::stoi(args[3]));
            else if (args.size() >= 2) {
                std::string nome = args[1];
                for (size_t i = 2; i < args.size(); i++) nome += " " + args[i];   // "branco quente"
                r = lampada_cor_nome(cfg, nome);
            } else { uso(); return 1; }
        } else if (cmd == "brilho") {
            if (args.size() < 2) { uso(); return 1; }
            r = lampada_brilho(cfg, std::stoi(args[1]));
        } else if (cmd == "status") {
            r = lampada_status(cfg);
        } else {
            std::cerr << "[ERRO] comando desconhecido: " << args[0] << "\n";
            uso();
            return 1;
        }
    } catch (const std::exception& e) {
        std::cerr << "[ERRO] argumento inválido: " << e.what() << "\n";
        return 1;
    }

    if (!r.ok) {
        std::cerr << "[ERRO] " << r.erro << "\n";
        return 2;
    }
    if (cmd == "status") {
        const json j = json::parse(r.resposta, nullptr, false);
        std::cout << (j.is_discarded() ? r.resposta : j.dump(2)) << "\n";
    } else {
        std::cout << "[Lampada] Comando '" << args[0] << "' executado com sucesso.\n";
        if (cfg.ip_automatico) std::cerr << "[Info] IP descoberto: " << cfg.ip << "\n";
    }
    return 0;
}

#endif  // LAMPADA_AS_LIB
