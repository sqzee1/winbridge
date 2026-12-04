#!/usr/bin/env python3
"""Baixa a versão atual do Roblox Studio (Windows, 64 bits) direto do CDN da Roblox e
monta a pasta igual à do instalador oficial, sem precisar de Windows nem do instalador.

    python3 tools/baixar-studio.py [pasta-destino]

Padrão: ~/.local/share/winbridge-studio/<version-...>/ e um link "atual" para ela.
Depois: build/winbridge ~/.local/share/winbridge-studio/atual/RobloxStudioBeta.exe
"""
import hashlib
import io
import json
import os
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


def baixar(url):
    req = urllib.request.Request(url, headers={"User-Agent": "winbridge-studio-downloader"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def versao_atual():
    d = json.loads(baixar(f"https://clientsettings.roblox.com/v2/client-version/{CANAL}"))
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


def main():
    raiz = os.path.abspath(os.path.expanduser(
        sys.argv[1] if len(sys.argv) > 1 else "~/.local/share/winbridge-studio"))
    versao, legivel = versao_atual()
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
    atual = os.path.join(raiz, "atual")
    if os.path.islink(atual):
        os.remove(atual)
    if not os.path.exists(atual):
        os.symlink(versao, atual)
    exe = os.path.join(pasta, "RobloxStudioBeta.exe")
    print("\nPronto." if os.path.exists(exe) else "\nAVISO: RobloxStudioBeta.exe não apareceu.")
    print(f"Exe: {exe}")


if __name__ == "__main__":
    main()
