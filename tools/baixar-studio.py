#!/usr/bin/env python3
"""Baixa a versão atual do Roblox Studio (Windows, 64 bits) direto do CDN da Roblox e
monta a pasta igual à do instalador oficial, sem precisar de Windows nem do instalador.

    python3 tools/baixar-studio.py [--atualizar] [pasta-destino]

Padrão: ~/.local/share/winbridge-studio/<version-...>/ e um link "atual" para ela.
Depois: build/winbridge ~/.local/share/winbridge-studio/atual/RobloxStudioBeta.exe

--verificar: não baixa nada; sai com 10 se há versão nova (0 se não há, ou sem rede).
--atualizar: só baixa se a Roblox publicou outra versão (o launcher do instalador
chama assim a cada abertura); sem rede, sai com 0 e deixa a versão atual. O link
"atual" só muda depois que a versão nova terminou de baixar, e ficam só ela e a
anterior (pode haver um Studio aberto na anterior).
"""
import hashlib
import io
import json
import os
import shutil
import sys
import urllib.request
import zipfile

CANAL = "WindowsStudio64"
CDN = "https://setup.rbxcdn.com"

# pacote do manifesto -> subpasta dentro da versão (o mesmo mapa que o instalador usa)
DESTINO = {
    "ApplicationConfig.zip": "ApplicationConfig/",
    "redist.zip": "",
    "RobloxStudio.zip": "",
    "Libraries.zip": "",
    "LibrariesQt5.zip": "",
    "WebView2.zip": "",
    "WebView2RuntimeInstaller.zip": "WebView2RuntimeInstaller/",
    "shaders.zip": "shaders/",
    "BuiltInPlugins.zip": "BuiltInPlugins/",
    "BuiltInStandalonePlugins.zip": "BuiltInStandalonePlugins/",
    "Plugins.zip": "Plugins/",
    "StudioFonts.zip": "StudioFonts/",
    "Qml.zip": "Qml/",
    "ssl.zip": "ssl/",
    "content-avatar.zip": "content/avatar/",
    "content-configs.zip": "content/configs/",
    "content-fonts.zip": "content/fonts/",
    "content-sky.zip": "content/sky/",
    "content-sounds.zip": "content/sounds/",
    "content-textures2.zip": "content/textures/",
    "content-studio_svg_textures.zip": "content/studio_svg_textures/",
    "content-models.zip": "content/models/",
    "content-qt_translations.zip": "content/qt_translations/",
    "content-api-docs.zip": "content/api_docs/",
    "content-terrain.zip": "PlatformContent/pc/terrain/",
    "content-textures3.zip": "PlatformContent/pc/textures/",
    "content-platform-fonts.zip": "PlatformContent/pc/fonts/",
    "content-platform-dictionaries.zip": "PlatformContent/pc/shared_compression_dictionaries/",
    "extracontent-scripts.zip": "ExtraContent/scripts/",
    "extracontent-luapackages.zip": "ExtraContent/LuaPackages/",
    "extracontent-translations.zip": "ExtraContent/translations/",
    "extracontent-models.zip": "ExtraContent/models/",
    "extracontent-textures.zip": "ExtraContent/textures/",
    "studiocontent-models.zip": "StudioContent/models/",
    "studiocontent-textures.zip": "StudioContent/textures/",
}

APPSETTINGS = (
    '<?xml version="1.0" encoding="UTF-8"?>\r\n<Settings>\r\n'
    "\t<ContentFolder>content</ContentFolder>\r\n"
    "\t<BaseUrl>http://www.roblox.com</BaseUrl>\r\n</Settings>\r\n"
)


def baixar(url, timeout=120):
    req = urllib.request.Request(url, headers={"User-Agent": "winbridge-studio-downloader"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def versao_atual(timeout=120):
    d = json.loads(baixar(f"https://clientsettings.roblox.com/v2/client-version/{CANAL}", timeout))
    return d["clientVersionUpload"], d.get("version", "")


def ler_manifesto(versao):
    linhas = baixar(f"{CDN}/{versao}-rbxPkgManifest.txt").decode().split()
    if not linhas or linhas[0] != "v0":
        raise SystemExit("manifesto em formato desconhecido")
    # v0, depois blocos de 4 linhas: nome, md5, tamanho zip, tamanho extraído
    return [(linhas[i], linhas[i + 1]) for i in range(1, len(linhas) - 3, 4)]


def extrair(dados, pasta_base, sub):
    with zipfile.ZipFile(io.BytesIO(dados)) as z:
        for info in z.infolist():
            nome = info.filename.replace("\\", "/")
            if nome.endswith("/"):
                continue
            alvo = os.path.normpath(os.path.join(pasta_base, sub, nome))
            if not alvo.startswith(os.path.abspath(pasta_base) + os.sep):
                raise SystemExit(f"caminho suspeito no zip: {info.filename}")
            os.makedirs(os.path.dirname(alvo), exist_ok=True)
            with z.open(info) as src, open(alvo, "wb") as dst:
                dst.write(src.read())


def limpar(raiz, manter):
    """apaga as versões antigas, menos as de `manter`"""
    for nome in os.listdir(raiz):
        caminho = os.path.join(raiz, nome)
        if nome.startswith("version-") and nome not in manter and os.path.isdir(caminho) \
                and not os.path.islink(caminho):
            shutil.rmtree(caminho, ignore_errors=True)
            print(f"versão antiga removida: {nome}")


def main():
    args = sys.argv[1:]
    verificar = "--verificar" in args
    atualizar = "--atualizar" in args or verificar
    args = [a for a in args if a not in ("--atualizar", "--verificar")]
    raiz = os.path.abspath(os.path.expanduser(args[0] if args else "~/.local/share/winbridge-studio"))
    atual = os.path.join(raiz, "atual")
    anterior = os.readlink(atual) if os.path.islink(atual) else None
    try:
        versao, legivel = versao_atual(timeout=8 if atualizar else 120)
    except (OSError, ValueError, KeyError) as e:
        if atualizar and anterior:
            print(f"sem como ver a versão nova ({e}); abrindo a instalada")
            return
        raise
    if atualizar and anterior == versao and \
            os.path.exists(os.path.join(raiz, versao, "RobloxStudioBeta.exe")):
        print(f"Roblox Studio {legivel} já é a versão atual")
        return
    if verificar:
        print(f"Roblox Studio {legivel} ({versao}) disponível; instalada: {anterior}")
        sys.exit(10)
    pasta = os.path.join(raiz, versao)
    print(f"Roblox Studio {legivel} ({versao})\n-> {pasta}")
    os.makedirs(pasta, exist_ok=True)

    pacotes = ler_manifesto(versao)
    for i, (nome, md5) in enumerate(pacotes, 1):
        marca = os.path.join(pasta, ".pacotes", nome + ".ok")
        if os.path.exists(marca):
            print(f"[{i}/{len(pacotes)}] {nome} (já baixado)")
            continue
        if not nome.endswith(".zip"):
            print(f"[{i}/{len(pacotes)}] {nome} (ignorado: não é zip)")
            continue
        if nome not in DESTINO:
            print(f"[{i}/{len(pacotes)}] {nome} (AVISO: pacote novo, sem pasta conhecida; ignorado)")
            continue
        print(f"[{i}/{len(pacotes)}] {nome} ...", end="", flush=True)
        dados = baixar(f"{CDN}/{versao}-{nome}")
        if hashlib.md5(dados).hexdigest() != md5:
            raise SystemExit(f"\nMD5 não confere em {nome}; tente de novo")
        extrair(dados, pasta, DESTINO[nome])
        os.makedirs(os.path.dirname(marca), exist_ok=True)
        open(marca, "w").close()
        print(f" {len(dados) // 1024 // 1024} MB")

    with open(os.path.join(pasta, "AppSettings.xml"), "w", newline="") as f:
        f.write(APPSETTINGS)
    exe = os.path.join(pasta, "RobloxStudioBeta.exe")
    if not os.path.exists(exe):
        raise SystemExit("\nAVISO: RobloxStudioBeta.exe não apareceu; a versão instalada continua")
    tmp = atual + ".novo"
    if os.path.lexists(tmp):
        os.remove(tmp)
    os.symlink(versao, tmp)
    os.replace(tmp, atual)                      # troca atômica: um Studio abrindo nunca vê o link sumir
    limpar(raiz, {versao, anterior})
    print("\nPronto." if os.path.exists(exe) else "\nAVISO: RobloxStudioBeta.exe não apareceu.")
    print(f"Exe: {exe}")


if __name__ == "__main__":
    main()
