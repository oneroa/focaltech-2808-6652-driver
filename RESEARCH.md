# Pesquisa e Diagnóstico — FocalTech 2808:6652 (Samsung Galaxy Book3)

## 1. Ambiente e Hardware

- **Notebook:** `SAMSUNG ELECTRONICS CO., LTD. 750XFH` (Samsung Galaxy Book3)
- **Sistema Operacional:** Omarchy (Arch-based), kernel `7.3.10-6-omarchy`
- **Serviços/Pacotes:** `fprintd 1.94.5-2`, scripts do Omarchy em `/usr/share/omarchy/bin/omarchy-hw-fingerprint` e `/usr/share/omarchy/bin/omarchy-setup-security-fingerprint`
- **Dispositivo USB:** `Bus 003 Device 003: ID 2808:6652 HOLTEK FocalTech Fingerprint Device`

### Descritor USB (`lsusb -v -d 2808:6652`)
- **Speed:** Full Speed (12 Mbps)
- **bDeviceClass:** `255` (Vendor Specific Class), **bDeviceSubClass:** `2`, **bDeviceProtocol:** `0`
- **idVendor:** `0x2808` (HOLTEK), **idProduct:** `0x6652` (FocalTech Fingerprint Device), **bcdDevice:** `1.00`
- **Interface 0:** `bInterfaceClass = 10` (CDC Data), `bInterfaceSubClass = 0`, `bInterfaceProtocol = 0`, 2 endpoints:
  - **EP 3 OUT (`0x03`)**: Bulk, MaxPacketSize 64 bytes
  - **EP 1 IN (`0x81`)**: Bulk, MaxPacketSize 64 bytes

---

## 2. O que já foi testado e descartado

### A. `omarchy/libfprint-git` (`1:1.94.100.r10.g6f9479c-7`)
- O `omarchy-hw-fingerprint` detecta o vendor `2808`, mas o `fprintd-list` retorna `No devices available`.
- No `libfprint` upstream, o driver `focaltech_moc` suporta sensores *Match-on-Chip* como o `2808:6553` (Galaxy Book4), mas **não** inclui `2808:6652`, que é um sensor *Match-on-Host* (família **FT9362**).

### B. `aur/libfprint-ft9201` (`1.94.4_20250219-1`)
- Inspecionado antes de instalar (`sha256sum` conferido, sem comportamento malicioso; empacota `libfprint-2.so.2.0.0` proprietário da FocalTech para Ubuntu 22.04 + `libgusb.so.2`).
- **Resultado:** `No devices available` (`No driver found for USB device 2808:6652`).
- **Tabela de PIDs extraída do binário (`0x2808`):** apenas 10 PIDs suportados — `0x9338`, `0xd979`, `0xc652`, `0xa959`, `0x0579`, `0xa99a`, `0x0599`, `0xa57a`, `0x6553`, `0x0752`.
- **Teste de patch em memória (`/tmp`):** mesmo substituindo `0x0752` ou `0xc652` por `0x6652` numa cópia temporária da `.so` e chamando `fp_device_open_sync()`, o protocolo é incompatível:
  - `OPEN_STATE_9368ReadChipID` / `OPEN_STATE_9338Detect`: `usb_control_transfer: endpoint stalled or request not supported`
  - `OPEN_STATE_9366GetSensorID`: `transfer timed out`
- **Ação pendente:** reverter para `yay -S libfprint-git` para manter o sistema limpo.

### C. Camada de compatibilidade do driver Windows (UMDF/WBF)
- Descartada como abordagem principal: no Windows o leitor usa **WBF / UMDF** (*Windows Biometric Framework*), sem camada de compatibilidade pronta no Linux. Um driver nativo em userspace via `libusb` + `libfprint` é mais simples, leve e confiável. (O driver Windows só seria útil em VM com USB passthrough + Wireshark caso falte algum comando do protocolo.)

---

## 3. Referências de Engenharia Reversa

1. **GitLab `libfprint` Issue #746 — `Support for Holtek/FocalTech 2808:6652 (Samsung Galaxy Book)`**
   - URL: `https://gitlab.freedesktop.org/libfprint/libfprint/-/work_items/746`
   - Anexos mencionados na descrição da issue:
     - `test_fingerprint_v13.py` (PoC Python funcional para inicializar e capturar frame bruto)
     - `enregitren_capteur_digital.pcapng` (captura Wireshark do driver Windows)
   - Protocolo documentado na issue:
     - Resposta de erro/ocupado: `93 62` (indica chip FT9362)
     - **1. Inicialização:** OUT `0x03` -> reply IN `0x81` (nota: markdown da issue corrompeu alguns backticks; baixar `test_fingerprint_v13.py` para os bytes exatos)
     - **2. Handshake/Config:** OUT `0x03` com `.. fb 9a 8b 00 01` -> reply IN `0x81` `00 00`
     - **3. Captura de imagem:** OUT `0x03` com `.. f9 9a 05 14 00` -> reply IN `0x81` com **10.240 bytes** de imagem bruta (provavelmente 80x128 8-bit ou 80x64 16-bit)

2. **`shokerplz/ft9362-driver`**
   - URL: `https://github.com/shokerplz/ft9362-driver`
   - Driver `libfprint` comunitário para **FocalTech FT9362** (`2808:0752`, GPD Pocket 4) que resolve a limitação do NBIS em sensores pequenos usando um **CNN matcher leve**, integrado ao `fprintd` / PAM.
   - Excelente base para a Etapa 3 (adaptar transporte USB/protocolo + PID `0x6652`).

3. **`inevitableDivu/focaltech-2808-6658-driver`**
   - URL: `https://github.com/inevitableDivu/focaltech-2808-6658-driver`
   - Protótipo de pesquisa para FocalTech `2808:6658`. Boa referência para:
     - Remoção de ruído de padrão fixo (FPN / DC bias)
     - Filtro de picos periódicos de recalibração ADC (debounce de múltiplos frames)
     - Estrutura de PKGBUILD para Arch Linux

4. **`ArtuEG/fte3600-fingerprint-linux`**
   - URL: `https://github.com/ArtuEG/fte3600-fingerprint-linux`
   - Driver reverso para FocalTech FT9362 via SPI com matching **SIFT** para sensores pequenos.

---

## 4. Protocolo Confirmado no Hardware (`2808:6652`)

Validado com [scripts/probe_usb.py](./scripts/probe_usb.py) diretamente contra o sensor real:

- **Init / Wakeup da bridge USB:** `4c 00 00 00` → `04 00 00 04`, enviar **`44 80 00 00`** (encontrado em `V8V88V8V88/libfprint`, branch `ft9366`), aguardar 20 ms, `4c 00 00 00`. Sem `44 80 00 00`, o FT9362 permanece dormindo (`chip_id=0x0000`).
- **Identificação:** `r8(0x9b)` = `0x4c`, `w16(0x9a84, 0xffff)`, `cmd(0x5a); r8(0x80)` = `0x50`; `cmd(0xa5)`, `r16(0x9a8b)` = **`0x9362`**.
- **Captura (ADC 12-bit, ~82 ms/frame):**
  - Configurar AFE: `9801=0xfc80|dac` (`dac=0x40`), `9800=4ffe`, `9804=27ca`, `9806=04bb`, `980a=0483`, `980b=0208`, `9807=12a1`, `9887=0002`.
  - Disparar `cmd(0xc4)` e aguardar `r8(0x80) & 0x04` (`0x54`).
  - `w16(0x9800, 0x4fff)`, enviar `06 f9 9a 05 14 00` e ler **exatamente 10.240 bytes** (ler mais causa timeout de 2000 ms).
  - Cleanup: `w16(0x9a84, 0x0020)`, `cmd(0x5a); r8(0x80); cmd(0xc0); cmd(0xa5)`.
- **Geometria confirmada:** **`80×64` pixels** (`>u2`, 16-bit big-endian).
  - Correlação entre pixels vizinhos no frame diferencial (`base - finger`):
    - `80×64`: `horiz_corr = +0.7798`, `vert_corr = +0.9586` (correto)
    - `64×80`: `horiz_corr = +0.7917`, `vert_corr = -0.1436` (stride errado)
- **Sinal sem dedo vs. com dedo (teste real em `/tmp`, não versionado):**
  - Baseline sem dedo: `mean=1888.0`, `std=402.8`, ruído inter-frame `std=10.36` (`abs_mean=8.77`).
  - Com dedo: `mean=1679.3`, delta médio `+210.71` (`max=450`, `std=88.45`), **SNR = 8.54×**.

---

## 5. Roadmap

### Etapa 1 — Prova de vida (Protocolo USB & Captura)
- [x] Baixar e inspecionar `test_fingerprint_v13.py` (da issue `#746`), pcap Windows e o protocolo do `V8V88V8V88/libfprint` (`ft9366`).
- [x] Confirmar permissão USB local para `2808:6652` (ACL `rw` já ativa para `oneroa`).
- [x] Rodar [scripts/probe_usb.py](./scripts/probe_usb.py) para inicializar o `2808:6652` e capturar frames brutos (10.240 bytes) sem dedo vs. com dedo.

### Etapa 2 — Decodificação de Imagem & Detecção de Toque
- [x] Confirmar dimensões exatas e profundidade de bits (`80×64`, `uint16` big-endian / ADC 12-bit).
- [x] Implementar subtração de background / calibração FPN por mediana (`noise_std` 217.02 → 16.31) e detecção de toque.

### Etapa 3 — Driver `libfprint` & Integração no Omarchy
- [x] Testado matcher CNN do `shokerplz/ft9362-driver` e descartado por colapsar embeddings entre dedos diferentes no `2808:6652` (`dist=0.0015–0.0046` tanto para dedo certo quanto errado).
- [x] Adotado matcher **SIFT + RANSAC (OpenCV)** de `ArtuEG/fte3600-fingerprint-linux` (`driver/focaltech_6652_sift.{cpp,h}`), usando o frame `64×80` inteiro.
- [x] Criado `packaging/PKGBUILD` (`libfprint-ft6652-git 1.94.10-8`, **753K**) com suporte ao OpenCV 5 do Arch (sem puxar `libopencv_viz`/VTK) e regra `packaging/70-focaltech-6652.rules` (desativa USB autosuspend).
- [x] Validado no Omarchy (`omarchy-hw-fingerprint` exit 0, `omarchy-setup-security-fingerprint --terminal`):
  - `fprintd-enroll`: **20/20** estágios sem retry (`140–506` keypoints por toque).
  - `fprintd-verify`: `matched=1`, scores **`43/24`**, **`30/6`**, **`39/3`** (threshold `10/6` ou `12` solo).
