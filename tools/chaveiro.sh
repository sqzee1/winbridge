#!/bin/sh
# chaveiro.sh - garante um chaveiro (Secret Service, org.freedesktop.secrets) na sessão.
#
#   tools/chaveiro.sh            verifica e, se der, corrige (sem root)
#   tools/chaveiro.sh --verificar  só diz o estado (sai 0 se houver chaveiro)
#   tools/chaveiro.sh --remover    tira a ativação que este script criou
#
# Por que: o login do Roblox Studio passa pelo navegador (roblox-studio-auth:), e
# navegadores e apps Electron no Linux guardam cookies e tokens pelo Secret Service.
# Sem ninguém dono de org.freedesktop.secrets eles esquecem o login a cada reinício,
# o que parece defeito do WinBridge mas é da sessão. Acontece muito fora do Plasma e
# do GNOME (Hyprland, Sway, niri...): o KWallet ou o gnome-keyring estão instalados,
# mas ninguém sobe o serviço, porque não há arquivo de ativação D-Bus para ele.
#
# A correção: um arquivo de ativação do usuário em
# ~/.local/share/dbus-1/services/org.freedesktop.secrets.service apontando para o
# provedor instalado (ksecretd do KWallet 6, ou gnome-keyring-daemon). Aí o chaveiro
# sobe sozinho quando um app pede. O que não dá para fazer daqui é destravar o chaveiro
# com a senha do login: isso fica com o PAM e o compositor, e o script só explica como.
#
# SPDX-License-Identifier: LGPL-2.1-or-later
set -eu

modo=corrigir
case ${1:-} in
    "") ;;
    --verificar) modo=verificar ;;
    --remover) modo=remover ;;
    *) echo "uso: $0 [--verificar | --remover]" >&2; exit 2 ;;
esac

nome=org.freedesktop.secrets
servicos=${XDG_DATA_HOME:-$HOME/.local/share}/dbus-1/services
arquivo=$servicos/$nome.service
marca="# criado por winbridge tools/chaveiro.sh"

if [ $modo = remover ]; then
    if [ -f "$arquivo" ] && grep -qF "$marca" "$arquivo"; then
        rm -f "$arquivo"
        echo "chaveiro: ativação removida ($arquivo)"
    fi
    exit 0
fi

if ! command -v busctl >/dev/null 2>&1 || ! busctl --user list >/dev/null 2>&1; then
    echo "chaveiro: sem busctl ou sem barramento de sessão; não deu para verificar"
    exit 0
fi

tem_dono() { busctl --user status "$nome" >/dev/null 2>&1; }
ativavel() {
    busctl --user call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus \
        ListActivatableNames 2>/dev/null | grep -qF "\"$nome\""
}

if tem_dono; then echo "chaveiro: ok ($nome ativo)"; exit 0; fi
if ativavel; then echo "chaveiro: ok ($nome sobe quando pedido)"; exit 0; fi

if [ $modo = verificar ]; then
    echo "chaveiro: nenhum provedor de $nome; navegadores e apps vão esquecer logins"
    exit 1
fi

# provedor instalado
exec_=
if [ -x /usr/bin/ksecretd ]; then
    exec_=/usr/bin/ksecretd
    qual="KWallet (ksecretd)"
elif command -v gnome-keyring-daemon >/dev/null 2>&1; then
    exec_="$(command -v gnome-keyring-daemon) --start --foreground --components=secrets"
    qual=gnome-keyring
fi

if [ -z "$exec_" ]; then
    cat <<EOF
chaveiro: AVISO - não há chaveiro (Secret Service) nesta sessão nem instalado.
  Sem ele o navegador e apps como Discord e Claude esquecem o login a cada reinício,
  e o Roblox Studio vai pedir login de novo pelo navegador. Instale um:
    Arch/CachyOS:  sudo pacman -S kwallet       (ou gnome-keyring)
    Debian/Ubuntu: sudo apt install gnome-keyring
    Fedora:        sudo dnf install gnome-keyring
  e rode este instalador de novo.
EOF
    exit 0
fi

mkdir -p "$servicos"
cat > "$arquivo" <<EOF
$marca (o chaveiro sobe quando um app pede)
[D-BUS Service]
Name=$nome
Exec=$exec_
EOF
busctl --user call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus ReloadConfig >/dev/null 2>&1 || true
echo "chaveiro: $nome passa a subir sob demanda com $qual ($arquivo)"

# destravar com a senha do login (sem isso o chaveiro pede a senha dele uma vez por sessão)
case ${XDG_CURRENT_DESKTOP:-} in *KDE*|*GNOME*) exit 0 ;; esac
if [ -x /usr/lib/pam_kwallet_init ] && [ -x /usr/bin/ksecretd ]; then
    cat <<EOF
chaveiro: para o KWallet destravar sozinho no login, fora do Plasma:
  - a senha da carteira "kdewallet" tem que ser a mesma do seu usuário (kwalletmanager5/6);
  - o compositor tem que rodar /usr/lib/pam_kwallet_init ao iniciar, por exemplo:
      Hyprland (.conf): exec-once = /usr/lib/pam_kwallet_init
      Hyprland (.lua):  hl.on("hyprland.start", function () hl.exec_cmd("/usr/lib/pam_kwallet_init") end)
      Sway:             exec /usr/lib/pam_kwallet_init
EOF
elif [ "$qual" = gnome-keyring ]; then
    echo "chaveiro: para destravar no login, ative pam_gnome_keyring no PAM do seu gerenciador de login."
fi
