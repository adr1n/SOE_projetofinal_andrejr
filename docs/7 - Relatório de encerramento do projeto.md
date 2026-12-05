# Relatório de encerramento do projeto

## Resumo executivo

O projeto consistiu no desenvolvimento de um **assistente de voz embarcado multi-thread em C++17**, executado em Linux na **Raspberry Pi 3 Model B+**, capaz de detectar palavra de ativação (*wake word*), capturar e transcrever fala, interpretar intenções semanticamente e executar ações locais e conectadas.

* **Principais requisitos:** detecção contínua de palavra de ativação com baixa latência; captura de áudio com detecção de fim de fala; compreensão semântica estruturada em JSON; resposta por voz (TTS); persistência local de eventos/lembretes; integração via Telegram Bot; sinalização visual por LED físico; e controle local de iluminação inteligente.
* **Tecnologias utilizadas:** C++17 (POSIX threads, *pipes* e sinais), C puro (`/dev/mem` para controle direto de GPIO no pino 17), ONNX Runtime (OpenWakeWord), PortAudio/ALSA, `libcurl`, SQLite3, OpenSSL (AES-128-GCM / HMAC-SHA256 para protocolo local Tuya v3.5), API do Gemini (STT e processamento semântico) e servidor HTTP local em Python com **Piper TTS** (`pt_BR-faber-medium.onnx`).
* **Resultados obtidos:** o núcleo embarcado foi compilado e integrado com sucesso em um binário único (`./assistente`), validando o pipeline de *wake word*, transcrição, interpretação semântica, resposta em áudio local via Piper TTS, feedback visual no LED (GPIO 17), banco de dados SQLite e bot do Telegram.

## Discussão de resultados

Durante a integração final e os testes em ambiente externo ao laboratório/residência (rede institucional da UnB com bloqueios de tráfego e compartilhamento direto via Ethernet), foram identificadas limitações técnicas relevantes que impactaram a demonstração:

1. **Dependência de nuvem de terceiros na lâmpada inteligente (Tuya v3.5):** embora o controle dos comandos opere localmente na porta TCP `6668`, o pareamento inicial e a renovação da `local_key` do bulbo inteligente exigem comunicação com os servidores da Tuya. Ao tentar reconfigurar o dispositivo em um ambiente diferente do ambiente original de testes (sem a mesma rede Wi-Fi e sob restrições de rede/hotspot), não houve tempo hábil antes da apresentação para concluir o re-pareamento e sincronizar a nova `local_key`, ocasionando falhas de *timeout* no acionamento da lâmpada.
2. **Inconsistência na saída estruturada da LLM:** o uso do Gemini como motor de processamento semântico operando com *thinking level* em `minimal` apresentou variações ocasionais na aderência ao esquema `.json` esperado — especialmente no agendamento de eventos, em que o modelo omitia o campo de data ou retornava formatos divergentes do padrão exigido (`DD-MM-YYYY`).
3. **Limitação de quota no TTS em nuvem:** a utilização do Gemini para síntese de voz (TTS) mostrou-se inviável para testes intensivos e demonstração devido à quota restrita (limite de apenas 10 usos diários), exigindo a implantação emergencial de um servidor HTTP local em Python com **Piper TTS** na véspera da entrega do projeto.

### Planejado x realizado

| **Item** | **Planejado** | **Realizado** |
| --- | --- | --- |
| Objetivos | Construir um assistente de voz embarcado autônomo em C++17 com reconhecimento de voz, compreensão semântica, resposta falada, lembretes, bot Telegram, LED de status e controle local de lâmpada inteligente. | Fluxo principal ponta a ponta concluído e validado (wake word, STT, semântica, TTS local via Piper, SQLite, Telegram e LED via `/dev/mem`), com restrição parcial apenas no controle da lâmpada fora da rede original de testes. |
| Prazos | Concluir toda a integração de hardware, rede e serviços antes da data da apresentação. | Integração do núcleo concluída no prazo, porém com necessidade de migração de última hora do TTS para servidor local Piper na véspera da entrega e tempo insuficiente para re-parear a lâmpada no ambiente de apresentação. |
| Orçamento | Utilizar hardware já disponível (Raspberry Pi 3B+, microfone USB, LED, bulbo Tuya) e serviços gratuitos/locais sem custos adicionais. | Executado dentro do previsto, sem gastos extras, substituindo o TTS em nuvem limitado por execução local gratuita com Piper TTS. |
| Escopo | Arquitetura modular em C++17/C com comunicação por pipes/sinais, TTS e semântica via API Gemini e automação residencial local via protocolo Tuya v3.5. | Escopo funcional entregue, com adaptação arquitetural no módulo de TTS (migração da API Gemini para servidor HTTP local Piper TTS) e dependência de rede pré-pareada para a lâmpada Tuya. |

### Recomendações para projetos futuros

* **Priorizar dispositivos IoT 100% locais ou pré-provisionados:** evitar dispositivos que dependam de nuvem proprietária para pareamento ou troca de chaves de sessão em demonstrações itinerantes; quando inevitável, levar um roteador/AP dedicado já pré-configurado com as credenciais e IP fixo da rede de testes.
* **Reforçar validação e pós-processamento de saída de LLMs:** utilizar *Structured Outputs* (JSON Schema estrito) ou camada de validação/normalização em C++ (com *fallback* e re-prompt automático) para garantir campos obrigatórios e formatos rígidos de data (`DD-MM-YYYY`).
* **Dimensionar quotas de API desde a fase de arquitetura:** validar limites diários e latência de serviços externos no início do projeto e manter soluções locais *offline* (como Piper TTS com cache em disco) como arquitetura primária sempre que possível.

### Questões em aberto

* Concluir o re-pareamento do bulbo inteligente em uma rede sem bloqueios de IoT para extrair a `local_key` atualizada e restaurar o acionamento local via TCP `6668` no `./assistente`.
* Embarcar o servidor Piper TTS diretamente na Raspberry Pi (ou iniciar o serviço automaticamente via `systemd`) para eliminar a dependência de um computador auxiliar na rede local.
* Implementar validação sintática e conversão automática de datas no parser JSON do módulo semântico para mitigar falhas de formatação da LLM.

No entanto, mesmo com dificuldades para acessar a Lâmpada na faculdade, a conexão funcionou no ambiente residencial com um roteador sem bloqueio:

Teste sem Voz:
![Teste sem Voz](https://github.com/adr1n/SOE_projetofinal_andrejr/blob/main/docs/figs/lampada_funcionando.png?raw=true)

Teste com Voz:
![Teste com Voz](https://github.com/adr1n/SOE_projetofinal_andrejr/blob/main/docs/figs/alexa_recebendo_comandos.png?raw=true)

Lâmpada ligada:

<img src="https://github.com/adr1n/SOE_projetofinal_andrejr/blob/main/docs/figs/IMG_20261205_160910.jpg?raw=true" alt="Lâmpada ligada" width="200">

## Conclusões

O projeto atingiu seu objetivo técnico principal ao entregar um assistente de voz embarcado funcional, responsivo e estruturado em C++17/C na Raspberry Pi 3B+, integrando áudio em tempo real, controle direto de hardware via `/dev/mem`, persistência em SQLite e comunicação em rede. Os percalços enfrentados na apresentação — o bloqueio de reconfiguração da lâmpada Tuya fora da rede original, a instabilidade pontual na formatação JSON da LLM e a exaustão da quota diária de TTS em nuvem — evidenciaram a importância de reduzir dependências de serviços externos em sistemas embarcados e motivaram soluções locais eficientes, como a adoção do Piper TTS.