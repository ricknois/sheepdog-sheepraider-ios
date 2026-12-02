# Sheep, Dog 'n' Wolf (Sheep Raider) para iOS / iPadOS

Port nativo para **iPhone e iPad (iOS 15+, ARM64, Metal)** baseado no projeto de código aberto [Sheep, Dog 'n' Wolf: Rewooled](https://github.com/SDW-Community/Sheep-Dog-n-Wolf-Rewooled).

> **Aviso legal:** este repositório e o `.ipa` gerado **não contêm nenhum arquivo do jogo** (fases, texturas, músicas ou vozes). Você precisa fornecer a sua própria cópia da versão de PC do jogo.

---

## Recursos

- **Renderização nativa em Metal** via SDL3 GPU (64-bit ARM64), sem emulação.
- **Importador embutido no iPhone:** aceita `.zip`, `.mdf`/`.mds` (Alcohol 120% RAW 2352), `.iso`, `.bin`/`.cue`, `setup.exe` (instalador Wise) ou pasta já instalada — com verificação automática de tamanho e **CRC32** de todos os arquivos.
- **Controles físicos:** suporte nativo a **MFi, PlayStation (DualShock 4 / DualSense), Xbox e Nintendo Switch Pro** via GameController.framework + SDL3 (incluindo D-pad nos menus).
- **Gamepad virtual na tela:** analógico flutuante, botões ✕ ○ □ △, L1/R1/L2/R2, Start e Select — **some automaticamente quando um controle físico é conectado** e volta ao desconectar.
- **Opções gráficas iguais às do PC:** resolução interna (Nativa, 1080p, 900p, 720p, 540p ou escala 25–200%), proporção **Widescreen Hor+** (tela cheia) ou **4:3 clássico**, limite de FPS (30 / 60 / 120 Hz ProMotion), V-Sync, MSAA (Off / 2× / 4× / 8×) e respeito à área segura (notch / Dynamic Island).
- **Idioma independente do iOS:** escolha **Português Brasileiro** (texto e dublagem!), Inglês, Espanhol ou Italiano no menu do app, na Roda de Idiomas ou no menu de pausa — mesmo com o iPhone configurado em inglês.
- **Saves no app Arquivos:** salvamentos e logs ficam em `No meu iPhone → Sheep Raider → Saves` para facilitar backup.

---

## Como baixar e instalar o IPA (sem precisar de Mac)

1. No GitHub, abra a aba **Actions** → **Build Sheep Raider iOS IPA** → selecione a execução mais recente com sinal verde.
2. Em **Artifacts**, baixe **`SheepRaider-iOS-unsigned-ipa`** e descompacte para obter `SheepRaider-iOS-unsigned.ipa`.
3. Instale o `.ipa` no iPhone/iPad usando **SideStore**, **AltStore** ou **Sideloadly** (com Apple ID gratuito, re-assinando a cada 7 dias) — ou **TrollStore** se o seu aparelho for compatível.

---

## Como importar os arquivos do jogo no iPhone

Você tem duas opções (ambas sem precisar instalar o jogo no Windows!):

1. **Pelo seletor do app:** abra o **Sheep Raider**, toque em **Select Game File (.zip / .mdf / .iso)** e escolha o arquivo do jogo no iCloud Drive ou em *No meu iPhone*.
2. **Pelo app Arquivos:** copie o `.zip` ou `.mdf` para `No meu iPhone → Sheep Raider`. Ao abrir o app, ele detecta o arquivo automaticamente e mostra o botão **Import detected file**.

Após concluir a importação (~5–15 segundos no iPhone):
- O app oferece apagar o `.zip`/`.mdf` original (se foi copiado para a pasta do app) para liberar ~540 MB.
- Abra a aba **Language / Idioma** e escolha **Português Brasileiro** (texto e dublagem) — funciona normalmente mesmo com o iOS em inglês!
- Toque em **PLAY / JOGAR**.

---

## Créditos e Licença

Baseado em [SDW-Community/Sheep-Dog-n-Wolf-Rewooled](https://github.com/SDW-Community/Sheep-Dog-n-Wolf-Rewooled) (licença MIT). Veja `LICENSE` e `NOTICE.md`.
