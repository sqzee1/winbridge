#!/bin/sh
# instalar-studio.sh - instala o Roblox Studio (Windows) para rodar no WinBridge,
# com entrada no menu de aplicativos, ícone e atualização automática.
#
#   tools/instalar-studio.sh [--dev] [--links]
#   tools/instalar-studio.sh --remover
#
# O que faz (tudo no usuário, sem root):
# 1. WinBridge: `make install PREFIX=~/.local` (cópia estável em ~/.local/lib/winbridge,
#    que um rebuild do repositório não mexe). Com --dev, usa o build/ do repositório.
# 2. Studio: baixa a versão atual do CDN da Roblox (tools/baixar-studio.py) para
#    ~/.local/share/winbridge-studio/<version-...>, com o link "atual".
# 3. Ícone: tirado do próprio RobloxStudioBeta.exe (tools/pe-icone.py) para o tema hicolor.
# 4. ~/.local/bin/roblox-studio: a cada abertura vê se a Roblox publicou versão nova
#    e baixa antes de abrir (avisa com notify-send); sem rede, abre a instalada.
#    WB_SEM_ATUALIZAR=1 pula a verificação. Log em ~/.cache/winbridge-studio.log.
# 5. ~/.local/share/applications/roblox-studio-winbridge.desktop: "Roblox Studio" no
#    menu, com StartupWMClass=robloxstudiobeta.exe (o app_id das janelas), então a
#    barra de tarefas mostra o ícone certo.
# 6. Com --links: os links roblox-studio: e roblox-studio-auth: (login pelo navegador)
#    passam a abrir este Studio (tools/register-url-protocol.sh).
# 7. Discord Rich Presence: com ~/.config/winbridge/studio-presence.conf (client_id=...),
#    o launcher roda tools/studio-presence.py junto (Roblox Studio, place, tempo).
#    `roblox-studio presence on|off` e `roblox-studio privacy full|minimal|hide <id>` ajustam.
# 8. Chaveiro (tools/chaveiro.sh): o login do Studio passa pelo navegador, que só guarda o
#    login se a sessão tiver um Secret Service (org.freedesktop.secrets). Fora do Plasma e
#    do GNOME ele costuma faltar; o script cria a ativação D-Bus do KWallet ou do
#    gnome-keyring instalado, ou avisa o que instalar.
#
# Rodar de novo atualiza tudo (WinBridge, Studio, ícone, atalhos).
#
# Instalado por pacote (AUR winbridge-git) o script fica em /usr/lib/winbridge/tools,
# com o comando winbridge-studio-setup: aí ele não compila nada e usa o WinBridge do
# sistema (/usr/lib/winbridge/winbridge, ou $WINBRIDGE).
#
# SPDX-License-Identifier: LGPL-2.1-or-later
set -eu

eu=$(readlink -f "$0")
ferr=$(dirname "$eu")                   # baixar-studio.py, pe-icone.py, register-url-protocol.sh
repo=$(dirname "$ferr")
[ -f "$repo/Makefile" ] && [ -d "$repo/src/wbcore" ] || repo=   # instalado por pacote
dev=0 links=0 remover=0
for a in "$@"; do
    case $a in
        --dev) dev=1 ;;
        --links) links=1 ;;
        --remover) remover=1 ;;
        *) echo "uso: $0 [--dev] [--links] | --remover" >&2; exit 2 ;;
    esac
done

dados=${XDG_DATA_HOME:-$HOME/.local/share}
raiz=$dados/winbridge-studio
apps=$dados/applications
icones=$dados/icons/hicolor
bin=$HOME/.local/bin
lancador=$bin/roblox-studio
desktop=$apps/roblox-studio-winbridge.desktop
prefixo=${WB_PREFIX:-$dados/winbridge/default}

atualizar_caches() {
    command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database -q "$apps" || true
    command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t "$icones" 2>/dev/null || true
    command -v kbuildsycoca6 >/dev/null 2>&1 && kbuildsycoca6 >/dev/null 2>&1 || true
}

if [ $remover = 1 ]; then
    rm -f "$lancador" "$desktop" "$icones"/*/apps/roblox-studio-winbridge.png "$icones"/*/apps/robloxstudiobeta.exe.png
    sh "$ferr/chaveiro.sh" --remover || true
    atualizar_caches
    echo "Atalho, ícone e launcher removidos."
    echo "O Studio baixado continua em $raiz e o prefixo em $prefixo (apague à mão se quiser)."
    exit 0
fi

# 1. WinBridge
if [ -z "$repo" ]; then
    wb=${WINBRIDGE:-/usr/lib/winbridge/winbridge}
    echo "== WinBridge: $wb"
elif [ $dev = 1 ]; then
    echo "== WinBridge: build do repositório ($repo/build)"
    make -C "$repo" -j"$(nproc)" >/dev/null
    wb=$repo/build/winbridge
else
    echo "== WinBridge: make install PREFIX=$HOME/.local"
    make -C "$repo" -j"$(nproc)" >/dev/null
    make -C "$repo" install PREFIX="$HOME/.local" >/dev/null
    wb=$HOME/.local/lib/winbridge/winbridge
fi
[ -x "$wb" ] || { echo "$0: $wb não existe" >&2; exit 1; }

# 2. Studio (e as ferramentas que o launcher usa, fora do repositório)
mkdir -p "$raiz/ferramentas"
install -m755 "$ferr/baixar-studio.py" "$ferr/pe-icone.py" "$ferr/studio-presence.py" "$raiz/ferramentas/"
echo "== Roblox Studio"
python3 -I "$raiz/ferramentas/baixar-studio.py" --atualizar "$raiz"
exe=$raiz/atual/RobloxStudioBeta.exe
[ -f "$exe" ] || { echo "$0: $exe não existe" >&2; exit 1; }

# 3. Ícone
echo "== Ícone"
tamanhos=$(python3 -I "$raiz/ferramentas/pe-icone.py" "$exe" "$icones" roblox-studio-winbridge)
echo "tamanhos: $tamanhos"
# também com o nome do app_id das janelas: seletores de janela (rofi -show window) procuram
# o ícone pela classe, sem passar pelo StartupWMClass do .desktop
for t in $tamanhos; do cp "$icones/${t}x$t/apps/roblox-studio-winbridge.png" "$icones/${t}x$t/apps/robloxstudiobeta.exe.png"; done

# 4. Launcher
mkdir -p "$bin"
cat > "$lancador" <<EOF
#!/bin/sh
# Roblox Studio no WinBridge (gerado por tools/instalar-studio.sh; rode-o de novo para refazer)
export WB_PREFIX="\${WB_PREFIX:-$prefixo}"
raiz="$raiz"
log="\$HOME/.cache/winbridge-studio.log"
mkdir -p "\$HOME/.cache"
# subcomandos: roblox-studio presence on|off|status, roblox-studio privacy full|minimal|hide|show
case "\${1:-}" in presence|privacy|help|--help|-h) exec python3 -I "\$raiz/ferramentas/studio-presence.py" "\$@";; esac
if [ -z "\${WB_SEM_ATUALIZAR:-}" ]; then
    # versão nova da Roblox: baixa antes de abrir (o Studio não se atualiza sozinho aqui)
    python3 -I "\$raiz/ferramentas/baixar-studio.py" --verificar "\$raiz" >/dev/null 2>&1
    if [ \$? = 10 ]; then
        command -v notify-send >/dev/null && notify-send -a "Roblox Studio" -i roblox-studio-winbridge \\
            "Roblox Studio" "Baixando a versão nova antes de abrir…"
        if python3 -I "\$raiz/ferramentas/baixar-studio.py" --atualizar "\$raiz" >"\$HOME/.cache/winbridge-studio-update.log" 2>&1; then
            python3 -I "\$raiz/ferramentas/pe-icone.py" "\$raiz/atual/RobloxStudioBeta.exe" \\
                "$icones" roblox-studio-winbridge >/dev/null 2>&1 &&
            python3 -I "\$raiz/ferramentas/pe-icone.py" "\$raiz/atual/RobloxStudioBeta.exe" \\
                "$icones" robloxstudiobeta.exe >/dev/null 2>&1 || true
        else
            command -v notify-send >/dev/null && notify-send -a "Roblox Studio" -u critical "Roblox Studio" \\
                "A atualização falhou (~/.cache/winbridge-studio-update.log); abrindo a versão instalada"
        fi
    fi
fi
# Discord Rich Presence (tools/studio-presence.py; só com client_id configurado)
conf="\${XDG_CONFIG_HOME:-\$HOME/.config}/winbridge/studio-presence.conf"
if [ -z "\${WB_SEM_PRESENCE:-}" ] && { [ -f "\$conf" ] || [ -n "\${WB_DISCORD_CLIENT_ID:-}" ]; }; then
    python3 -I "\$raiz/ferramentas/studio-presence.py" \$\$ >>"\$HOME/.cache/winbridge-studio-presence.log" 2>&1 &
fi
# num scope app-<id do .desktop>-*.scope, como os ambientes gráficos fazem: gerenciadores
# de tarefas (Mission Center, KDE) mostram o Studio e os processos filhos como "Roblox Studio"
if [ -z "\${WB_SEM_SCOPE:-}" ] && command -v systemd-run >/dev/null && command -v systemd-escape >/dev/null &&
   systemctl --user show-environment >/dev/null 2>&1; then
    exec systemd-run --user --scope --slice=app.slice --quiet --collect \\
        --unit="app-\$(systemd-escape roblox-studio-winbridge)-\$\$.scope" \\
        "$wb" "\$raiz/atual/RobloxStudioBeta.exe" "\$@" >"\$log" 2>&1
fi
exec "$wb" "\$raiz/atual/RobloxStudioBeta.exe" "\$@" >"\$log" 2>&1
EOF
chmod 755 "$lancador"

# 5. Menu de aplicativos
mkdir -p "$apps"
cat > "$desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Roblox Studio
GenericName=Editor de jogos Roblox
Comment=Roblox Studio de Windows rodando no WinBridge
Exec=$lancador %u
Icon=roblox-studio-winbridge
Terminal=false
Categories=Development;IDE;
Keywords=roblox;studio;luau;
StartupNotify=true
StartupWMClass=robloxstudiobeta.exe
EOF

# 6. Links do navegador
if [ $links = 1 ]; then
    echo "== Links roblox-studio: e roblox-studio-auth:"
    WB_PREFIX=$prefixo WINBRIDGE=$wb sh "$ferr/register-url-protocol.sh" roblox-studio-auth "$exe" roblox-studio
fi

# 8. Chaveiro
echo "== Chaveiro (logins do navegador)"
sh "$ferr/chaveiro.sh" || true

atualizar_caches
echo
echo "Pronto: \"Roblox Studio\" no menu de aplicativos, ou $lancador no terminal."
