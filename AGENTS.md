# AGENTS.md — FocalTech 2808:6652 Linux Fingerprint Driver

## Objetivo do projeto
Desenvolver (ou adaptar) um driver Linux em userspace (`libusb` / `libfprint`) para o leitor biométrico **HOLTEK / FocalTech `2808:6652`** (família **FT9362**, Match-on-Host) presente no notebook **Samsung Galaxy Book3 (`750XFH`)** rodando **Omarchy** (Arch Linux), integrando-o ao `fprintd` / PAM.

## Contexto rápido
Antes de começar qualquer tarefa neste diretório, leia [RESEARCH.md](./RESEARCH.md) — ele contém todo o diagnóstico de hardware, o que já foi testado e descartado, as referências de engenharia reversa e o roadmap em 3 etapas.

## Regras e segurança
- **Dados biométricos são privados:** nunca faça commit nem exponha capturas de digital (`*.raw`, `*.png`, `*.bmp`, `*.pgm`, `*.pcapng`, `*.bin`). O `.gitignore` já bloqueia esses formatos, mas sempre confira antes de qualquer commit.
- **Não altere bibliotecas do sistema sem aprovação explícita:** testes iniciais de protocolo e `libfprint` devem rodar isolados em `.venv/` ou `/tmp` (usando `libusb`/PyUSB ou `ctypes` em cópias locais) antes de empacotar/instalar no sistema.
- **Estado do sistema Omarchy:** o Omarchy usa `omarchy/libfprint-git` por padrão e configura biometria via `/usr/share/omarchy/bin/omarchy-setup-security-fingerprint`. Sempre documente como reverter qualquer pacote/regra `udev` instalada.
- **Economia de turnos e contexto:** agrupe comandos de diagnóstico e leituras independentes; valide hipóteses diretamente contra o hardware USB real (`2808:6652`).

## Estado atual e próximo passo imediato
- **Etapa atual:** Etapa 1 — Prova de vida (comunicação USB direta com o `2808:6652` via Python/`pyusb` para inicializar o sensor e capturar um frame bruto de 10.240 bytes).
- **Lembrete pendente no sistema:** verificar se `libfprint-ft9201` ainda está instalado e reverter para `yay -S libfprint-git` antes de empacotar qualquer solução nova.
