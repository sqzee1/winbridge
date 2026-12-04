#!/usr/bin/env python3
"""Extrai o ícone de um .exe/.dll Windows (recursos RT_GROUP_ICON/RT_ICON) como PNGs.

    python3 tools/pe-icone.py PROGRAMA.exe PASTA [NOME]

Grava PASTA/<lado>x<lado>/apps/NOME.png para cada tamanho do primeiro grupo de
ícones (o que o Explorer mostra), no layout do tema hicolor. Entradas PNG são
copiadas; as BMP de 32 bits viram PNG. Imprime os tamanhos gravados.
Só a biblioteca padrão do Python.

SPDX-License-Identifier: LGPL-2.1-or-later
"""
import os
import struct
import sys
import zlib

RT_ICON, RT_GROUP_ICON = 3, 14


class PE:
    def __init__(self, dados):
        self.d = dados
        if dados[:2] != b"MZ":
            raise SystemExit("não é um executável PE")
        pe = struct.unpack_from("<I", dados, 0x3C)[0]
        if dados[pe:pe + 4] != b"PE\0\0":
            raise SystemExit("não é um executável PE")
        nsec, = struct.unpack_from("<H", dados, pe + 6)
        opt_size, = struct.unpack_from("<H", dados, pe + 20)
        opt = pe + 24
        magic, = struct.unpack_from("<H", dados, opt)
        dirs = opt + (112 if magic == 0x20B else 96)
        self.rsrc_rva, _ = struct.unpack_from("<II", dados, dirs + 2 * 8)
        self.secoes = []
        s = opt + opt_size
        for i in range(nsec):
            vsize, va, rsize, rptr = struct.unpack_from("<IIII", dados, s + 40 * i + 8)
            self.secoes.append((va, max(vsize, rsize), rptr))

    def off(self, rva):
        for va, tam, ptr in self.secoes:
            if va <= rva < va + tam:
                return rva - va + ptr
        raise SystemExit(f"RVA {rva:#x} fora das seções")

    def entradas(self, dir_off):
        """(id ou nome, deslocamento relativo, é diretório) de um diretório de recursos"""
        base = self.off(self.rsrc_rva)
        nnome, nid = struct.unpack_from("<HH", self.d, base + dir_off + 12)
        for i in range(nnome + nid):
            nome, alvo = struct.unpack_from("<II", self.d, base + dir_off + 16 + 8 * i)
            yield (None if nome & 0x80000000 else nome), alvo & 0x7FFFFFFF, bool(alvo & 0x80000000)

    def folha(self, rel):
        base = self.off(self.rsrc_rva)
        rva, tam = struct.unpack_from("<II", self.d, base + rel)
        o = self.off(rva)
        return self.d[o:o + tam]

    def recursos(self, tipo):
        """{id: bytes} do tipo pedido (primeira língua de cada um)"""
        out = {}
        for t, rel, sub in self.entradas(0):
            if t != tipo or not sub:
                continue
            for ident, rel2, sub2 in self.entradas(rel):
                if not sub2:
                    continue
                for _, rel3, sub3 in self.entradas(rel2):
                    if not sub3:
                        out.setdefault(ident, self.folha(rel3))
                        break
        return out

    def grupos(self):
        """grupos de ícones na ordem do arquivo (o primeiro é o ícone do programa)"""
        base = self.off(self.rsrc_rva)
        for t, rel, sub in self.entradas(0):
            if t == RT_GROUP_ICON and sub:
                for _, rel2, sub2 in self.entradas(rel):
                    for _, rel3, sub3 in self.entradas(rel2):
                        if not sub3:
                            yield self.folha(rel3)
                            break
        del base


def png(largura, altura, rgba):
    def bloco(tipo, dados):
        c = tipo + dados
        return struct.pack(">I", len(dados)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    linhas = b"".join(b"\0" + rgba[y * largura * 4:(y + 1) * largura * 4] for y in range(altura))
    return (b"\x89PNG\r\n\x1a\n" + bloco(b"IHDR", struct.pack(">IIBBBBB", largura, altura, 8, 6, 0, 0, 0)) +
            bloco(b"IDAT", zlib.compress(linhas, 9)) + bloco(b"IEND", b""))


def bmp_para_png(dib):
    """DIB de ícone de 32 bits (BGRA, de baixo para cima, altura dobrada) -> PNG"""
    tam_cab, w, h2, _, bpp = struct.unpack_from("<IiiHH", dib, 0)
    if bpp != 32:
        return None
    h = abs(h2) // 2
    px = dib[tam_cab:tam_cab + w * h * 4]
    linhas = [px[y * w * 4:(y + 1) * w * 4] for y in range(h)]
    if h2 > 0:
        linhas.reverse()
    out = bytearray()
    for linha in linhas:
        for i in range(0, len(linha), 4):
            b, g, r, a = linha[i:i + 4]
            out += bytes((r, g, b, a))
    return w, png(w, h, bytes(out))


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    exe, pasta = sys.argv[1], sys.argv[2]
    nome = sys.argv[3] if len(sys.argv) > 3 else os.path.splitext(os.path.basename(exe))[0].lower()
    with open(exe, "rb") as f:
        pe = PE(f.read())
    if not pe.rsrc_rva:
        raise SystemExit("o executável não tem recursos")
    icones = pe.recursos(RT_ICON)
    grupo = next(pe.grupos(), None)
    if not grupo:
        raise SystemExit("o executável não tem ícone")
    _, _, n = struct.unpack_from("<HHH", grupo, 0)
    feitos = {}
    for i in range(n):
        w, h, _, _, _, bpp, _, ident = struct.unpack_from("<BBBBHHIH", grupo, 6 + 14 * i)
        dados = icones.get(ident)
        if not dados:
            continue
        if dados[:8] == b"\x89PNG\r\n\x1a\n":
            lado = struct.unpack_from(">I", dados, 16)[0]
            conv = (lado, dados)
        else:
            conv = bmp_para_png(dados)
            if not conv:
                continue
        lado, arq = conv
        if lado not in feitos or len(arq) > len(feitos[lado]):
            feitos[lado] = arq
    if not feitos:
        raise SystemExit("nenhuma imagem PNG ou BMP de 32 bits no ícone")
    for lado, arq in sorted(feitos.items()):
        destino = os.path.join(pasta, f"{lado}x{lado}", "apps", nome + ".png")
        os.makedirs(os.path.dirname(destino), exist_ok=True)
        with open(destino, "wb") as f:
            f.write(arq)
    print(" ".join(str(l) for l in sorted(feitos)))


if __name__ == "__main__":
    main()
